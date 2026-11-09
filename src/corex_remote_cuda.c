#define _GNU_SOURCE

#include "corex_remote_cuda.h"
#include "corex_fatbin_runtime.h"
#include "corex_metadata.h"
#include "corex_device_info.h"
#include "corex_protocol.h"
#include "corex_runtime_context.h"
#include "corex_api_schema.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef COREX_REMOTE_SERVER_HOST
#define COREX_REMOTE_SERVER_HOST "127.0.0.1"
#endif

#ifndef COREX_REMOTE_SERVER_PORT
#define COREX_REMOTE_SERVER_PORT 50051
#endif

static const char *remote_server_host(void)
{
    const char *value = getenv("COREX_REMOTE_HOST");
    return value && *value ? value : COREX_REMOTE_SERVER_HOST;
}

static int remote_server_port(void)
{
    const char *value = getenv("COREX_REMOTE_PORT");
    if (!value || !*value)
        return COREX_REMOTE_SERVER_PORT;

    char *end = NULL;
    errno = 0;
    long port = strtol(value, &end, 10);
    if (errno != 0 || end == value || *end != '\0' || port < 1 || port > 65535)
        return COREX_REMOTE_SERVER_PORT;

    return (int)port;
}

/*
 * One PROT_NONE arena gives CUDA-style pointer arithmetic without exposing a
 * remote CUdeviceptr. Freed spans are never reused within the process/session.
 */
#define G6A_VA_ARENA_BYTES   (64ULL * 1024ULL * 1024ULL * 1024ULL)
#define G6A_VA_ALIGNMENT     (64ULL * 1024ULL)
#define G6A_VA_GUARD_BYTES   (64ULL * 1024ULL)
#define G7C_REG_COOKIE 0x4737435245473031ULL /* G7CREG01 */
#define G6A_COPY_CHUNK       (16ULL * 1024ULL * 1024ULL)

enum {
    STREAM_STATE_READY   = 0,
    STREAM_STATE_PENDING = 1,
};

typedef enum {
    RESOLVE_OK = 0,
    RESOLVE_INVALID,
    RESOLVE_OOB,
    RESOLVE_GRAPH_RESERVED,
} ResolveResult;

typedef struct {
    uint64_t allocation_id;
    uint64_t byte_offset;
} ResolvedRemotePtr;

#define G6C_STREAM_COOKIE 0x5354524d47364331ULL /* STRMG6C1 */
#define G6C_EVENT_COOKIE  0x45564e5447364331ULL /* EVNTG6C1 */
#define G6D_MODULE_COOKIE 0x4d4f444c47364431ULL /* MODLG6D1 */
#define G6D_KERNEL_COOKIE 0x4b45524e47364431ULL /* KERNG6D1 */

static _Thread_local int g_current_device = 0;
static _Thread_local cudaError_t g_last_error = cudaSuccess;
static _Thread_local uint32_t g_last_remote_status = ST_OK;
static _Thread_local int g_last_rpc_transport_error = 0;

/* M1-S1 aliases: all non-TLS client state is owned by the singleton context. */
#define g_fd                         (corex_runtime_context_get()->fd)
#define g_next_req_id                (corex_runtime_context_get()->next_req_id)
#define g_lifecycle                  (corex_runtime_context_get()->lifecycle)
#define g_active_session_generation  (corex_runtime_context_get()->active_session_generation)
#define g_next_session_generation    (corex_runtime_context_get()->next_session_generation)
#define g_hello_state                (corex_runtime_context_get()->hello_state)
#define g_hello                      (corex_runtime_context_get()->hello)
#define g_va_arena                   (corex_runtime_context_get()->va_arena)
#define g_va_next                    (corex_runtime_context_get()->va_next)
#define g_allocs                     (corex_runtime_context_get()->allocs)
#define g_stream_handles             (corex_runtime_context_get()->stream_handles)
#define g_event_handles              (corex_runtime_context_get()->event_handles)
#define g_hidden_transfers           (corex_runtime_context_get()->hidden_transfers)
#define g_module_handles             (corex_runtime_context_get()->module_handles)
#define g_kernel_handles             (corex_runtime_context_get()->kernel_handles)
#define g_g7c_registrations          (corex_runtime_context_get()->registrations)
#define g_stream_handle_next         (corex_runtime_context_get()->stream_handle_next)
#define g_event_handle_next          (corex_runtime_context_get()->event_handle_next)
#define g_module_handle_next         (corex_runtime_context_get()->module_handle_next)
#define g_kernel_handle_next         (corex_runtime_context_get()->kernel_handle_next)
#define g_g7c_registration_next      (corex_runtime_context_get()->registration_next)
#define g_g7c_generation_next        (corex_runtime_context_get()->registration_generation_next)
#define g_transfer_submit_order      (corex_runtime_context_get()->transfer_submit_order)
#define g_default_frontier           (corex_runtime_context_get()->default_frontier)
#define g_default_next_transfer_seq  (corex_runtime_context_get()->default_next_transfer_seq)
#define g_shutdown_registered        (corex_runtime_context_get()->shutdown_registered)

static cudaError_t ensure_runtime_locked(void);
static cudaError_t map_last_rpc_error(cudaError_t fallback);
static cudaError_t drain_allocation_transfers_blocking(uint64_t allocation_id);
static void mark_session_failed_locked(const char *reason);
static void invalidate_client_graphs(void);
static void retire_client_graph_allocations(void);
static int capture_allow_allocation_locked(void);
static _Thread_local enum cudaStreamCaptureMode g_capture_interaction=cudaStreamCaptureModeGlobal;
static cudaError_t capture_submit_locked(cudaStream_t stream,uint32_t kind,const void *params);
static cudaError_t capture_reject_locked(void);
static int capture_active_locked(void);


/* All callers of this helper are inside a locked RuntimeContext entry path. */
#define ensure_runtime ensure_runtime_locked

static int send_all(int fd, const void *buf, size_t len)
{
    const unsigned char *p = (const unsigned char *)buf;

    while (len > 0) {
        ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0)
            return -1;
        p += (size_t)n;
        len -= (size_t)n;
    }

    return 0;
}

static int recv_all(int fd, void *buf, size_t len)
{
    unsigned char *p = (unsigned char *)buf;

    while (len > 0) {
        ssize_t n = recv(fd, p, len, 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0)
            return -1;
        p += (size_t)n;
        len -= (size_t)n;
    }

    return 0;
}

static int connect_server(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;

    struct sockaddr_in addr;
    const char *host = remote_server_host();
    int port = remote_server_port();
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);

    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        close(fd);
        return -1;
    }

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }

    return fd;
}

static void mark_session_failed_locked(const char *reason)
{
    invalidate_client_graphs();
    uint64_t failed_generation = g_active_session_generation;

    g_hello_state = COREX_HELLO_UNDETERMINED;
    memset(&g_hello, 0, sizeof(g_hello));

    if (g_fd >= 0) {
        close(g_fd);
        g_fd = -1;
    }

    for (size_t i = 0; i < g_stream_handle_next; ++i) {
        if (g_stream_handles[i].session_generation != failed_generation)
            continue;
        free(g_stream_handles[i].frontier);
        g_stream_handles[i].frontier = NULL;
        g_stream_handles[i].live = 0;
        g_stream_handles[i].stream_id = 0;
    }
    for (size_t i = 0; i < g_event_handle_next; ++i) {
        if (g_event_handles[i].session_generation != failed_generation)
            continue;
        free(g_event_handles[i].frontier);
        g_event_handles[i].frontier = NULL;
        g_event_handles[i].live = 0;
        g_event_handles[i].event_id = 0;
        g_event_handles[i].recorded = 0;
    }
    for (size_t i = 0; i < G6A_MAX_ALLOCS; ++i) {
        if (g_allocs[i].session_generation == failed_generation)
            g_allocs[i].live = 0;
    }
    for (size_t i = 0; i < G6D_MAX_MODULE_HANDLES; ++i) {
        if (g_module_handles[i].session_generation == failed_generation) {
            free(g_module_handles[i].library_image);
            g_module_handles[i].library_image=NULL;
            g_module_handles[i].library_image_size=0;
            g_module_handles[i].live = 0;
            g_module_handles[i].module_id = 0;
        }
    }
    for (size_t i = 0; i < G6D_MAX_KERNEL_HANDLES; ++i) {
        if (g_kernel_handles[i].session_generation == failed_generation) {
            g_kernel_handles[i].live = 0;
            g_kernel_handles[i].kernel_id = 0;
            g_kernel_handles[i].module_id = 0;
        }
    }
    for (size_t i = 0; i < G7C_MAX_FATBIN_REGISTRATIONS; ++i) {
        G7CFatbinRegistration *reg = &g_g7c_registrations[i];
        if (reg->session_generation != failed_generation)
            continue;
        reg->remote_module = NULL;
        if (reg->state != G7C_REG_EMPTY && reg->state != G7C_REG_FAILED)
            reg->state = G7C_REG_DEAD;
    }

    for (size_t i=0;i<corex_runtime_context_get()->pool_handle_next;++i)
        corex_runtime_context_get()->pool_handles[i].live=0;
    memset(g_hidden_transfers, 0, sizeof(g_hidden_transfers));
    free(g_default_frontier);
    g_default_frontier = NULL;
    g_default_next_transfer_seq = 0;
    g_transfer_submit_order = 0;

    g_active_session_generation = 0;
    g_lifecycle = COREX_RUNTIME_FAILED;
    fprintf(stderr,
            "M1_S5_SESSION_FAILED generation=%llu reason=%s reconnect=LAZY no_replay=YES\n",
            (unsigned long long)failed_generation,
            reason ? reason : "UNKNOWN");
}

/*
 * Gate 6C still defers full server-status-to-CUDA error mapping to Gate 6E.
 * READY/PENDING query states are mapped explicitly in this slice.
 */
static int rpc(
    int fd,
    uint32_t opcode,
    const void *payload,
    uint32_t payload_len,
    unsigned char **response_out,
    uint32_t *response_len_out)
{
    g_last_remote_status = ST_OK;
    g_last_rpc_transport_error = 0;
    if (corex_runtime_context_get()->graphs.capture.status != cudaStreamCaptureStatusNone &&
        !corex_graph_capture_safe_opcode(opcode)) {
        if(opcode==OP_ALLOC &&
           corex_runtime_context_get()->graphs.capture.status==cudaStreamCaptureStatusActive &&
           (!pthread_equal(corex_runtime_context_get()->graphs.capture.owner,pthread_self()) ||
            g_capture_interaction==cudaStreamCaptureModeRelaxed)) {
            if(capture_allow_allocation_locked())return -1;
        } else {
        corex_runtime_context_get()->graphs.capture.status = cudaStreamCaptureStatusInvalidated;
        g_last_remote_status = ST_CAPTURE_UNSUPPORTED;
        return -1;
        }
    }
    uint32_t req_id = g_next_req_id++;
    unsigned char h[CRX_REQUEST_HEADER_BYTES];
    corex_protocol_encode_request_header(
        h,
        opcode,
        req_id,
        payload_len);

    if (send_all(fd, h, sizeof(h)) != 0) {
        g_last_rpc_transport_error = 1;
        mark_session_failed_locked("SEND_HEADER");
        return -1;
    }

    if (payload_len > 0) {
        if (!payload || send_all(fd, payload, payload_len) != 0) {
            g_last_rpc_transport_error = 1;
            mark_session_failed_locked("SEND_PAYLOAD");
            return -1;
        }
    }

    unsigned char rh[CRX_RESPONSE_HEADER_BYTES];
    if (recv_all(fd, rh, sizeof(rh)) != 0) {
        g_last_rpc_transport_error = 1;
        mark_session_failed_locked("RECV_HEADER");
        return -1;
    }

    CorexProtocolResponseHeader response_header;
    if (corex_protocol_decode_response_header(
            rh,
            sizeof(rh),
            &response_header) != 0 ||
        response_header.opcode != opcode ||
        response_header.request_id != req_id) {
        fprintf(stderr,
                "G6E_RPC_PROTOCOL_MISMATCH opcode=%u request=%u\n",
                opcode,
                req_id);
        g_last_rpc_transport_error = 1;
        mark_session_failed_locked("PROTOCOL_MISMATCH");
        return -1;
    }

    uint32_t status = response_header.status;
    uint32_t response_len = response_header.payload_length;
    if (opcode == OP_HELLO &&
        (response_len > CRX_HELLO_MAX_BYTES ||
         (status != ST_OK && response_len != 0))) {
        g_last_rpc_transport_error = 1;
        mark_session_failed_locked("MALFORMED_HELLO_HEADER");
        return -1;
    }
    unsigned char *response = NULL;
    if (response_len > 0) {
        response = (unsigned char *)malloc(response_len);
        if (!response) {
            g_last_rpc_transport_error = 1;
            mark_session_failed_locked("RESPONSE_ALLOCATION");
            return -1;
        }
        if (recv_all(fd, response, response_len) != 0) {
            free(response);
            g_last_rpc_transport_error = 1;
            mark_session_failed_locked("RECV_PAYLOAD");
            return -1;
        }
    }

    if (status != ST_OK) {
        g_last_remote_status = status;
        fprintf(stderr,
                "G6E_RPC_REMOTE_ERROR opcode=%u request=%u status=%u\n",
                opcode,
                req_id,
                status);
        free(response);
        return -1;
    }

    if (response_out)
        *response_out = response;
    else
        free(response);

    if (response_len_out)
        *response_len_out = response_len;

    return 0;
}

static cudaError_t record_error(cudaError_t error)
{
    if (error != cudaSuccess)
        g_last_error = error;
    return error;
}

#define G6E_RETURN(error_expr) return record_error((error_expr))

static cudaError_t map_last_rpc_error(cudaError_t fallback)
{
    if (g_last_rpc_transport_error)
        return cudaErrorUnknown;

    switch (g_last_remote_status) {
    case ST_BAD_REQUEST:
    case ST_ABI_MISMATCH:
    case ST_METADATA_ERROR:
        return cudaErrorInvalidValue;
    case ST_NOT_FOUND:
        return cudaErrorInvalidResourceHandle;
    case ST_INVALID_DEVICE:
        return cudaErrorInvalidDevice;
    case ST_SYMBOL_NOT_FOUND:
        return cudaErrorSymbolNotFound;
    case ST_NOT_SUPPORTED:
        return cudaErrorNotSupported;
    case ST_CAPTURE_UNSUPPORTED:
        return cudaErrorStreamCaptureUnsupported;
    case ST_NO_RESOURCE:
        return cudaErrorMemoryAllocation;
    case ST_CUDA_ERROR:
    case ST_INTERNAL:
        return fallback;
    case ST_OK:
    default:
        return fallback;
    }
}

static unsigned char *read_file_bytes(const char *path, size_t *size_out)
{
    if (!path || !size_out)
        return NULL;

    FILE *fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long end = ftell(fp);
    if (end <= 0) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);

    unsigned char *buf = (unsigned char *)malloc((size_t)end);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    if (fread(buf, 1, (size_t)end, fp) != (size_t)end) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *size_out = (size_t)end;
    return buf;
}

static int remote_alloc(uint64_t bytes, uint64_t *allocation_id_out)
{
    uint64_t wire_bytes = corex_protocol_to_be64(bytes);
    unsigned char *resp = NULL;
    uint32_t resp_len = 0;

    if (rpc(g_fd,
            OP_ALLOC,
            &wire_bytes,
            sizeof(wire_bytes),
            &resp,
            &resp_len) != 0)
        return -1;

    if (resp_len != 8) {
        free(resp);
        return -1;
    }

    uint64_t wire_id;
    memcpy(&wire_id, resp, sizeof(wire_id));
    free(resp);

    *allocation_id_out = corex_protocol_from_be64(wire_id);
    return 0;
}

static int remote_alloc_pitched(uint64_t width, uint64_t height, uint64_t *id_out,
                                uint64_t *pitch_out, uint64_t *bytes_out)
{
    unsigned char payload[16]; size_t pos=0; corex_protocol_write_u64(payload,&pos,width); corex_protocol_write_u64(payload,&pos,height);
    unsigned char *resp=NULL; uint32_t len=0;
    if (rpc(g_fd, OP_ALLOC_PITCHED, payload, sizeof(payload), &resp, &len)!=0 || len!=24) { free(resp); return -1; }
    *id_out=corex_protocol_read_u64(resp); *pitch_out=corex_protocol_read_u64(resp+8); *bytes_out=corex_protocol_read_u64(resp+16); free(resp); return 0;
}

static int remote_memcpy2d(uint32_t mode, uint64_t did, uint64_t doff, uint64_t dpitch,
                           uint64_t sid, uint64_t soff, uint64_t spitch,
                           uint64_t width, uint64_t height, const void *host,
                           void *host_out)
{
    if (width && height > UINT32_MAX / width) return -1;
    uint64_t data_len = mode == 1 ? width * height : 0, total = 68 + data_len;
    if (total > UINT32_MAX) return -1;
    unsigned char *payload=(unsigned char*)malloc((size_t)total); if(!payload)return -1; size_t pos=0;
    corex_protocol_write_u32(payload,&pos,mode); corex_protocol_write_u64(payload,&pos,did); corex_protocol_write_u64(payload,&pos,doff); corex_protocol_write_u64(payload,&pos,dpitch);
    corex_protocol_write_u64(payload,&pos,sid); corex_protocol_write_u64(payload,&pos,soff); corex_protocol_write_u64(payload,&pos,spitch); corex_protocol_write_u64(payload,&pos,width); corex_protocol_write_u64(payload,&pos,height);
    if (data_len) memcpy(payload+pos,host,(size_t)data_len);
    unsigned char *resp=NULL; uint32_t len=0; int rc=rpc(g_fd,OP_MEMCPY_2D,payload,(uint32_t)total,&resp,&len);
    if (rc==0 && mode==2 && len==width*height) memcpy(host_out,resp,(size_t)(width*height)); else if (rc==0 && mode==2) rc=-1;
    free(resp); free(payload); return rc;
}

static int remote_memcpy2d_async_d2d(uint64_t did, uint64_t doff, uint64_t dpitch,
                                     uint64_t sid, uint64_t soff, uint64_t spitch,
                                     uint64_t width, uint64_t height, uint64_t stream_id)
{
    unsigned char payload[76]; size_t pos=0; corex_protocol_write_u32(payload,&pos,3); corex_protocol_write_u64(payload,&pos,did); corex_protocol_write_u64(payload,&pos,doff); corex_protocol_write_u64(payload,&pos,dpitch); corex_protocol_write_u64(payload,&pos,sid); corex_protocol_write_u64(payload,&pos,soff); corex_protocol_write_u64(payload,&pos,spitch); corex_protocol_write_u64(payload,&pos,width); corex_protocol_write_u64(payload,&pos,height); corex_protocol_write_u64(payload,&pos,stream_id); return rpc(g_fd,OP_MEMCPY_2D_ASYNC,payload,sizeof(payload),NULL,NULL);
}

static int remote_memset2d(uint64_t id,uint64_t off,uint64_t pitch,unsigned char value,uint64_t width,uint64_t height)
{
    unsigned char payload[44]; size_t pos=0; corex_protocol_write_u64(payload,&pos,id); corex_protocol_write_u64(payload,&pos,off); corex_protocol_write_u64(payload,&pos,pitch); corex_protocol_write_u64(payload,&pos,width); corex_protocol_write_u64(payload,&pos,height); corex_protocol_write_u32(payload,&pos,value); return rpc(g_fd,OP_MEMSET_2D,payload,sizeof(payload),NULL,NULL);
}

static int remote_memset2d_async(uint64_t id, uint64_t off, uint64_t pitch,
                                 unsigned char value, uint64_t width,
                                 uint64_t height, uint64_t stream_id)
{
    unsigned char payload[52];
    size_t pos = 0;
    corex_protocol_write_u64(payload, &pos, id);
    corex_protocol_write_u64(payload, &pos, off);
    corex_protocol_write_u64(payload, &pos, pitch);
    corex_protocol_write_u64(payload, &pos, width);
    corex_protocol_write_u64(payload, &pos, height);
    corex_protocol_write_u32(payload, &pos, value);
    corex_protocol_write_u64(payload, &pos, stream_id);
    return rpc(g_fd, OP_MEMSET_2D_ASYNC, payload, sizeof(payload), NULL, NULL);
}

static int remote_memset_elements(uint64_t id, uint64_t off, uint32_t element_size,
                                  uint32_t value, uint64_t count,
                                  uint64_t stream_id, int async)
{
    unsigned char payload[40];
    size_t pos = 0;
    corex_protocol_write_u64(payload, &pos, id);
    corex_protocol_write_u64(payload, &pos, off);
    corex_protocol_write_u64(payload, &pos, count);
    corex_protocol_write_u32(payload, &pos, value);
    corex_protocol_write_u32(payload, &pos, element_size);
    if (async)
        corex_protocol_write_u64(payload, &pos, stream_id);
    return rpc(g_fd, async ? OP_MEMSET_TYPED_ASYNC : OP_MEMSET_TYPED,
               payload, (uint32_t)pos, NULL, NULL);
}

static int remote_memset2d_elements(uint64_t id, uint64_t off, uint64_t pitch,
                                    uint32_t element_size, uint32_t value,
                                    uint64_t width, uint64_t height,
                                    uint64_t stream_id, int async)
{
    unsigned char payload[56];
    size_t pos = 0;
    corex_protocol_write_u64(payload, &pos, id);
    corex_protocol_write_u64(payload, &pos, off);
    corex_protocol_write_u64(payload, &pos, pitch);
    corex_protocol_write_u64(payload, &pos, width);
    corex_protocol_write_u64(payload, &pos, height);
    corex_protocol_write_u32(payload, &pos, value);
    corex_protocol_write_u32(payload, &pos, element_size);
    if (async)
        corex_protocol_write_u64(payload, &pos, stream_id);
    return rpc(g_fd, async ? OP_MEMSET_2D_TYPED_ASYNC : OP_MEMSET_2D_TYPED,
               payload, (uint32_t)pos, NULL, NULL);
}

static int remote_memcpy3d(uint32_t mode, uint64_t did, uint64_t doff, uint64_t dpitch, uint64_t dslice,
                           uint64_t sid, uint64_t soff, uint64_t spitch, uint64_t sslice,
                           uint64_t width, uint64_t height, uint64_t depth,
                           const void *host, void *host_out, int async,
                           uint64_t stream_id, uint64_t *transfer_out)
{
    if (!width || !height || !depth || width > UINT64_MAX / height || width * height > UINT64_MAX / depth) return -1;
    uint32_t wire_mode = async && mode == 1 ? CRX_MEMCPY3D_H2D_SUBMIT :
                         async && mode == 2 ? CRX_MEMCPY3D_D2H_SUBMIT : mode;
    uint32_t opcode = async ? OP_MEMCPY_3D_ASYNC : OP_MEMCPY_3D;
    uint64_t header = async ? CRX_MEMCPY3D_ASYNC_HEADER_BYTES : CRX_MEMCPY3D_HEADER_BYTES;
    uint64_t volume=width*height*depth;
    if(mode==1&&volume>UINT32_MAX-header)return -1;
    uint64_t total=header+((mode==1)?volume:0);
    unsigned char *payload=(unsigned char*)malloc((size_t)total);if(!payload)return -1;size_t pos=0;
    corex_protocol_write_u32(payload,&pos,wire_mode);corex_protocol_write_u64(payload,&pos,did);corex_protocol_write_u64(payload,&pos,doff);corex_protocol_write_u64(payload,&pos,dpitch);corex_protocol_write_u64(payload,&pos,dslice);corex_protocol_write_u64(payload,&pos,sid);corex_protocol_write_u64(payload,&pos,soff);corex_protocol_write_u64(payload,&pos,spitch);corex_protocol_write_u64(payload,&pos,sslice);corex_protocol_write_u64(payload,&pos,width);corex_protocol_write_u64(payload,&pos,height);corex_protocol_write_u64(payload,&pos,depth);
    if(async)corex_protocol_write_u64(payload,&pos,stream_id);
    if(mode==1)memcpy(payload+pos,host,(size_t)volume);
    unsigned char *resp=NULL;uint32_t len=0;
    int rc=rpc(g_fd,opcode,payload,(uint32_t)total,&resp,&len);
    if(rc==0 && async && mode!=3) {
        if(len!=8 || !transfer_out) rc=-1;
        else { *transfer_out=corex_protocol_read_u64(resp); if(!*transfer_out)rc=-1; }
    } else if(rc==0 && mode==2) {
        if(len==volume)memcpy(host_out,resp,(size_t)volume);else rc=-1;
    } else if(rc==0 && len!=0) rc=-1;
    free(resp);free(payload);return rc;
}

static int remote_free(uint64_t allocation_id)
{
    uint64_t wire_id = corex_protocol_to_be64(allocation_id);
    return rpc(g_fd, OP_FREE, &wire_id, sizeof(wire_id), NULL, NULL);
}

static int generated_rpc_call(uint32_t opcode, const unsigned char *payload,
                              uint32_t payload_length,
                              unsigned char **response,
                              uint32_t *response_length)
{
    return rpc(g_fd, opcode, payload, payload_length, response, response_length);
}

static int remote_sync(void)
{
    CorexGeneratedcudaDeviceSynchronizeRequest request = {0};
    CorexGeneratedcudaDeviceSynchronizeResponse response = {0};
    return corex_generated_call_cudaDeviceSynchronize(
        generated_rpc_call, &request, &response);
}

static int remote_version_query(uint32_t opcode, int *version)
{
    unsigned char *response = NULL; uint32_t length = 0;
    if (rpc(g_fd, opcode, NULL, 0, &response, &length) != 0 || length != 4) { free(response); return -1; }
    *version = (int)corex_protocol_read_u32(response); free(response); return 0;
}

static int remote_device_get_attribute(int attribute, int device, int *value)
{
    CorexGeneratedcudaDeviceGetAttributeRequest request = {
        .attribute = attribute, .device = device};
    CorexGeneratedcudaDeviceGetAttributeResponse response;
    if (corex_generated_call_cudaDeviceGetAttribute(
            generated_rpc_call, &request, &response) != 0)
        return -1;
    *value = response.value;
    return 0;
}

static int remote_device_get_pci_bus_id(int device,
                                        CorexGeneratedcudaDeviceGetPCIBusIdResponse *response)
{
    CorexGeneratedcudaDeviceGetPCIBusIdRequest request = {.device = device};
    return corex_generated_call_cudaDeviceGetPCIBusId(
        generated_rpc_call, &request, response);
}

static int remote_device_get_by_pci_bus_id(const char *pci_bus_id, size_t length,
                                           int *device)
{
    CorexGeneratedcudaDeviceGetByPCIBusIdRequest request = {
        .pci_bus_id_length = (uint32_t)length};
    CorexGeneratedcudaDeviceGetByPCIBusIdResponse response;
    if (length > COREX_GENERATED_CUDADEVICEGETBYPCIBUSID_REQUEST_PCI_BUS_ID_MAX_BYTES)
        return -1;
    memcpy(request.pci_bus_id, pci_bus_id, length);
    request.pci_bus_id[length] = '\0';
    if (corex_generated_call_cudaDeviceGetByPCIBusId(
            generated_rpc_call, &request, &response) != 0)
        return -1;
    *device = response.device;
    return 0;
}

static int remote_get_device_flags(unsigned int *flags)
{
    CorexGeneratedcudaGetDeviceFlagsRequest request = {0};
    CorexGeneratedcudaGetDeviceFlagsResponse response;
    if (corex_generated_call_cudaGetDeviceFlags(
            generated_rpc_call, &request, &response) != 0)
        return -1;
    *flags = response.flags;
    return 0;
}

static int remote_get_priority_range(int *least_priority, int *greatest_priority)
{
    CorexGeneratedcudaDeviceGetStreamPriorityRangeRequest request = {0};
    CorexGeneratedcudaDeviceGetStreamPriorityRangeResponse response;
    if (corex_generated_call_cudaDeviceGetStreamPriorityRange(
            generated_rpc_call, &request, &response) != 0)
        return -1;
    *least_priority = response.least_priority;
    *greatest_priority = response.greatest_priority;
    return 0;
}

static int remote_get_limit(int limit, size_t *value)
{
    CorexGeneratedcudaDeviceGetLimitRequest request = {.limit = limit};
    CorexGeneratedcudaDeviceGetLimitResponse response;
    if (corex_generated_call_cudaDeviceGetLimit(
            generated_rpc_call, &request, &response) != 0)
        return -1;
    *value = (size_t)response.value;
    return 0;
}

static int remote_get_cache_config(int *config)
{
    CorexGeneratedcudaDeviceGetCacheConfigRequest request = {0};
    CorexGeneratedcudaDeviceGetCacheConfigResponse response;
    if (corex_generated_call_cudaDeviceGetCacheConfig(
            generated_rpc_call, &request, &response) != 0)
        return -1;
    *config = response.config;
    return 0;
}

static int remote_get_shared_mem_config(int *config)
{
    CorexGeneratedcudaDeviceGetSharedMemConfigRequest request = {0};
    CorexGeneratedcudaDeviceGetSharedMemConfigResponse response;
    if (corex_generated_call_cudaDeviceGetSharedMemConfig(
            generated_rpc_call, &request, &response) != 0)
        return -1;
    *config = response.config;
    return 0;
}

static int remote_function_set_attribute(uint64_t kernel_id, int attribute, int value)
{
    CorexGeneratedcudaFuncSetAttributeRequest request = {
        .kernel = kernel_id, .attribute = attribute, .value = value};
    CorexGeneratedcudaFuncSetAttributeResponse response = {0};
    return corex_generated_call_cudaFuncSetAttribute(
        generated_rpc_call, &request, &response);
}

static int remote_function_set_cache_config(uint64_t kernel_id, int config)
{
    CorexGeneratedcudaFuncSetCacheConfigRequest request = {
        .kernel = kernel_id, .config = config};
    CorexGeneratedcudaFuncSetCacheConfigResponse response = {0};
    return corex_generated_call_cudaFuncSetCacheConfig(
        generated_rpc_call, &request, &response);
}

static int remote_function_attributes(uint64_t kernel_id, cudaFuncAttributes *attr)
{
    for (uint32_t i = 0; i < g_hello.capability_count; ++i) {
        if (g_hello.capabilities[i] != CRX_CAP_FUNCTION_INFO) continue;
        CorexGeneratedcudaFuncGetAttributesRequest request = {.kernel = kernel_id};
        CorexGeneratedcudaFuncGetAttributesResponse response;
        if (corex_generated_call_cudaFuncGetAttributes(generated_rpc_call, &request, &response)) return -1;
        attr->sharedSizeBytes = response.shared_bytes;
        attr->constSizeBytes = response.const_bytes;
        attr->localSizeBytes = response.local_bytes;
        attr->numRegs = response.registers;
        attr->ptxVersion = response.ptx_version;
        attr->binaryVersion = response.binary_version;
        attr->maxThreadsPerBlock = response.max_threads;
        attr->cacheModeCA = response.cache_mode_ca;
        attr->maxDynamicSharedSizeBytes = response.max_dynamic_shared;
        /* The native carveout query returns NotSupported. */
        attr->preferredShmemCarveout = -1;
        return 0;
    }
    uint64_t wire_id = corex_protocol_to_be64(kernel_id); unsigned char *response = NULL; uint32_t len = 0;
    if (rpc(g_fd, OP_FUNCTION_ATTRIBUTES, &wire_id, 8, &response, &len) != 0 || len != 28) { free(response); return -1; }
    attr->sharedSizeBytes = corex_protocol_read_u32(response + 0);
    attr->constSizeBytes = corex_protocol_read_u32(response + 4);
    attr->localSizeBytes = corex_protocol_read_u32(response + 8);
    attr->numRegs = (int)corex_protocol_read_u32(response + 12);
    attr->ptxVersion = (int)corex_protocol_read_u32(response + 16);
    attr->binaryVersion = (int)corex_protocol_read_u32(response + 20);
    attr->maxThreadsPerBlock = (int)corex_protocol_read_u32(response + 24);
    attr->cacheModeCA = 0; attr->maxDynamicSharedSizeBytes = 0; attr->preferredShmemCarveout = -1;
    free(response); return 0;
}

static int remote_occupancy(uint64_t kernel_id, int block_size, size_t dynamic_shared, int *blocks)
{
    unsigned char payload[20]; size_t pos = 0; corex_protocol_write_u64(payload, &pos, kernel_id);
    corex_protocol_write_u32(payload, &pos, (uint32_t)block_size); corex_protocol_write_u64(payload, &pos, dynamic_shared);
    unsigned char *response = NULL; uint32_t len = 0;
    if (rpc(g_fd, OP_OCCUPANCY, payload, sizeof(payload), &response, &len) != 0 || len != 4) { free(response); return -1; }
    *blocks = (int)corex_protocol_read_u32(response); free(response); return 0;
}

static int remote_h2d(
    uint64_t allocation_id,
    uint64_t offset,
    const void *data,
    uint64_t bytes)
{
    if (bytes > UINT32_MAX - 24ULL)
        return -1;

    uint32_t payload_len = (uint32_t)(24ULL + bytes);
    unsigned char *payload = (unsigned char *)malloc(payload_len);
    if (!payload)
        return -1;

    size_t pos = 0;
    corex_protocol_write_u64(payload, &pos, allocation_id);
    corex_protocol_write_u64(payload, &pos, offset);
    corex_protocol_write_u64(payload, &pos, bytes);
    memcpy(payload + pos, data, (size_t)bytes);
    pos += (size_t)bytes;

    int rc = -1;
    if (pos == payload_len)
        rc = rpc(g_fd, OP_H2D, payload, payload_len, NULL, NULL);

    free(payload);
    return rc;
}

static int remote_d2h(
    uint64_t allocation_id,
    uint64_t offset,
    void *data_out,
    uint64_t bytes)
{
    unsigned char payload[24];
    size_t pos = 0;

    corex_protocol_write_u64(payload, &pos, allocation_id);
    corex_protocol_write_u64(payload, &pos, offset);
    corex_protocol_write_u64(payload, &pos, bytes);

    unsigned char *resp = NULL;
    uint32_t resp_len = 0;

    if (rpc(g_fd,
            OP_D2H,
            payload,
            sizeof(payload),
            &resp,
            &resp_len) != 0)
        return -1;

    if (resp_len != bytes) {
        free(resp);
        return -1;
    }

    if (bytes > 0)
        memcpy(data_out, resp, (size_t)bytes);

    free(resp);
    return 0;
}

static int remote_d2d(
    uint64_t dst_allocation_id,
    uint64_t dst_offset,
    uint64_t src_allocation_id,
    uint64_t src_offset,
    uint64_t bytes)
{
    unsigned char payload[40];
    size_t pos = 0;
    corex_protocol_write_u64(payload, &pos, dst_allocation_id);
    corex_protocol_write_u64(payload, &pos, dst_offset);
    corex_protocol_write_u64(payload, &pos, src_allocation_id);
    corex_protocol_write_u64(payload, &pos, src_offset);
    corex_protocol_write_u64(payload, &pos, bytes);
    return rpc(g_fd, OP_D2D, payload, sizeof(payload), NULL, NULL);
}

static int remote_d2d_async(uint64_t dst_id,uint64_t dst_off,uint64_t src_id,uint64_t src_off,uint64_t bytes,uint64_t stream_id)
{ unsigned char payload[48]; size_t pos=0; corex_protocol_write_u64(payload,&pos,dst_id);corex_protocol_write_u64(payload,&pos,dst_off);corex_protocol_write_u64(payload,&pos,src_id);corex_protocol_write_u64(payload,&pos,src_off);corex_protocol_write_u64(payload,&pos,bytes);corex_protocol_write_u64(payload,&pos,stream_id);return rpc(g_fd,OP_D2D_ASYNC,payload,sizeof(payload),NULL,NULL); }

static int remote_memset(
    uint64_t allocation_id,
    uint64_t offset,
    unsigned char value,
    uint64_t bytes)
{
    unsigned char payload[28];
    size_t pos = 0;
    corex_protocol_write_u64(payload, &pos, allocation_id);
    corex_protocol_write_u64(payload, &pos, offset);
    corex_protocol_write_u32(payload, &pos, value);
    corex_protocol_write_u64(payload, &pos, bytes);
    return rpc(g_fd, OP_MEMSET, payload, sizeof(payload), NULL, NULL);
}

static int remote_memset_async(
    uint64_t allocation_id,
    uint64_t offset,
    unsigned char value,
    uint64_t bytes,
    uint64_t stream_id)
{
    unsigned char payload[36];
    size_t pos = 0;
    corex_protocol_write_u64(payload, &pos, allocation_id);
    corex_protocol_write_u64(payload, &pos, offset);
    corex_protocol_write_u32(payload, &pos, value);
    corex_protocol_write_u64(payload, &pos, bytes);
    corex_protocol_write_u64(payload, &pos, stream_id);
    return rpc(g_fd, OP_MEMSET_ASYNC, payload, sizeof(payload), NULL, NULL);
}


static int remote_upload_module_bytes(
    uint32_t opcode,
    const char *wire_name,
    const void *image,
    size_t image_size,
    uint64_t *module_id_out)
{
    if (!wire_name || !image || image_size == 0 || !module_id_out)
        return -1;

    size_t name_len = strlen(wire_name);
    if (name_len == 0 || name_len >= 128 || image_size > UINT32_MAX)
        return -1;

    uint64_t total64 = 4ULL + name_len + 8ULL + image_size;
    if (total64 > UINT32_MAX)
        return -1;

    uint32_t payload_len = (uint32_t)total64;
    unsigned char *payload = (unsigned char *)malloc(payload_len);
    if (!payload)
        return -1;

    size_t pos = 0;
    corex_protocol_write_u32(payload, &pos, (uint32_t)name_len);
    memcpy(payload + pos, wire_name, name_len);
    pos += name_len;
    corex_protocol_write_u64(payload, &pos, image_size);
    memcpy(payload + pos, image, image_size);
    pos += image_size;

    unsigned char *resp = NULL;
    uint32_t resp_len = 0;
    int rc = -1;

    if (pos == payload_len &&
        rpc(g_fd,
            opcode,
            payload,
            payload_len,
            &resp,
            &resp_len) == 0 &&
        resp_len == 8) {
        uint64_t wire_id;
        memcpy(&wire_id, resp, sizeof(wire_id));
        *module_id_out = corex_protocol_from_be64(wire_id);
        rc = 0;
    }

    free(resp);
    free(payload);
    return rc;
}

static int remote_get_kernel(
    uint64_t module_id,
    const char *name,
    uint64_t *kernel_id_out)
{
    if (!name || !kernel_id_out)
        return -1;

    size_t name_len = strlen(name);
    if (name_len == 0 || name_len >= 128)
        return -1;

    uint64_t total64 = 12ULL + name_len;
    if (total64 > UINT32_MAX)
        return -1;

    uint32_t payload_len = (uint32_t)total64;
    unsigned char *payload = (unsigned char *)malloc(payload_len);
    if (!payload)
        return -1;

    size_t pos = 0;
    corex_protocol_write_u64(payload, &pos, module_id);
    corex_protocol_write_u32(payload, &pos, (uint32_t)name_len);
    memcpy(payload + pos, name, name_len);
    pos += name_len;

    unsigned char *resp = NULL;
    uint32_t resp_len = 0;
    int rc = -1;
    if (pos == payload_len &&
        rpc(g_fd, OP_GET_KERNEL, payload, payload_len, &resp, &resp_len) == 0 &&
        resp_len == 8) {
        uint64_t wire_id;
        memcpy(&wire_id, resp, sizeof(wire_id));
        *kernel_id_out = corex_protocol_from_be64(wire_id);
        rc = 0;
    }

    free(resp);
    free(payload);
    return rc;
}

static int remote_unload_module(uint64_t module_id)
{
    uint64_t wire_id = corex_protocol_to_be64(module_id);
    return rpc(g_fd, OP_UNLOAD_MODULE, &wire_id, sizeof(wire_id), NULL, NULL);
}

static int remote_create_stream_flags(unsigned int flags, uint64_t *stream_id_out)
{
    uint32_t wire_flags = htonl(flags);
    unsigned char *resp = NULL;
    uint32_t resp_len = 0;
    if (rpc(g_fd, OP_CREATE_STREAM, &wire_flags, 4, &resp, &resp_len) != 0 || resp_len != 8) {
        free(resp);
        return -1;
    }
    uint64_t wire_id;
    memcpy(&wire_id, resp, 8);
    free(resp);
    *stream_id_out = corex_protocol_from_be64(wire_id);
    return 0;
}

static int remote_create_stream_priority(unsigned int flags, int priority, uint64_t *stream_id_out)
{
    unsigned char payload[8];
    size_t pos = 0;
    corex_protocol_write_u32(payload, &pos, flags);
    corex_protocol_write_u32(payload, &pos, (uint32_t)priority);
    unsigned char *resp = NULL;
    uint32_t resp_len = 0;
    if (rpc(g_fd, OP_CREATE_STREAM_PRIORITY, payload, sizeof(payload), &resp, &resp_len) != 0 || resp_len != 8) {
        free(resp);
        return -1;
    }
    uint64_t wire_id;
    memcpy(&wire_id, resp, 8);
    free(resp);
    *stream_id_out = corex_protocol_from_be64(wire_id);
    return 0;
}

static int remote_stream_get_flags(uint64_t id, uint32_t *flags)
{
    uint64_t wire_id = corex_protocol_to_be64(id);
    unsigned char *resp = NULL; uint32_t len = 0;
    if (rpc(g_fd, OP_STREAM_GET_FLAGS, &wire_id, 8, &resp, &len) != 0 || len != 4) { free(resp); return -1; }
    *flags = corex_protocol_read_u32(resp); free(resp); return 0;
}

static int remote_stream_get_priority(uint64_t id, int *priority)
{
    uint64_t wire_id = corex_protocol_to_be64(id);
    unsigned char *resp = NULL; uint32_t len = 0;
    if (rpc(g_fd, OP_STREAM_GET_PRIORITY, &wire_id, 8, &resp, &len) != 0 || len != 4) { free(resp); return -1; }
    *priority = (int32_t)corex_protocol_read_u32(resp); free(resp); return 0;
}

static int remote_destroy_stream(uint64_t stream_id)
{
    uint64_t wire_id = corex_protocol_to_be64(stream_id);
    return rpc(g_fd, OP_DESTROY_STREAM, &wire_id, sizeof(wire_id), NULL, NULL);
}

static int remote_stream_sync(uint64_t stream_id)
{
    uint64_t wire_id = corex_protocol_to_be64(stream_id);
    return rpc(g_fd, OP_STREAM_SYNC, &wire_id, sizeof(wire_id), NULL, NULL);
}

static int remote_stream_query(uint64_t stream_id, uint32_t *state_out)
{
    CorexGeneratedcudaStreamQueryRequest request = {.stream = stream_id};
    CorexGeneratedcudaStreamQueryResponse response;
    if (corex_generated_call_cudaStreamQuery(
            generated_rpc_call, &request, &response) != 0)
        return -1;
    *state_out = response.state;
    return 0;
}

static int remote_create_event(uint64_t *event_id_out)
{
    uint32_t flags = htonl(0);
    unsigned char *resp = NULL;
    uint32_t resp_len = 0;

    if (rpc(g_fd, OP_CREATE_EVENT, &flags, sizeof(flags), &resp, &resp_len) != 0)
        return -1;
    if (resp_len != 8) {
        free(resp);
        return -1;
    }

    uint64_t wire_id;
    memcpy(&wire_id, resp, sizeof(wire_id));
    free(resp);
    *event_id_out = corex_protocol_from_be64(wire_id);
    return 0;
}

static int remote_create_event_flags(unsigned int flags, uint64_t *event_id_out)
{
    uint32_t wire_flags = htonl(flags); unsigned char *resp = NULL; uint32_t len = 0;
    if (rpc(g_fd, OP_CREATE_EVENT, &wire_flags, 4, &resp, &len) != 0 || len != 8) { free(resp); return -1; }
    uint64_t wire_id; memcpy(&wire_id, resp, 8); free(resp);
    *event_id_out = corex_protocol_from_be64(wire_id); return 0;
}

static int remote_event_elapsed(uint64_t start, uint64_t end, float *ms)
{
    unsigned char payload[16]; size_t pos = 0;
    corex_protocol_write_u64(payload, &pos, start);
    corex_protocol_write_u64(payload, &pos, end);
    unsigned char *resp = NULL; uint32_t len = 0;
    if (rpc(g_fd, OP_EVENT_ELAPSED_TIME, payload, sizeof(payload), &resp, &len) != 0 || len != 4) { free(resp); return -1; }
    uint32_t bits = corex_protocol_read_u32(resp); memcpy(ms, &bits, 4); free(resp); return 0;
}

static int remote_destroy_event(uint64_t event_id)
{
    uint64_t wire_id = corex_protocol_to_be64(event_id);
    return rpc(g_fd, OP_DESTROY_EVENT, &wire_id, sizeof(wire_id), NULL, NULL);
}

static int remote_event_record(uint64_t event_id, uint64_t stream_id)
{
    unsigned char payload[16];
    size_t pos = 0;
    corex_protocol_write_u64(payload, &pos, event_id);
    corex_protocol_write_u64(payload, &pos, stream_id);
    return rpc(g_fd, OP_EVENT_RECORD, payload, sizeof(payload), NULL, NULL);
}

static int remote_event_sync(uint64_t event_id)
{
    uint64_t wire_id = corex_protocol_to_be64(event_id);
    return rpc(g_fd, OP_EVENT_SYNC, &wire_id, sizeof(wire_id), NULL, NULL);
}

static int remote_event_query(uint64_t event_id, uint32_t *state_out)
{
    CorexGeneratedcudaEventQueryRequest request = {.event = event_id};
    CorexGeneratedcudaEventQueryResponse response;
    if (corex_generated_call_cudaEventQuery(
            generated_rpc_call, &request, &response) != 0)
        return -1;
    *state_out = response.state;
    return 0;
}

static int remote_stream_wait_event(uint64_t stream_id, uint64_t event_id)
{
    unsigned char payload[20];
    size_t pos = 0;
    corex_protocol_write_u64(payload, &pos, stream_id);
    corex_protocol_write_u64(payload, &pos, event_id);
    corex_protocol_write_u32(payload, &pos, 0);
    return rpc(g_fd, OP_STREAM_WAIT_EVENT, payload, sizeof(payload), NULL, NULL);
}

static int remote_h2d_async_submit(
    uint64_t allocation_id,
    uint64_t offset,
    uint64_t stream_id,
    const void *data,
    uint64_t bytes,
    uint64_t *transfer_id_out)
{
    if (!data || !transfer_id_out || bytes == 0 || bytes > UINT32_MAX - 32ULL)
        return -1;

    uint32_t payload_len = (uint32_t)(32ULL + bytes);
    unsigned char *payload = (unsigned char *)malloc(payload_len);
    if (!payload)
        return -1;

    size_t pos = 0;
    corex_protocol_write_u64(payload, &pos, allocation_id);
    corex_protocol_write_u64(payload, &pos, offset);
    corex_protocol_write_u64(payload, &pos, stream_id);
    corex_protocol_write_u64(payload, &pos, bytes);
    memcpy(payload + pos, data, (size_t)bytes);
    pos += (size_t)bytes;

    unsigned char *resp = NULL;
    uint32_t resp_len = 0;
    int rc = -1;

    if (pos == payload_len &&
        rpc(g_fd,
            OP_H2D_ASYNC_SUBMIT,
            payload,
            payload_len,
            &resp,
            &resp_len) == 0 &&
        resp_len == 8) {
        uint64_t wire_id;
        memcpy(&wire_id, resp, sizeof(wire_id));
        *transfer_id_out = corex_protocol_from_be64(wire_id);
        rc = 0;
    }

    free(resp);
    free(payload);
    return rc;
}

static int remote_d2h_async_submit(
    uint64_t allocation_id,
    uint64_t offset,
    uint64_t stream_id,
    uint64_t bytes,
    uint64_t *transfer_id_out)
{
    if (!transfer_id_out || bytes == 0 || bytes > UINT32_MAX)
        return -1;

    unsigned char payload[32];
    size_t pos = 0;
    corex_protocol_write_u64(payload, &pos, allocation_id);
    corex_protocol_write_u64(payload, &pos, offset);
    corex_protocol_write_u64(payload, &pos, stream_id);
    corex_protocol_write_u64(payload, &pos, bytes);

    unsigned char *resp = NULL;
    uint32_t resp_len = 0;

    if (rpc(g_fd,
            OP_D2H_ASYNC_SUBMIT,
            payload,
            sizeof(payload),
            &resp,
            &resp_len) != 0)
        return -1;

    if (resp_len != 8) {
        free(resp);
        return -1;
    }

    uint64_t wire_id;
    memcpy(&wire_id, resp, sizeof(wire_id));
    free(resp);
    *transfer_id_out = corex_protocol_from_be64(wire_id);
    return 0;
}

static int remote_memcpy2d_h2d_async(uint64_t id,uint64_t off,uint64_t pitch,uint64_t width,uint64_t height,uint64_t stream_id,const void *data,uint64_t *transfer_id)
{uint64_t bytes=width*height;if(bytes>UINT32_MAX-48)return -1;uint32_t len=(uint32_t)(48+bytes);unsigned char*p=(unsigned char*)malloc(len);if(!p)return -1;size_t pos=0;corex_protocol_write_u64(p,&pos,id);corex_protocol_write_u64(p,&pos,off);corex_protocol_write_u64(p,&pos,pitch);corex_protocol_write_u64(p,&pos,width);corex_protocol_write_u64(p,&pos,height);corex_protocol_write_u64(p,&pos,stream_id);memcpy(p+pos,data,(size_t)bytes);unsigned char*r=NULL;uint32_t rl=0;int rc=rpc(g_fd,OP_MEMCPY_2D_H2D_ASYNC,p,len,&r,&rl);if(!rc&&rl==8)*transfer_id=corex_protocol_read_u64(r);else rc=-1;free(r);free(p);return rc;}
static int remote_memcpy2d_d2h_async(uint64_t id,uint64_t off,uint64_t pitch,uint64_t width,uint64_t height,uint64_t stream_id,uint64_t *transfer_id)
{unsigned char p[48];size_t pos=0;corex_protocol_write_u64(p,&pos,id);corex_protocol_write_u64(p,&pos,off);corex_protocol_write_u64(p,&pos,pitch);corex_protocol_write_u64(p,&pos,width);corex_protocol_write_u64(p,&pos,height);corex_protocol_write_u64(p,&pos,stream_id);unsigned char*r=NULL;uint32_t rl=0;int rc=rpc(g_fd,OP_MEMCPY_2D_D2H_ASYNC,p,sizeof(p),&r,&rl);if(!rc&&rl==8)*transfer_id=corex_protocol_read_u64(r);else rc=-1;free(r);return rc;}

static int remote_transfer_query(uint64_t transfer_id, uint32_t *state_out)
{
    if (!state_out)
        return -1;

    uint64_t wire_id = corex_protocol_to_be64(transfer_id);
    unsigned char *resp = NULL;
    uint32_t resp_len = 0;

    if (rpc(g_fd,
            OP_TRANSFER_QUERY,
            &wire_id,
            sizeof(wire_id),
            &resp,
            &resp_len) != 0)
        return -1;

    if (resp_len != 4) {
        free(resp);
        return -1;
    }

    uint32_t wire_state;
    memcpy(&wire_state, resp, sizeof(wire_state));
    free(resp);
    *state_out = ntohl(wire_state);
    return 0;
}

static int remote_transfer_wait(
    uint64_t transfer_id,
    void *data_out,
    uint32_t expected_bytes)
{
    uint64_t wire_id = corex_protocol_to_be64(transfer_id);
    unsigned char *resp = NULL;
    uint32_t resp_len = 0;

    if (rpc(g_fd,
            OP_TRANSFER_WAIT,
            &wire_id,
            sizeof(wire_id),
            &resp,
            &resp_len) != 0)
        return -1;

    if (resp_len != expected_bytes) {
        free(resp);
        return -1;
    }

    if (expected_bytes > 0) {
        if (!data_out) {
            free(resp);
            return -1;
        }
        memcpy(data_out, resp, expected_bytes);
    }

    free(resp);
    return 0;
}


static int remote_get_device_info(
    uint32_t logical_device,
    CorexRemoteDeviceInfo *info_out)
{
    if (!info_out)
        return -1;

    uint32_t wire_device = htonl(logical_device);
    unsigned char *resp = NULL;
    uint32_t resp_len = 0;

    if (rpc(
            g_fd,
            OP_GET_DEVICE_INFO,
            &wire_device,
            sizeof(wire_device),
            &resp,
            &resp_len) != 0)
        return -1;

    memset(info_out, 0, sizeof(*info_out));

    size_t pos = 0;
    uint32_t dto_version = 0;
    uint32_t returned_device = 0;

#define TAKE32(dst) \
    do { \
        if (corex_protocol_take_u32(resp, resp_len, &pos, &(dst)) != 0) \
            goto parse_fail; \
    } while (0)

#define TAKE64(dst) \
    do { \
        if (corex_protocol_take_u64(resp, resp_len, &pos, &(dst)) != 0) \
            goto parse_fail; \
    } while (0)

    TAKE32(dto_version);
    TAKE32(returned_device);

    if (dto_version != COREX_REMOTE_DEVICE_INFO_DTO_VERSION ||
        returned_device != logical_device)
        goto parse_fail;

    if (pos > resp_len ||
        resp_len - pos < COREX_REMOTE_DEVICE_NAME_BYTES)
        goto parse_fail;

    memcpy(
        info_out->name,
        resp + pos,
        COREX_REMOTE_DEVICE_NAME_BYTES);
    info_out->name[COREX_REMOTE_DEVICE_NAME_BYTES - 1] = '\0';
    pos += COREX_REMOTE_DEVICE_NAME_BYTES;

    if (pos > resp_len ||
        resp_len - pos < COREX_REMOTE_DEVICE_UUID_BYTES)
        goto parse_fail;
    memcpy(info_out->uuid, resp + pos, COREX_REMOTE_DEVICE_UUID_BYTES);
    pos += COREX_REMOTE_DEVICE_UUID_BYTES;

    TAKE64(info_out->total_global_mem);
    TAKE64(info_out->free_mem);
    TAKE64(info_out->shared_mem_per_block);

    TAKE32(info_out->regs_per_block);
    TAKE32(info_out->warp_size);
    TAKE64(info_out->mem_pitch);

    TAKE32(info_out->max_threads_per_block);
    for (size_t i = 0; i < 3; ++i)
        TAKE32(info_out->max_threads_dim[i]);
    for (size_t i = 0; i < 3; ++i)
        TAKE32(info_out->max_grid_size[i]);

    TAKE32(info_out->clock_rate);
    TAKE64(info_out->total_const_mem);

    TAKE32(info_out->major);
    TAKE32(info_out->minor);

    TAKE64(info_out->texture_alignment);

    TAKE32(info_out->device_overlap);
    TAKE32(info_out->multi_processor_count);
    TAKE32(info_out->kernel_exec_timeout_enabled);
    TAKE32(info_out->integrated);
    TAKE32(info_out->can_map_host_memory);
    TAKE32(info_out->compute_mode);
    TAKE32(info_out->concurrent_kernels);
    TAKE32(info_out->ecc_enabled);
    TAKE32(info_out->pci_bus_id);
    TAKE32(info_out->pci_device_id);
    TAKE32(info_out->tcc_driver);
    TAKE32(info_out->memory_clock_rate);
    TAKE32(info_out->memory_bus_width);
    TAKE32(info_out->l2_cache_size);
    TAKE32(info_out->max_threads_per_multiprocessor);
    TAKE32(info_out->async_engine_count);
    TAKE32(info_out->unified_addressing);

#undef TAKE32
#undef TAKE64

    if (pos != resp_len)
        goto parse_fail_no_macros;

    free(resp);
    return 0;

parse_fail:
#undef TAKE32
#undef TAKE64
parse_fail_no_macros:
    free(resp);
    return -1;
}

static int align_up_size(size_t value, size_t alignment, size_t *out)
{
    if (alignment == 0)
        return -1;

    size_t mask = alignment - 1;
    if ((alignment & mask) != 0)
        return -1;
    if (value > SIZE_MAX - mask)
        return -1;

    *out = (value + mask) & ~mask;
    return 0;
}

static int ensure_arena(void)
{
    if (g_va_arena)
        return 0;

    void *p = mmap(NULL,
                   (size_t)G6A_VA_ARENA_BYTES,
                   PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                   -1,
                   0);

    if (p == MAP_FAILED)
        return -1;

    g_va_arena = (unsigned char *)p;
    g_va_next = 0;

    printf("G6A_VA_ARENA base=%p bytes=%llu protection=PROT_NONE\n",
           (void *)g_va_arena,
           (unsigned long long)G6A_VA_ARENA_BYTES);

    return 0;
}

static VirtualAllocation *find_free_slot(void)
{
    for (size_t i = 0; i < G6A_MAX_ALLOCS; ++i) {
        if (!g_allocs[i].live)
            return &g_allocs[i];
    }
    return NULL;
}

static VirtualAllocation *find_exact_live_base(const void *ptr)
{
    uintptr_t value = (uintptr_t)ptr;

    for (size_t i = 0; i < G6A_MAX_ALLOCS; ++i) {
        if (g_allocs[i].live &&
            g_allocs[i].session_generation == g_active_session_generation &&
            g_allocs[i].virtual_base == value)
            return &g_allocs[i];
    }

    return NULL;
}

static ResolveResult resolve_remote_ptr_mode(
    const void *ptr,
    size_t access_bytes,
    ResolvedRemotePtr *resolved, int graph_resources)
{
    uintptr_t value = (uintptr_t)ptr;

    for (size_t i = 0; i < G6A_MAX_ALLOCS; ++i) {
        const VirtualAllocation *a = &g_allocs[i];
        if (!a->live ||
            a->session_generation != g_active_session_generation)
            continue;

        uintptr_t base = a->virtual_base;
        uintptr_t end = base + a->size;

        if (value < base || value > end)
            continue;
        if(!graph_resources && a->graph_id && !a->graph_active) return RESOLVE_GRAPH_RESERVED;

        size_t offset = (size_t)(value - base);
        if (offset > a->size || access_bytes > a->size - offset)
            return RESOLVE_OOB;

        if (access_bytes > 0 && offset == a->size)
            return RESOLVE_OOB;

        resolved->allocation_id = a->allocation_id;
        resolved->byte_offset = (uint64_t)offset;

        printf("G6A_PTR_RESOLVE ptr=%p allocation_id=%llu offset=%llu bytes=%zu\n",
               ptr,
               (unsigned long long)resolved->allocation_id,
               (unsigned long long)resolved->byte_offset,
               access_bytes);

        return RESOLVE_OK;
    }

    return RESOLVE_INVALID;
}

static ResolveResult resolve_remote_ptr(const void *ptr,size_t bytes,ResolvedRemotePtr *out)
{ return resolve_remote_ptr_mode(ptr,bytes,out,0); }

static int pointer_in_remote_arena(const void *ptr)
{
    if (!ptr || !g_va_arena)
        return 0;
    uintptr_t value = (uintptr_t)ptr;
    uintptr_t base = (uintptr_t)g_va_arena;
    return value >= base && value - base < G6A_VA_ARENA_BYTES;
}

static struct corexCudaStreamHandle *resolve_stream_handle(cudaStream_t stream)
{
    if (!stream)
        return NULL;

    for (size_t i = 0; i < g_stream_handle_next; ++i) {
        struct corexCudaStreamHandle *h = &g_stream_handles[i];
        if ((cudaStream_t)h != stream)
            continue;
        if (h->cookie != G6C_STREAM_COOKIE || !h->live ||
            h->session_generation != g_active_session_generation)
            return NULL;
        return h;
    }

    return NULL;
}

static struct corexCudaEventHandle *resolve_event_handle(cudaEvent_t event)
{
    if (!event)
        return NULL;

    for (size_t i = 0; i < g_event_handle_next; ++i) {
        struct corexCudaEventHandle *h = &g_event_handles[i];
        if ((cudaEvent_t)h != event)
            continue;
        if (h->cookie != G6C_EVENT_COOKIE || !h->live ||
            h->session_generation != g_active_session_generation)
            return NULL;
        return h;
    }

    return NULL;
}


static struct corexRemoteModuleHandle *resolve_module_handle(corexRemoteModule_t module)
{
    if (!module)
        return NULL;
    for (size_t i = 0; i < g_module_handle_next; ++i) {
        struct corexRemoteModuleHandle *h = &g_module_handles[i];
        if ((corexRemoteModule_t)h != module)
            continue;
        if (h->cookie != G6D_MODULE_COOKIE || !h->live ||
            h->session_generation != g_active_session_generation)
            return NULL;
        return h;
    }
    return NULL;
}

static corexRemoteKernelHandle *resolve_kernel_reference(const void *func)
{
    if (!func)
        return NULL;

    for (size_t i = 0; i < g_kernel_handle_next; ++i) {
        corexRemoteKernelHandle *h = &g_kernel_handles[i];

        if (h->cookie != G6D_KERNEL_COOKIE || !h->live ||
            h->session_generation != g_active_session_generation)
            continue;

        if ((const void *)h == func)
            return h;

        if (h->origin == G7D_KERNEL_ORIGIN_COMPILER &&
            h->host_fun == func)
            return h;
    }

    return NULL;
}

static corexRemoteKernelHandle *find_live_compiler_kernel_by_host_fun(
    const void *host_fun)
{
    if (!host_fun)
        return NULL;

    for (size_t i = 0; i < g_kernel_handle_next; ++i) {
        corexRemoteKernelHandle *h = &g_kernel_handles[i];

        if (h->cookie != G6D_KERNEL_COOKIE || !h->live ||
            h->session_generation != g_active_session_generation)
            continue;
        if (h->origin != G7D_KERNEL_ORIGIN_COMPILER)
            continue;
        if (h->host_fun == host_fun)
            return h;
    }

    return NULL;
}

static void invalidate_local_module_kernels(uint64_t module_id)
{
    for (size_t i = 0; i < g_kernel_handle_next; ++i) {
        corexRemoteKernelHandle *h = &g_kernel_handles[i];
        if (h->live && h->module_id == module_id) {
            printf("G6D_KERNEL_TOKEN_INVALIDATE token=%p host_fun=%p kernel_id=%llu module_id=%llu name=%s origin=%s\n",
                   (void *)h,
                   h->host_fun,
                   (unsigned long long)h->kernel_id,
                   (unsigned long long)module_id,
                   h->name,
                   h->origin == G7D_KERNEL_ORIGIN_COMPILER ? "COMPILER" : "CONTROLLED");
            h->live = 0;
            h->kernel_id = 0;
        }
    }
}


static G7CFatbinRegistration *g7c_resolve_registration(void **handle)
{
    if (!handle)
        return NULL;

    for (size_t i = 0; i < g_g7c_registration_next; ++i) {
        G7CFatbinRegistration *reg = &g_g7c_registrations[i];
        if ((void **)reg != handle)
            continue;
        if (reg->cookie != G7C_REG_COOKIE)
            return NULL;
        if (reg->session_generation != 0 &&
            reg->session_generation != g_active_session_generation)
            return NULL;
        return reg;
    }

    return NULL;
}

static const char *g7c_registration_state_name(G7CRegistrationState state)
{
    switch (state) {
    case G7C_REG_REGISTERING:
        return "REGISTERING";
    case G7C_REG_REMOTE_READY:
        return "REMOTE_READY";
    case G7C_REG_LIVE:
        return "LIVE";
    case G7C_REG_FAILED:
        return "FAILED";
    case G7C_REG_UNLOAD_FAILED:
        return "UNLOAD_FAILED";
    case G7C_REG_DEAD:
        return "DEAD";
    case G7C_REG_EMPTY:
    default:
        return "EMPTY";
    }
}

static cudaError_t module_load_bytes_after_runtime(
    const char *wire_name,
    const void *image,
    size_t image_size,
    corexRemoteModule_t *module_out)
{
    if (!wire_name || !image || image_size == 0 || !module_out)
        return cudaErrorInvalidValue;

    *module_out = NULL;

    if (g_module_handle_next >= G6D_MAX_MODULE_HANDLES)
        return cudaErrorMemoryAllocation;

    uint64_t module_id = 0;
    if (remote_upload_module_bytes(
            OP_UPLOAD_MODULE,
            wire_name,
            image,
            image_size,
            &module_id) != 0)
        return map_last_rpc_error(cudaErrorUnknown);

    struct corexRemoteModuleHandle *h =
        &g_module_handles[g_module_handle_next++];
    memset(h, 0, sizeof(*h));
    h->cookie = G6D_MODULE_COOKIE;
    h->session_generation = g_active_session_generation;
    h->module_id = module_id;
    h->live = 1;
    h->library_image = (unsigned char *)malloc(image_size);
    if (!h->library_image) {
        (void)remote_unload_module(module_id);
        h->live = 0;
        h->module_id = 0;
        return cudaErrorMemoryAllocation;
    }
    memcpy(h->library_image, image, image_size);
    h->library_image_size = image_size;

    *module_out = (corexRemoteModule_t)h;
    return cudaSuccess;
}

static cudaError_t module_unload_after_runtime(corexRemoteModule_t module)
{
    struct corexRemoteModuleHandle *h = resolve_module_handle(module);
    if (!h)
        return cudaErrorInvalidResourceHandle;

    uint64_t module_id = h->module_id;
    for(size_t i=0;i<G6A_MAX_ALLOCS;++i) {
        VirtualAllocation *allocation=&g_allocs[i];
        if(allocation->live && allocation->session_generation==g_active_session_generation &&
           allocation->parent_module_id==module_id) {
            cudaError_t result=drain_allocation_transfers_blocking(allocation->allocation_id);
            if(result!=cudaSuccess)return result;
        }
    }
    if (remote_unload_module(module_id) != 0)
        return map_last_rpc_error(cudaErrorUnknown);

    invalidate_local_module_kernels(module_id);
    for(size_t i=0;i<G6A_MAX_ALLOCS;++i)
        if(g_allocs[i].live && g_allocs[i].session_generation==g_active_session_generation &&
           g_allocs[i].parent_module_id==module_id) g_allocs[i].live=0;
    free(h->library_image);h->library_image=NULL;h->library_image_size=0;
    h->live = 0;
    h->module_id = 0;

    printf("G6D_MODULE_UNLOAD handle=%p module_id=%llu result=PASS tombstone=YES\n",
           (void *)module,
           (unsigned long long)module_id);
    return cudaSuccess;
}

typedef struct {
    cudaError_t last_error;
    uint32_t remote_status;
    int rpc_transport_error;
} G7CHiddenErrorSnapshot;

static G7CHiddenErrorSnapshot g7c_snapshot_hidden_error_state(void)
{
    G7CHiddenErrorSnapshot snapshot;
    snapshot.last_error = g_last_error;
    snapshot.remote_status = g_last_remote_status;
    snapshot.rpc_transport_error = g_last_rpc_transport_error;
    return snapshot;
}

static void g7c_restore_hidden_error_state(G7CHiddenErrorSnapshot snapshot)
{
    g_last_error = snapshot.last_error;
    g_last_remote_status = snapshot.remote_status;
    g_last_rpc_transport_error = snapshot.rpc_transport_error;
}

static cudaError_t g7c_hidden_module_load_bytes(
    const char *wire_name,
    const void *image,
    size_t image_size,
    corexRemoteModule_t *module_out)
{
    G7CHiddenErrorSnapshot snapshot =
        g7c_snapshot_hidden_error_state();

    cudaError_t result = ensure_runtime();
    if (result == cudaSuccess) {
        result =
            module_load_bytes_after_runtime(
                wire_name,
                image,
                image_size,
                module_out);
    }

    g7c_restore_hidden_error_state(snapshot);
    return result;
}

static cudaError_t g7c_hidden_module_unload(corexRemoteModule_t module)
{
    G7CHiddenErrorSnapshot snapshot =
        g7c_snapshot_hidden_error_state();

    cudaError_t result = module_unload_after_runtime(module);

    g7c_restore_hidden_error_state(snapshot);
    return result;
}

static HiddenTransfer *find_free_hidden_transfer(void)
{
    for (size_t i = 0; i < G6C_MAX_HIDDEN_TRANSFERS; ++i) {
        if (!g_hidden_transfers[i].live)
            return &g_hidden_transfers[i];
    }
    return NULL;
}

static size_t live_hidden_transfer_count(void)
{
    size_t count = 0;
    for (size_t i = 0; i < G6C_MAX_HIDDEN_TRANSFERS; ++i) {
        if (g_hidden_transfers[i].live)
            count++;
    }
    return count;
}

static int transfer_covered_by_frontier(
    const HiddenTransfer *t,
    const uint64_t *frontier)
{
    if (!t || !t->live || !frontier)
        return 0;
    if (t->origin_stream_slot >= G6E_FRONTIER_SLOTS)
        return 0;
    return t->origin_stream_seq <= frontier[t->origin_stream_slot];
}

static HiddenTransfer *oldest_matching_transfer(
    const uint64_t *frontier,
    int match_allocation,
    uint64_t allocation_id)
{
    HiddenTransfer *best = NULL;

    for (size_t i = 0; i < G6C_MAX_HIDDEN_TRANSFERS; ++i) {
        HiddenTransfer *t = &g_hidden_transfers[i];
        if (!t->live)
            continue;
        if (frontier && !transfer_covered_by_frontier(t, frontier))
            continue;
        if (match_allocation && t->allocation_id != allocation_id)
            continue;
        if (!best || t->submit_order < best->submit_order)
            best = t;
    }

    return best;
}

static cudaError_t consume_hidden_transfer(HiddenTransfer *t)
{
    if (!t || !t->live)
        G6E_RETURN(cudaErrorUnknown);

    uint32_t expected =
        t->kind == HIDDEN_TRANSFER_D2H ? (uint32_t)t->bytes : 0u;
    void *dst = t->kind == HIDDEN_TRANSFER_D2H ? t->host_dst : NULL;

    if (t->kind != HIDDEN_TRANSFER_D2H_2D && t->kind != HIDDEN_TRANSFER_D2H_3D &&
        remote_transfer_wait(t->transfer_id, dst, expected) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));

    if (t->kind == HIDDEN_TRANSFER_D2H_2D || t->kind == HIDDEN_TRANSFER_D2H_3D) {
        unsigned char *flat = (unsigned char *)malloc(t->bytes);
        if (!flat) G6E_RETURN(cudaErrorMemoryAllocation);
        if (remote_transfer_wait(t->transfer_id, flat, (uint32_t)t->bytes) != 0) { free(flat); G6E_RETURN(map_last_rpc_error(cudaErrorUnknown)); }
        size_t depth=t->kind==HIDDEN_TRANSFER_D2H_3D?t->depth:1;
        for (size_t z=0; z<depth; ++z)
            for (size_t y=0; y<t->height; ++y)
                memcpy((unsigned char *)t->host_dst + z*t->host_slice_pitch + y*t->host_pitch,
                       flat + (z*t->height+y)*t->width, t->width);
        free(flat);
    }

    printf("G6C_TRANSFER_DRAIN transfer_id=%llu kind=%s origin_stream_slot=%zu seq=%llu bytes=%zu host_visible=%s retire=YES\n",
           (unsigned long long)t->transfer_id,
           (t->kind == HIDDEN_TRANSFER_H2D || t->kind == HIDDEN_TRANSFER_H2D_2D || t->kind == HIDDEN_TRANSFER_H2D_3D) ? "H2D" : "D2H",
           t->origin_stream_slot,
           (unsigned long long)t->origin_stream_seq,
           t->bytes,
           (t->kind == HIDDEN_TRANSFER_D2H || t->kind == HIDDEN_TRANSFER_D2H_2D || t->kind == HIDDEN_TRANSFER_D2H_3D) ? "YES" : "N/A");

    memset(t, 0, sizeof(*t));
    return cudaSuccess;
}

static cudaError_t drain_frontier_blocking(const uint64_t *frontier)
{
    for (;;) {
        HiddenTransfer *t = oldest_matching_transfer(frontier, 0, 0);
        if (!t)
            return cudaSuccess;

        cudaError_t err = consume_hidden_transfer(t);
        if (err != cudaSuccess)
            G6E_RETURN(err);
    }
}

/*
 * Query paths must remain non-blocking. First prove that every covered live
 * TransferID is READY; only then consume them. For an exact causal frontier,
 * a READY Stream/Event implies these transfer events are READY as well.
 */
static cudaError_t drain_frontier_if_ready(
    const uint64_t *frontier,
    int *all_ready_out)
{
    if (!all_ready_out)
        G6E_RETURN(cudaErrorInvalidValue);

    *all_ready_out = 1;

    for (size_t i = 0; i < G6C_MAX_HIDDEN_TRANSFERS; ++i) {
        HiddenTransfer *t = &g_hidden_transfers[i];
        if (!transfer_covered_by_frontier(t, frontier))
            continue;

        uint32_t state = STREAM_STATE_READY;
        if (remote_transfer_query(t->transfer_id, &state) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));

        if (state == STREAM_STATE_PENDING) {
            *all_ready_out = 0;
            return cudaSuccess;
        }
        if (state != STREAM_STATE_READY)
            G6E_RETURN(cudaErrorUnknown);
    }

    return drain_frontier_blocking(frontier);
}

static cudaError_t drain_all_transfers_blocking(void)
{
    for (;;) {
        HiddenTransfer *t = oldest_matching_transfer(NULL, 0, 0);
        if (!t)
            return cudaSuccess;

        cudaError_t err = consume_hidden_transfer(t);
        if (err != cudaSuccess)
            G6E_RETURN(err);
    }
}

static cudaError_t drain_allocation_transfers_blocking(uint64_t allocation_id)
{
    for (;;) {
        HiddenTransfer *t =
            oldest_matching_transfer(NULL, 1, allocation_id);
        if (!t)
            return cudaSuccess;

        cudaError_t err = consume_hidden_transfer(t);
        if (err != cudaSuccess)
            G6E_RETURN(err);
    }
}

static void frontier_merge(uint64_t *dst, const uint64_t *src)
{
    if (!dst || !src)
        return;

    for (size_t i = 0; i < G6E_FRONTIER_SLOTS; ++i) {
        if (src[i] > dst[i])
            dst[i] = src[i];
    }
}

typedef struct {
    uint64_t stream_id;
    size_t slot_index;
    uint64_t *frontier;
    uint64_t *next_transfer_seq;
    int is_default;
    int nonblocking;
} G6EStreamView;

static int get_stream_view(cudaStream_t stream, G6EStreamView *view)
{
    if (!view)
        return -1;
    memset(view, 0, sizeof(*view));

    if (stream == NULL) {
        if (!g_default_frontier)
            return -1;
        view->stream_id = 0;
        view->slot_index = G6E_DEFAULT_STREAM_SLOT;
        view->frontier = g_default_frontier;
        view->next_transfer_seq = &g_default_next_transfer_seq;
        view->is_default = 1;
        return 0;
    }

    struct corexCudaStreamHandle *h = resolve_stream_handle(stream);
    if (!h)
        return -1;
    view->stream_id = h->stream_id;
    view->slot_index = h->slot_index;
    view->frontier = h->frontier;
    view->next_transfer_seq = &h->next_transfer_seq;
        view->is_default = 0;
    view->nonblocking = (h->flags & cudaStreamNonBlocking) != 0;
    return 0;
}

/*
 * Gate 6E V1 models CUDA legacy default-stream ordering conservatively.
 * All explicit streams are CU_STREAM_DEFAULT (blocking streams).
 */
static void apply_legacy_default_ordering(G6EStreamView *view)
{
    if (!view || !view->frontier || !g_default_frontier)
        return;

    if (view->is_default) {
        for (size_t i = 0; i < g_stream_handle_next; ++i) {
            if (g_stream_handles[i].live && g_stream_handles[i].frontier)
                frontier_merge(g_default_frontier, g_stream_handles[i].frontier);
        }
    } else {
        if (!view->nonblocking)
            frontier_merge(view->frontier, g_default_frontier);
    }
}

static void shutdown_atexit(void)
{
    corexRemoteRuntimeShutdown();
}

static cudaError_t ensure_runtime(void)
{
    if (g_lifecycle == COREX_RUNTIME_ACTIVE && g_fd >= 0)
        return cudaSuccess;

    if (g_lifecycle == COREX_RUNTIME_SHUTTING_DOWN)
        G6E_RETURN(cudaErrorInitializationError);

    if (g_next_session_generation == 0)
        G6E_RETURN(cudaErrorInitializationError);

    if (ensure_arena() != 0)
        G6E_RETURN(cudaErrorMemoryAllocation);

    if (!g_default_frontier) {
        g_default_frontier =
            (uint64_t *)calloc(G6E_FRONTIER_SLOTS, sizeof(uint64_t));
        if (!g_default_frontier)
            G6E_RETURN(cudaErrorMemoryAllocation);
    }

    g_fd = connect_server();
    if (g_fd < 0) {
        g_lifecycle = COREX_RUNTIME_DISCONNECTED;
        G6E_RETURN(cudaErrorInitializationError);
    }

    g_active_session_generation = g_next_session_generation++;
    g_lifecycle = COREX_RUNTIME_ACTIVE;
    g_hello_state = COREX_HELLO_UNDETERMINED;
    memset(&g_hello, 0, sizeof(g_hello));

    unsigned char *hello_payload = NULL;
    uint32_t hello_length = 0;
    if (rpc(g_fd, OP_HELLO, NULL, 0, &hello_payload, &hello_length) == 0) {
        if (corex_protocol_decode_hello(hello_payload, hello_length, &g_hello) != 0) {
            free(hello_payload);
            mark_session_failed_locked("MALFORMED_HELLO_PAYLOAD");
            G6E_RETURN(cudaErrorInitializationError);
        }
        free(hello_payload);
        g_hello_state = COREX_HELLO_NEGOTIATED;
        printf("M2_S2_HELLO=NEGOTIATED server=%u.%u.%u backend=%u backend_version=%u devices=%u profile=%u capabilities=%u\n",
               g_hello.server_major, g_hello.server_minor, g_hello.server_patch,
               g_hello.backend_id, g_hello.backend_version, g_hello.device_count,
               g_hello.device_profile_id, g_hello.capability_count);
    } else if (!g_last_rpc_transport_error && g_last_remote_status == ST_BAD_REQUEST) {
        g_hello_state = COREX_HELLO_LEGACY_V3;
        g_last_remote_status = ST_OK;
        printf("M2_S2_HELLO=LEGACY_V3 capabilities=UNKNOWN\n");
    } else {
        if (g_fd >= 0)
            mark_session_failed_locked("HELLO_REJECTED");
        G6E_RETURN(cudaErrorInitializationError);
    }

    if (!g_shutdown_registered) {
        if (atexit(shutdown_atexit) == 0)
            g_shutdown_registered = 1;
    }

    printf("G6E_REMOTE_SESSION=CONNECTED generation=%llu host=%s port=%d protocol=CRX9 version=%u default_stream=LEGACY\n",
           (unsigned long long)g_active_session_generation,
           remote_server_host(),
           remote_server_port(),
           CRX_PROTOCOL_VERSION);

    return cudaSuccess;
}

static int corexRemoteGetDeviceInfoInternal_locked(
    uint32_t logical_device,
    CorexRemoteDeviceInfo *info_out)
{
    if (!info_out)
        return (int)record_error(cudaErrorInvalidValue);

    if (logical_device != 0)
        return (int)record_error(cudaErrorInvalidDevice);

    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        return (int)record_error(init);

    if (remote_get_device_info(logical_device, info_out) != 0)
        return (int)record_error(
            map_last_rpc_error(cudaErrorUnknown));

    return (int)cudaSuccess;
}

int corexRemoteRecordErrorInternal(int error_code)
{
    return (int)record_error((cudaError_t)error_code);
}

static cudaError_t cudaGetDeviceCount_locked(int *count)
{
    if (!count)
        G6E_RETURN(cudaErrorInvalidValue);

    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    /* Gate 6A contract: one configured remote endpoint/device. */
    *count = 1;
    return cudaSuccess;
}

static cudaError_t cudaGetDevice_locked(int *device)
{
    if (!device)
        G6E_RETURN(cudaErrorInvalidValue);

    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    *device = g_current_device;
    return cudaSuccess;
}

static cudaError_t cudaDriverGetVersion_locked(int *version)
{
    if (!version) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    if (remote_version_query(OP_GET_DRIVER_VERSION, version) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    return cudaSuccess;
}

static cudaError_t cudaRuntimeGetVersion_locked(int *version)
{
    if (!version) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    if (remote_version_query(OP_GET_RUNTIME_VERSION, version) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    return cudaSuccess;
}

static cudaError_t cudaDeviceGetAttribute_locked(int *value, cudaDeviceAttr attr, int device)
{
    if (!value) G6E_RETURN(cudaErrorInvalidValue);
    if (device != 0) G6E_RETURN(cudaErrorInvalidDevice);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    if (remote_device_get_attribute((int)attr, device, value) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorInvalidValue));
    return cudaSuccess;
}

static cudaError_t cudaDeviceGetPCIBusId_locked(char *pci_bus_id, int length,
                                                int device)
{
    if (!pci_bus_id || length <= 0) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    CorexGeneratedcudaDeviceGetPCIBusIdResponse response;
    if (remote_device_get_pci_bus_id(device, &response) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorInvalidValue));
    size_t required = (size_t)response.pci_bus_id_length + 1u;
    if ((size_t)length < required) {
        pci_bus_id[0] = '\0';
        G6E_RETURN(cudaErrorInvalidValue);
    }
    memcpy(pci_bus_id, response.pci_bus_id, required);
    return cudaSuccess;
}

static cudaError_t cudaDeviceGetByPCIBusId_locked(int *device,
                                                  const char *pci_bus_id)
{
    if (!device || !pci_bus_id) G6E_RETURN(cudaErrorInvalidValue);
    size_t max_bytes = COREX_GENERATED_CUDADEVICEGETBYPCIBUSID_REQUEST_PCI_BUS_ID_MAX_BYTES;
    size_t length = strnlen(pci_bus_id, max_bytes + 1u);
    if (length > max_bytes)
        G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    int result = -1;
    if (remote_device_get_by_pci_bus_id(pci_bus_id, length, &result) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorInvalidValue));
    *device = result;
    return cudaSuccess;
}

static cudaError_t cudaGetDeviceFlags_locked(unsigned int *flags)
{
    if (!flags) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    if (remote_get_device_flags(flags) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    return cudaSuccess;
}

static cudaError_t cudaDeviceGetStreamPriorityRange_locked(int *least_priority, int *greatest_priority)
{
    if (!least_priority || !greatest_priority) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    if (remote_get_priority_range(least_priority, greatest_priority) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    return cudaSuccess;
}

static cudaError_t cudaDeviceGetLimit_locked(size_t *value, cudaLimit limit)
{
    if (!value || (int)limit < 0 || (int)limit > 6) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    if (remote_get_limit((int)limit, value) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorNotSupported));
    return cudaSuccess;
}

static cudaError_t cudaDeviceGetCacheConfig_locked(cudaFuncCache *config)
{
    if (!config) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    int value = 0;
    if (remote_get_cache_config(&value) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    *config = (cudaFuncCache)value;
    return cudaSuccess;
}

static cudaError_t cudaDeviceGetSharedMemConfig_locked(cudaSharedMemConfig *config)
{
    if (!config) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    int value = 0;
    if (remote_get_shared_mem_config(&value) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    *config = (cudaSharedMemConfig)value;
    return cudaSuccess;
}

static cudaError_t cudaFuncGetAttributes_locked(cudaFuncAttributes *attr, const void *func)
{
    if (!attr || !func) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    corexRemoteKernelHandle *kernel = resolve_kernel_reference(func);
    if (!kernel) G6E_RETURN(cudaErrorInvalidResourceHandle);
    memset(attr, 0, sizeof(*attr));
    if (remote_function_attributes(kernel->kernel_id, attr) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    return cudaSuccess;
}

static cudaError_t cudaFuncSetAttribute_locked(const void *func, cudaFuncAttribute attr, int value)
{
    if (!func || ((int)attr != cudaFuncAttributeMaxDynamicSharedMemorySize &&
                  (int)attr != cudaFuncAttributePreferredSharedMemoryCarveout))
        G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    corexRemoteKernelHandle *kernel = resolve_kernel_reference(func);
    if (!kernel) G6E_RETURN(cudaErrorInvalidResourceHandle);
    if (remote_function_set_attribute(kernel->kernel_id, (int)attr, value) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorInvalidValue));
    return cudaSuccess;
}

static cudaError_t cudaFuncSetCacheConfig_locked(const void *func, cudaFuncCache config)
{
    if (!func || (int)config < 0 || (int)config > 3) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    corexRemoteKernelHandle *kernel = resolve_kernel_reference(func);
    if (!kernel) G6E_RETURN(cudaErrorInvalidResourceHandle);
    if (remote_function_set_cache_config(kernel->kernel_id, (int)config) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorInvalidValue));
    return cudaSuccess;
}

static cudaError_t cudaOccupancy_locked(int *blocks, const void *func, int block_size, size_t dynamic_shared)
{
    if (!blocks || !func || block_size <= 0) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    corexRemoteKernelHandle *kernel = resolve_kernel_reference(func);
    if (!kernel) G6E_RETURN(cudaErrorInvalidResourceHandle);
    if (remote_occupancy(kernel->kernel_id, block_size, dynamic_shared, blocks) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    return cudaSuccess;
}

static cudaError_t cudaSetDevice_locked(int device)
{
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    if (device != 0)
        G6E_RETURN(cudaErrorInvalidDevice);

    g_current_device = 0;
    return cudaSuccess;
}

static cudaError_t prepare_linear_identity(size_t size,VirtualAllocation **out,size_t *span_out)
{
    VirtualAllocation *slot = find_free_slot();
    if (!slot)
        G6E_RETURN(cudaErrorMemoryAllocation);

    size_t aligned_size = 0;
    if (align_up_size(size, (size_t)G6A_VA_ALIGNMENT, &aligned_size) != 0)
        G6E_RETURN(cudaErrorMemoryAllocation);

    if (aligned_size > SIZE_MAX - (size_t)G6A_VA_GUARD_BYTES)
        G6E_RETURN(cudaErrorMemoryAllocation);

    size_t span = aligned_size + (size_t)G6A_VA_GUARD_BYTES;
    if (g_va_next > (size_t)G6A_VA_ARENA_BYTES ||
        span > (size_t)G6A_VA_ARENA_BYTES - g_va_next)
        G6E_RETURN(cudaErrorMemoryAllocation);

    *out=slot;*span_out=span;return cudaSuccess;
}

static cudaError_t commit_linear_identity(VirtualAllocation *slot,size_t size,uint64_t allocation_id,
    size_t span,void **devPtr)
{
    uintptr_t base = (uintptr_t)(g_va_arena + g_va_next);

    /* Commit local identity only after the remote AllocationID exists. */
    memset(slot, 0, sizeof(*slot));
    slot->live = 1;
    slot->session_generation = g_active_session_generation;
    slot->virtual_base = base;
    slot->size = size;
    slot->allocation_id = allocation_id;
    slot->layout_kind = COREX_LAYOUT_LINEAR;
    slot->logical_width_bytes = size;
    slot->logical_height = 1;
    slot->logical_depth = 1;
    slot->pitch = size;
    slot->slice_pitch = size;

    g_va_next += span;
    *devPtr = (void *)base;

    printf("G6A_CUDA_MALLOC ptr=%p allocation_id=%llu bytes=%zu span=%zu result=PASS\n",
           *devPtr,
           (unsigned long long)allocation_id,
           size,
           span);

    return cudaSuccess;
}

static cudaError_t allocate_linear_locked(void **devPtr, size_t size,
                                          const G6EStreamView *view, uint64_t pool_id)
{
    if (!devPtr || size == 0)
        G6E_RETURN(cudaErrorInvalidValue);

    *devPtr = NULL;
    if(corex_runtime_context_get()->graphs.capture.status==cudaStreamCaptureStatusInvalidated)
        G6E_RETURN(cudaErrorStreamCaptureInvalidated);

    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    VirtualAllocation *slot;size_t span;
    cudaError_t prepared=prepare_linear_identity(size,&slot,&span);
    if(prepared)return prepared;

    uint64_t allocation_id = 0;
    if (view) {
        if (pool_id) {
            CorexGeneratedcudaMallocFromPoolAsyncRequest request={.bytes=size,.pool=pool_id,.stream=view->stream_id};
            CorexGeneratedcudaMallocFromPoolAsyncResponse response;
            if (corex_generated_call_cudaMallocFromPoolAsync(generated_rpc_call,&request,&response))
                G6E_RETURN(map_last_rpc_error(cudaErrorMemoryAllocation));
            allocation_id=response.allocation;
        } else {
            CorexGeneratedcudaMallocAsyncRequest request={.bytes=size,.stream=view->stream_id};
            CorexGeneratedcudaMallocAsyncResponse response;
            if (corex_generated_call_cudaMallocAsync(generated_rpc_call,&request,&response))
                G6E_RETURN(map_last_rpc_error(cudaErrorMemoryAllocation));
            allocation_id=response.allocation;
        }
        uint64_t seq=++(*view->next_transfer_seq);view->frontier[view->slot_index]=seq;
    } else if (remote_alloc((uint64_t)size, &allocation_id) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorMemoryAllocation));

    cudaError_t committed=commit_linear_identity(slot,size,allocation_id,span,devPtr);
    if(committed==cudaSuccess)slot->pool_id=pool_id;
    return committed;
}

static cudaError_t cudaMalloc_locked(void **devPtr, size_t size)
{
    return allocate_linear_locked(devPtr,size,NULL,0);
}

static cudaError_t cudaFree_locked(void *devPtr)
{
    if (!devPtr)
        return cudaSuccess;

    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    VirtualAllocation *slot = find_exact_live_base(devPtr);
    if (!slot)
        G6E_RETURN(cudaErrorInvalidDevicePointer);

    if (slot->ipc_imported)
        G6E_RETURN(cudaErrorInvalidDevicePointer);
    if(slot->parent_module_id) G6E_RETURN(cudaErrorInvalidDevicePointer);
    if(slot->graph_id && !slot->graph_active) G6E_RETURN(cudaErrorNotSupported);

    uint64_t allocation_id = slot->allocation_id;

    /*
     * Gate 6C hidden transfers that reference this AllocationID must be
     * consumed before the AllocationID disappears. D2H consumption is also
     * the point where remote pinned staging becomes visible in the caller's
     * host buffer.
     */
    cudaError_t drain_err =
        drain_allocation_transfers_blocking(allocation_id);
    if (drain_err != cudaSuccess)
        G6E_RETURN(drain_err);

    /*
     * Important ordering invariant:
     * keep the local mapping live until the Gate 5E server confirms FREE.
     */
    if (remote_free(allocation_id) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));

    printf("G6A_CUDA_FREE ptr=%p allocation_id=%llu result=PASS tombstone=YES\n",
           devPtr,
           (unsigned long long)allocation_id);

    if(slot->graph_id) {slot->graph_active=0;retire_client_graph_allocations();}
    else {slot->live = 0;slot->allocation_id = 0;}
    /* virtual_base/size are intentionally not reused by g_va_next. */

    return cudaSuccess;
}

static cudaError_t map_resolve_error(ResolveResult result)
{
    if(result==RESOLVE_GRAPH_RESERVED) G6E_RETURN(cudaErrorNotSupported);
    if (result == RESOLVE_OOB)
        G6E_RETURN(cudaErrorInvalidValue);
    G6E_RETURN(cudaErrorInvalidDevicePointer);
}

static int checked_2d_extent(size_t offset, size_t pitch, size_t width, size_t height, size_t allocation_size)
{
    if (!height || !width || !pitch || width > pitch || offset > allocation_size) return -1;
    if (height - 1 > (allocation_size - offset) / pitch) return -1;
    size_t row = offset + (height - 1) * pitch;
    return width <= allocation_size - row ? 0 : -1;
}

static ResolveResult resolve_remote_2d_region(const void *ptr, size_t pitch, size_t width,
                                              size_t height, ResolvedRemotePtr *resolved)
{
    if (!ptr || !resolved || !width || !height || !pitch || width > pitch) return RESOLVE_INVALID;
    uintptr_t value=(uintptr_t)ptr;
    for(size_t i=0;i<G6A_MAX_ALLOCS;++i){ VirtualAllocation *a=&g_allocs[i]; if(!a->live||a->session_generation!=g_active_session_generation)continue; if(value<a->virtual_base||value-a->virtual_base>a->size)continue; if(a->graph_id && !a->graph_active)return RESOLVE_GRAPH_RESERVED; size_t off=(size_t)(value-a->virtual_base); if(checked_2d_extent(off,pitch,width,height,a->size)!=0)return RESOLVE_OOB; resolved->allocation_id=a->allocation_id; resolved->byte_offset=off; return RESOLVE_OK; }
    return RESOLVE_INVALID;
}

static int checked_3d_region(size_t base_offset, cudaPos position, size_t pitch,
                             size_t slice_pitch, cudaExtent extent, size_t limit,
                             size_t *byte_offset)
{
    if(!extent.width||!extent.height||!extent.depth||!pitch||!slice_pitch||slice_pitch%pitch) return -1;
    size_t rows=slice_pitch/pitch;
    if(position.x>pitch||extent.width>pitch-position.x||position.y>rows||extent.height>rows-position.y||base_offset>limit) return -1;
    if(position.z>(limit-base_offset)/slice_pitch) return -1;
    size_t offset=base_offset+position.z*slice_pitch;
    if(position.y>(limit-offset)/pitch) return -1;
    offset+=position.y*pitch;
    if(position.x>limit-offset) return -1;
    offset+=position.x;
    if(extent.depth-1>(limit-offset)/slice_pitch) return -1;
    size_t last_slice=offset+(extent.depth-1)*slice_pitch;
    if(checked_2d_extent(last_slice,pitch,extent.width,extent.height,limit)!=0) return -1;
    *byte_offset=offset;
    return 0;
}

static ResolveResult resolve_remote_3d_region_mode(const void *ptr, cudaPos position,
                                              size_t pitch, size_t slice_pitch,
                                              cudaExtent extent, ResolvedRemotePtr *resolved,int graph_resources)
{
    if(!ptr||!resolved) return RESOLVE_INVALID;
    uintptr_t value=(uintptr_t)ptr;
    for(size_t i=0;i<G6A_MAX_ALLOCS;++i) {
        VirtualAllocation *a=&g_allocs[i];
        if(!a->live||a->session_generation!=g_active_session_generation)continue;
        if(value<a->virtual_base||value-a->virtual_base>a->size)continue;
        if(!graph_resources && a->graph_id && !a->graph_active) return RESOLVE_GRAPH_RESERVED;
        size_t offset=0;
        if(checked_3d_region((size_t)(value-a->virtual_base),position,pitch,slice_pitch,extent,a->size,&offset)!=0) return RESOLVE_OOB;
        resolved->allocation_id=a->allocation_id; resolved->byte_offset=offset;
        return RESOLVE_OK;
    }
    return RESOLVE_INVALID;
}

static ResolveResult resolve_remote_3d_region(const void *ptr,cudaPos pos,size_t pitch,size_t slice,
    cudaExtent extent,ResolvedRemotePtr *out)
{ return resolve_remote_3d_region_mode(ptr,pos,pitch,slice,extent,out,0); }

static cudaError_t cudaMemset3D_locked(cudaPitchedPtr pointer, int value,
                                      cudaExtent extent, cudaStream_t stream, int async)
{
    if (!extent.width || !extent.height || !extent.depth) return cudaSuccess;
    if (!pointer.ptr) G6E_RETURN(cudaErrorInvalidValue);
    size_t pitch=pointer.pitch, slice=0;
    /* CUDA ignores pitch for a single row. Other extents use ysize as slice stride. */
    if (extent.height==1 && extent.depth==1) pitch=slice=extent.width;
    else {
        if (!pitch || pointer.ysize>SIZE_MAX/pitch) G6E_RETURN(cudaErrorInvalidValue);
        slice=pitch*pointer.ysize;
    }
    cudaError_t init=ensure_runtime();
    if (init!=cudaSuccess) G6E_RETURN(init);
    ResolvedRemotePtr remote;
    ResolveResult rr=resolve_remote_3d_region(pointer.ptr,(cudaPos){0,0,0},pitch,slice,extent,&remote);
    if (rr!=RESOLVE_OK) G6E_RETURN(map_resolve_error(rr));
    G6EStreamView view={0};
    int rc;
    if (async) {
        if (get_stream_view(stream,&view)!=0) G6E_RETURN(cudaErrorInvalidResourceHandle);
        apply_legacy_default_ordering(&view);
        CorexGeneratedcudaMemset3DAsyncRequest request={
            .allocation=remote.allocation_id,.offset=remote.byte_offset,.pitch=pitch,.slice=slice,
            .width=extent.width,.height=extent.height,.depth=extent.depth,
            .value=(unsigned char)value,.stream=view.stream_id};
        CorexGeneratedcudaMemset3DAsyncResponse response={0};
        rc=corex_generated_call_cudaMemset3DAsync(generated_rpc_call,&request,&response);
    } else {
        CorexGeneratedcudaMemset3DRequest request={
            .allocation=remote.allocation_id,.offset=remote.byte_offset,.pitch=pitch,.slice=slice,
            .width=extent.width,.height=extent.height,.depth=extent.depth,.value=(unsigned char)value};
        CorexGeneratedcudaMemset3DResponse response={0};
        rc=corex_generated_call_cudaMemset3D(generated_rpc_call,&request,&response);
    }
    if (rc!=0) G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    if (async) view.frontier[view.slot_index]=++(*view.next_transfer_seq);
    return cudaSuccess;
}

static cudaError_t cudaFuncSetSharedMemConfig_locked(const void *func, cudaSharedMemConfig config)
{
    if (!func || (int)config<0 || (int)config>2) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init=ensure_runtime();if(init!=cudaSuccess)G6E_RETURN(init);
    corexRemoteKernelHandle *kernel=resolve_kernel_reference(func);
    if (!kernel) G6E_RETURN(cudaErrorInvalidResourceHandle);
    CorexGeneratedcudaFuncSetSharedMemConfigRequest request={.kernel=kernel->kernel_id,.config=config};
    CorexGeneratedcudaFuncSetSharedMemConfigResponse response={0};
    if (corex_generated_call_cudaFuncSetSharedMemConfig(generated_rpc_call,&request,&response)!=0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    return cudaSuccess;
}

static cudaError_t cudaOccupancyFlags_locked(int *blocks, const void *func, int block_size,
                                            size_t dynamic_shared, unsigned int flags)
{
    if (!blocks || !func || block_size<=0 || flags>1) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init=ensure_runtime();if(init!=cudaSuccess)G6E_RETURN(init);
    corexRemoteKernelHandle *kernel=resolve_kernel_reference(func);
    if (!kernel) G6E_RETURN(cudaErrorInvalidResourceHandle);
    CorexGeneratedcudaOccupancyMaxActiveBlocksPerMultiprocessorWithFlagsRequest request={
        .kernel=kernel->kernel_id,.block_size=block_size,.dynamic_shared=dynamic_shared,.flags=flags};
    CorexGeneratedcudaOccupancyMaxActiveBlocksPerMultiprocessorWithFlagsResponse response;
    if(corex_generated_call_cudaOccupancyMaxActiveBlocksPerMultiprocessorWithFlags(generated_rpc_call,&request,&response)!=0)
        G6E_RETURN(map_last_rpc_error(flags ? cudaErrorNotSupported : cudaErrorUnknown));
    *blocks=response.blocks;
    return cudaSuccess;
}

static cudaError_t cudaOccupancyPotential_locked(int *grid, int *block, const void *func,
                                                size_t dynamic_shared, int block_limit)
{
    if (!grid || !block || !func || block_limit<0) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init=ensure_runtime();if(init!=cudaSuccess)G6E_RETURN(init);
    corexRemoteKernelHandle *kernel=resolve_kernel_reference(func);
    if (!kernel) G6E_RETURN(cudaErrorInvalidResourceHandle);
    CorexGeneratedcudaOccupancyMaxPotentialBlockSizeRequest request={
        .kernel=kernel->kernel_id,.dynamic_shared=dynamic_shared,.block_limit=block_limit};
    CorexGeneratedcudaOccupancyMaxPotentialBlockSizeResponse response;
    if(corex_generated_call_cudaOccupancyMaxPotentialBlockSize(generated_rpc_call,&request,&response)!=0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    *grid=response.grid;*block=response.block;
    return cudaSuccess;
}

static cudaError_t cudaMallocPitch_locked(void **devPtr, size_t *pitch, size_t width, size_t height)
{
    if(!devPtr||!pitch||!width||!height) G6E_RETURN(cudaErrorInvalidValue);
    *devPtr=NULL; *pitch=0;
    cudaError_t init=ensure_runtime(); if(init!=cudaSuccess)G6E_RETURN(init); VirtualAllocation *slot=find_free_slot(); if(!slot)G6E_RETURN(cudaErrorMemoryAllocation);
    uint64_t id=0,p=0,bytes=0; if(remote_alloc_pitched(width,height,&id,&p,&bytes)!=0)G6E_RETURN(map_last_rpc_error(cudaErrorMemoryAllocation));
    size_t aligned=0; if(align_up_size((size_t)bytes,(size_t)G6A_VA_ALIGNMENT,&aligned)!=0||aligned>SIZE_MAX-G6A_VA_GUARD_BYTES)G6E_RETURN(cudaErrorMemoryAllocation); size_t span=aligned+G6A_VA_GUARD_BYTES; if(g_va_next>G6A_VA_ARENA_BYTES||span>G6A_VA_ARENA_BYTES-g_va_next)G6E_RETURN(cudaErrorMemoryAllocation);
    memset(slot,0,sizeof(*slot)); slot->live=1; slot->session_generation=g_active_session_generation; slot->virtual_base=(uintptr_t)(g_va_arena+g_va_next); slot->size=(size_t)bytes; slot->allocation_id=id; slot->layout_kind=COREX_LAYOUT_PITCHED_2D; slot->logical_width_bytes=width; slot->logical_height=height; slot->logical_depth=1; slot->pitch=(size_t)p; slot->slice_pitch=(size_t)bytes; g_va_next+=span; *devPtr=(void*)slot->virtual_base; *pitch=(size_t)p; return cudaSuccess;
}

static cudaError_t cudaMalloc3D_locked(cudaPitchedPtr *pitchedDevPtr, cudaExtent extent)
{
    if(!pitchedDevPtr) G6E_RETURN(cudaErrorInvalidValue);
    memset(pitchedDevPtr,0,sizeof(*pitchedDevPtr));
    if(!extent.width||!extent.height||!extent.depth||extent.height>SIZE_MAX/extent.depth) G6E_RETURN(cudaErrorInvalidValue);
    size_t rows=extent.height*extent.depth;
    if(extent.width>SIZE_MAX/rows) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t result=cudaMallocPitch_locked(&pitchedDevPtr->ptr,&pitchedDevPtr->pitch,extent.width,rows);
    if(result!=cudaSuccess) return result;
    VirtualAllocation *a=find_exact_live_base(pitchedDevPtr->ptr);
    a->layout_kind=COREX_LAYOUT_PITCHED_3D;
    a->logical_height=extent.height; a->logical_depth=extent.depth;
    a->slice_pitch=a->pitch*extent.height;
    pitchedDevPtr->xsize=extent.width; pitchedDevPtr->ysize=extent.height;
    printf("CUDA_MALLOC3D allocation_id=%llu pitch=%zu slice_pitch=%zu physical_bytes=%zu result=PASS\n",
           (unsigned long long)a->allocation_id,a->pitch,a->slice_pitch,a->size);
    return cudaSuccess;
}

static cudaError_t cudaMemcpy2D_locked(void *dst, size_t dpitch, const void *src, size_t spitch,
                                       size_t width, size_t height, cudaMemcpyKind kind) {
    if (capture_active_locked())
        return capture_reject_locked();

    if (!width || !height)
        return cudaSuccess;
    if (!dst || !src || !dpitch || !spitch || width > dpitch || width > spitch)
        G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);
    int dr = pointer_in_remote_arena(dst), sr = pointer_in_remote_arena(src);
    if (kind == cudaMemcpyDefault) {
        if (dr && sr)
            kind = cudaMemcpyDeviceToDevice;
        else if (dr)
            kind = cudaMemcpyHostToDevice;
        else if (sr)
            kind = cudaMemcpyDeviceToHost;
        else
            kind = cudaMemcpyHostToHost;
    }
    ResolvedRemotePtr d = {0}, s = {0};
    if (kind == cudaMemcpyHostToHost) {
        if (dr || sr)
            G6E_RETURN(cudaErrorInvalidValue);
        for (size_t y = 0; y < height; ++y)
            memmove((unsigned char *)dst + y * dpitch, (const unsigned char *)src + y * spitch,
                    width);
        return cudaSuccess;
    }
    if (kind == cudaMemcpyHostToDevice) {
        if (sr || resolve_remote_2d_region(dst, dpitch, width, height, &d) != RESOLVE_OK)
            G6E_RETURN(cudaErrorInvalidValue);
        unsigned char *tmp = (unsigned char *)malloc(width * height);
        if (!tmp)
            G6E_RETURN(cudaErrorMemoryAllocation);
        for (size_t y = 0; y < height; ++y)
            memcpy(tmp + y * width, (const unsigned char *)src + y * spitch, width);
        int rc = remote_memcpy2d(1, d.allocation_id, d.byte_offset, dpitch, 0, 0, spitch, width,
                                 height, tmp, NULL);
        free(tmp);
        if (rc)
            G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
        return cudaSuccess;
    }
    if (kind == cudaMemcpyDeviceToHost) {
        if (dr || resolve_remote_2d_region(src, spitch, width, height, &s) != RESOLVE_OK)
            G6E_RETURN(cudaErrorInvalidValue);
        unsigned char *tmp = (unsigned char *)malloc(width * height);
        if (!tmp)
            G6E_RETURN(cudaErrorMemoryAllocation);
        int rc = remote_memcpy2d(2, 0, 0, dpitch, s.allocation_id, s.byte_offset, spitch, width,
                                 height, NULL, tmp);
        if (!rc)
            for (size_t y = 0; y < height; ++y)
                memcpy((unsigned char *)dst + y * dpitch, tmp + y * width, width);
        free(tmp);
        if (rc)
            G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
        return cudaSuccess;
    }
    if (kind == cudaMemcpyDeviceToDevice) {
        if (!dr || !sr || resolve_remote_2d_region(dst, dpitch, width, height, &d) != RESOLVE_OK ||
            resolve_remote_2d_region(src, spitch, width, height, &s) != RESOLVE_OK)
            G6E_RETURN(cudaErrorInvalidValue);
        if (remote_memcpy2d(3, d.allocation_id, d.byte_offset, dpitch, s.allocation_id,
                            s.byte_offset, spitch, width, height, NULL, NULL) != 0)
            G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
        return cudaSuccess;
    }
    G6E_RETURN(cudaErrorInvalidMemcpyDirection);
}

static cudaError_t cudaMemset2D_locked(void *devPtr, size_t pitch, int value, size_t width,
                                       size_t height) {
    if (capture_active_locked())
        return capture_reject_locked();
    if (!width || !height)
        return cudaSuccess;
    if (!devPtr || value < 0 || value > 255)
        G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);
    ResolvedRemotePtr r;
    if (resolve_remote_2d_region(devPtr, pitch, width, height, &r) != RESOLVE_OK)
        G6E_RETURN(cudaErrorInvalidValue);
    if (remote_memset2d(r.allocation_id, r.byte_offset, pitch, (unsigned char)value, width,
                        height) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    return cudaSuccess;
}

static cudaError_t cudaMemcpy2DAsync_locked(void *dst, size_t dpitch, const void *src,
                                            size_t spitch, size_t width, size_t height,
                                            cudaMemcpyKind kind, cudaStream_t stream) {
    if (capture_active_locked())
        return capture_reject_locked();

    if (!width || !height)
        return cudaSuccess;
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);
    G6EStreamView sv;
    if (get_stream_view(stream, &sv) != 0)
        G6E_RETURN(cudaErrorInvalidResourceHandle);
    apply_legacy_default_ordering(&sv);
    int dr = pointer_in_remote_arena(dst), sr = pointer_in_remote_arena(src);
    if (kind == cudaMemcpyDefault) {
        if (dr && sr)
            kind = cudaMemcpyDeviceToDevice;
        else if (dr)
            kind = cudaMemcpyHostToDevice;
        else if (sr)
            kind = cudaMemcpyDeviceToHost;
        else
            kind = cudaMemcpyHostToHost;
    }
    if (kind == cudaMemcpyDeviceToDevice) {
        ResolvedRemotePtr d, s;
        if (!dr || !sr || resolve_remote_2d_region(dst, dpitch, width, height, &d) != RESOLVE_OK ||
            resolve_remote_2d_region(src, spitch, width, height, &s) != RESOLVE_OK)
            G6E_RETURN(cudaErrorInvalidValue);
        if (remote_memcpy2d_async_d2d(d.allocation_id, d.byte_offset, dpitch, s.allocation_id,
                                      s.byte_offset, spitch, width, height, sv.stream_id) != 0)
            G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    } else if (kind == cudaMemcpyHostToDevice) {
        ResolvedRemotePtr d;
        if (sr || resolve_remote_2d_region(dst, dpitch, width, height, &d) != RESOLVE_OK)
            G6E_RETURN(cudaErrorInvalidValue);
        unsigned char *flat = (unsigned char *)malloc(width * height);
        if (!flat)
            G6E_RETURN(cudaErrorMemoryAllocation);
        for (size_t y = 0; y < height; ++y)
            memcpy(flat + y * width, (const unsigned char *)src + y * spitch, width);
        uint64_t transfer = 0;
        if (remote_memcpy2d_h2d_async(d.allocation_id, d.byte_offset, dpitch, width, height,
                                      sv.stream_id, flat, &transfer) != 0) {
            free(flat);
            G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
        }
        free(flat);
        HiddenTransfer *t = find_free_hidden_transfer();
        if (!t)
            G6E_RETURN(cudaErrorMemoryAllocation);
        memset(t, 0, sizeof(*t));
        t->live = 1;
        t->session_generation = g_active_session_generation;
        t->transfer_id = transfer;
        t->kind = HIDDEN_TRANSFER_H2D_2D;
        t->allocation_id = d.allocation_id;
        t->origin_stream_slot = sv.slot_index;
        t->origin_stream_seq = *sv.next_transfer_seq + 1;
        t->submit_order = ++g_transfer_submit_order;
        t->bytes = width * height;
        t->width = width;
        t->height = height;
        t->host_pitch = spitch;
    } else if (kind == cudaMemcpyDeviceToHost) {
        ResolvedRemotePtr s;
        if (dr || resolve_remote_2d_region(src, spitch, width, height, &s) != RESOLVE_OK)
            G6E_RETURN(cudaErrorInvalidValue);
        uint64_t transfer = 0;
        if (remote_memcpy2d_d2h_async(s.allocation_id, s.byte_offset, spitch, width, height,
                                      sv.stream_id, &transfer) != 0)
            G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
        HiddenTransfer *t = find_free_hidden_transfer();
        if (!t)
            G6E_RETURN(cudaErrorMemoryAllocation);
        memset(t, 0, sizeof(*t));
        t->live = 1;
        t->session_generation = g_active_session_generation;
        t->transfer_id = transfer;
        t->kind = HIDDEN_TRANSFER_D2H_2D;
        t->allocation_id = s.allocation_id;
        t->origin_stream_slot = sv.slot_index;
        t->origin_stream_seq = *sv.next_transfer_seq + 1;
        t->submit_order = ++g_transfer_submit_order;
        t->host_dst = dst;
        t->bytes = width * height;
        t->width = width;
        t->height = height;
        t->host_pitch = dpitch;
    } else if (kind == cudaMemcpyHostToHost) {
        if (dr || sr)
            G6E_RETURN(cudaErrorInvalidValue);
        for (size_t y = 0; y < height; ++y)
            memmove((unsigned char *)dst + y * dpitch, (const unsigned char *)src + y * spitch,
                    width);
        return cudaSuccess;
    } else
        G6E_RETURN(cudaErrorInvalidMemcpyDirection);
    uint64_t seq = ++(*sv.next_transfer_seq);
    sv.frontier[sv.slot_index] = seq;
    return cudaSuccess;
}
static cudaError_t cudaMemset2DAsync_locked(void *devPtr, size_t pitch, int value,
                                            size_t width, size_t height,
                                            cudaStream_t stream)
{
    if (!width || !height)
        return cudaSuccess;
    if (capture_active_locked()) {
        struct cudaMemsetParams params = {
            .dst = devPtr, .pitch = pitch, .value = (unsigned char)value,
            .elementSize = 1, .width = width, .height = height,
        };
        return capture_submit_locked(stream, cudaGraphNodeTypeMemset, &params);
    }
    if (!devPtr || value < 0 || value > 255)
        G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);
    G6EStreamView sv;
    if (get_stream_view(stream, &sv) != 0)
        G6E_RETURN(cudaErrorInvalidResourceHandle);
    apply_legacy_default_ordering(&sv);
    ResolvedRemotePtr remote;
    if (resolve_remote_2d_region(devPtr, pitch, width, height, &remote) != RESOLVE_OK)
        G6E_RETURN(cudaErrorInvalidValue);
    if (remote_memset2d_async(remote.allocation_id, remote.byte_offset, pitch,
                              (unsigned char)value, width, height, sv.stream_id) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    uint64_t sequence = ++(*sv.next_transfer_seq);
    sv.frontier[sv.slot_index] = sequence;
    return cudaSuccess;
}

static cudaError_t cudaMemsetElements_locked(void *devPtr, unsigned int element_size,
                                             unsigned int value, size_t count,
                                             cudaStream_t stream, int async)
{
    if (element_size != 2 && element_size != 4)
        G6E_RETURN(cudaErrorInvalidValue);
    if (!count)
        return cudaSuccess;
    if (capture_active_locked()) {
        if (!async)
            return capture_reject_locked();
        struct cudaMemsetParams params = {
            .dst = devPtr, .value = value, .elementSize = element_size,
            .width = count, .height = 1,
        };
        return capture_submit_locked(stream, cudaGraphNodeTypeMemset, &params);
    }
    if (!devPtr || count > SIZE_MAX / element_size)
        G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);
    G6EStreamView sv;
    memset(&sv, 0, sizeof(sv));
    if (async) {
        if (get_stream_view(stream, &sv) != 0)
            G6E_RETURN(cudaErrorInvalidResourceHandle);
        apply_legacy_default_ordering(&sv);
    }
    ResolvedRemotePtr remote;
    ResolveResult resolved = resolve_remote_ptr(devPtr, count * element_size, &remote);
    if (resolved != RESOLVE_OK)
        G6E_RETURN(map_resolve_error(resolved));
    if (remote_memset_elements(remote.allocation_id, remote.byte_offset,
                               element_size, value, count,
                               async ? sv.stream_id : 0, async) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    if (async) {
        uint64_t sequence = ++(*sv.next_transfer_seq);
        sv.frontier[sv.slot_index] = sequence;
    }
    return cudaSuccess;
}

static cudaError_t cudaMemset2DElements_locked(void *devPtr, size_t pitch,
                                               unsigned int element_size,
                                               unsigned int value, size_t width,
                                               size_t height, cudaStream_t stream,
                                               int async)
{
    if (element_size != 2 && element_size != 4)
        G6E_RETURN(cudaErrorInvalidValue);
    if (!width || !height)
        return cudaSuccess;
    if (width > SIZE_MAX / element_size)
        G6E_RETURN(cudaErrorInvalidValue);
    if (capture_active_locked()) {
        if (!async)
            return capture_reject_locked();
        struct cudaMemsetParams params = {
            .dst = devPtr, .pitch = pitch, .value = value,
            .elementSize = element_size, .width = width, .height = height,
        };
        return capture_submit_locked(stream, cudaGraphNodeTypeMemset, &params);
    }
    if (!devPtr)
        G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);
    G6EStreamView sv;
    memset(&sv, 0, sizeof(sv));
    if (async) {
        if (get_stream_view(stream, &sv) != 0)
            G6E_RETURN(cudaErrorInvalidResourceHandle);
        apply_legacy_default_ordering(&sv);
    }
    size_t width_bytes = width * element_size;
    ResolvedRemotePtr remote;
    if (resolve_remote_2d_region(devPtr, pitch, width_bytes, height, &remote) != RESOLVE_OK)
        G6E_RETURN(cudaErrorInvalidValue);
    if (remote_memset2d_elements(remote.allocation_id, remote.byte_offset, pitch,
                                 element_size, value, width, height,
                                 async ? sv.stream_id : 0, async) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    if (async) {
        uint64_t sequence = ++(*sv.next_transfer_seq);
        sv.frontier[sv.slot_index] = sequence;
    }
    return cudaSuccess;
}

static cudaError_t cudaMemcpy_locked(
    void *dst,
    const void *src,
    size_t count,
    cudaMemcpyKind kind)
{
    if(capture_active_locked())return capture_reject_locked();

    if (count == 0)
        return cudaSuccess;
    if (!dst || !src)
        G6E_RETURN(cudaErrorInvalidValue);

    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    int dst_remote = pointer_in_remote_arena(dst);
    int src_remote = pointer_in_remote_arena(src);
    if (kind == cudaMemcpyDefault) {
        if (dst_remote && src_remote)
            kind = cudaMemcpyDeviceToDevice;
        else if (dst_remote)
            kind = cudaMemcpyHostToDevice;
        else if (src_remote)
            kind = cudaMemcpyDeviceToHost;
        else
            kind = cudaMemcpyHostToHost;
    }

    ResolvedRemotePtr remote;
    ResolveResult rr;

    if (kind == cudaMemcpyHostToDevice) {
        if (src_remote)
            G6E_RETURN(cudaErrorInvalidValue);
        rr = resolve_remote_ptr(dst, count, &remote);
        if (rr != RESOLVE_OK)
            G6E_RETURN(map_resolve_error(rr));

        const unsigned char *host = (const unsigned char *)src;
        size_t done = 0;
        while (done < count) {
            size_t chunk = count - done;
            if (chunk > (size_t)G6A_COPY_CHUNK)
                chunk = (size_t)G6A_COPY_CHUNK;

            if (remote_h2d(remote.allocation_id,
                           remote.byte_offset + done,
                           host + done,
                           chunk) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
            done += chunk;
        }

        printf("G6A_CUDA_MEMCPY kind=H2D allocation_id=%llu offset=%llu bytes=%zu result=PASS\n",
               (unsigned long long)remote.allocation_id,
               (unsigned long long)remote.byte_offset,
               count);
        return cudaSuccess;
    }

    if (kind == cudaMemcpyDeviceToHost) {
        if (dst_remote)
            G6E_RETURN(cudaErrorInvalidValue);
        rr = resolve_remote_ptr(src, count, &remote);
        if (rr != RESOLVE_OK)
            G6E_RETURN(map_resolve_error(rr));

        unsigned char *host = (unsigned char *)dst;
        size_t done = 0;
        while (done < count) {
            size_t chunk = count - done;
            if (chunk > (size_t)G6A_COPY_CHUNK)
                chunk = (size_t)G6A_COPY_CHUNK;

            if (remote_d2h(remote.allocation_id,
                           remote.byte_offset + done,
                           host + done,
                           chunk) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
            done += chunk;
        }

        printf("G6A_CUDA_MEMCPY kind=D2H allocation_id=%llu offset=%llu bytes=%zu result=PASS\n",
               (unsigned long long)remote.allocation_id,
               (unsigned long long)remote.byte_offset,
               count);
        return cudaSuccess;
    }

    if (kind == cudaMemcpyHostToHost) {
        if (dst_remote || src_remote)
            G6E_RETURN(cudaErrorInvalidValue);
        memmove(dst, src, count);
        return cudaSuccess;
    }

    if (kind == cudaMemcpyDeviceToDevice) {
        if (!dst_remote || !src_remote)
            G6E_RETURN(cudaErrorInvalidValue);
        ResolvedRemotePtr dst_remote_ptr;
        ResolvedRemotePtr src_remote_ptr;
        ResolveResult dst_result = resolve_remote_ptr(dst, count, &dst_remote_ptr);
        if (dst_result != RESOLVE_OK)
            G6E_RETURN(map_resolve_error(dst_result));
        ResolveResult src_result = resolve_remote_ptr(src, count, &src_remote_ptr);
        if (src_result != RESOLVE_OK)
            G6E_RETURN(map_resolve_error(src_result));
        if (dst_remote_ptr.allocation_id == src_remote_ptr.allocation_id &&
            dst_remote_ptr.byte_offset < src_remote_ptr.byte_offset + count &&
            src_remote_ptr.byte_offset < dst_remote_ptr.byte_offset + count)
            G6E_RETURN(cudaErrorInvalidValue);
        size_t done = 0;
        while (done < count) {
            size_t chunk = count - done;
            if (chunk > (size_t)G6A_COPY_CHUNK)
                chunk = (size_t)G6A_COPY_CHUNK;
            if (remote_d2d(dst_remote_ptr.allocation_id,
                           dst_remote_ptr.byte_offset + done,
                           src_remote_ptr.allocation_id,
                           src_remote_ptr.byte_offset + done,
                           chunk) != 0)
                G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
            done += chunk;
        }
        printf("G6A_CUDA_MEMCPY kind=D2D bytes=%zu result=PASS\n", count);
        return cudaSuccess;
    }

    G6E_RETURN(cudaErrorInvalidMemcpyDirection);
}

static cudaError_t cudaMemcpy3D_locked(const cudaMemcpy3DParms *p, cudaStream_t stream, int async)
{
    if(capture_active_locked())return async ? capture_submit_locked(stream,cudaGraphNodeTypeMemcpy,p) : capture_reject_locked();

    if(!p||p->srcArray||p->dstArray||!p->srcPtr.ptr||!p->dstPtr.ptr||
       !p->extent.width||!p->extent.height||!p->extent.depth) G6E_RETURN(cudaErrorInvalidValue);
    cudaExtent extent=p->extent;
    if(extent.width>SIZE_MAX/extent.height||extent.width*extent.height>SIZE_MAX/extent.depth||
       !p->srcPtr.pitch||!p->dstPtr.pitch||p->srcPtr.ysize>SIZE_MAX/p->srcPtr.pitch||
       p->dstPtr.ysize>SIZE_MAX/p->dstPtr.pitch) G6E_RETURN(cudaErrorInvalidValue);
    size_t volume=extent.width*extent.height*extent.depth;
    size_t ss=p->srcPtr.pitch*p->srcPtr.ysize, ds=p->dstPtr.pitch*p->dstPtr.ysize;
    cudaError_t init=ensure_runtime();if(init!=cudaSuccess)G6E_RETURN(init);
    G6EStreamView sv={0};
    if(async) {
        if(get_stream_view(stream,&sv)!=0) G6E_RETURN(cudaErrorInvalidResourceHandle);
        apply_legacy_default_ordering(&sv);
    }
    int dr=pointer_in_remote_arena(p->dstPtr.ptr), sr=pointer_in_remote_arena(p->srcPtr.ptr);
    cudaMemcpyKind kind=p->kind;
    if(kind==cudaMemcpyDefault) kind=dr?(sr?cudaMemcpyDeviceToDevice:cudaMemcpyHostToDevice):
                                      (sr?cudaMemcpyDeviceToHost:cudaMemcpyHostToHost);
    int mode=kind==cudaMemcpyHostToDevice?1:kind==cudaMemcpyDeviceToHost?2:
             kind==cudaMemcpyDeviceToDevice?3:kind==cudaMemcpyHostToHost?0:-1;
    if(mode<0) G6E_RETURN(cudaErrorInvalidMemcpyDirection);
    if(dr!=(mode==1||mode==3)||sr!=(mode==2||mode==3)) G6E_RETURN(cudaErrorInvalidValue);

    ResolvedRemotePtr dst={0},src={0};
    unsigned char *host_dst=NULL; const unsigned char *host_src=NULL;
    size_t offset=0;
    if(sr) {
        ResolveResult rr=resolve_remote_3d_region(p->srcPtr.ptr,p->srcPos,p->srcPtr.pitch,ss,extent,&src);
        if(rr!=RESOLVE_OK) G6E_RETURN(map_resolve_error(rr));
    } else {
        if(checked_3d_region(0,p->srcPos,p->srcPtr.pitch,ss,extent,SIZE_MAX-(uintptr_t)p->srcPtr.ptr,&offset)!=0) G6E_RETURN(cudaErrorInvalidValue);
        host_src=(const unsigned char *)p->srcPtr.ptr+offset;
    }
    if(dr) {
        ResolveResult rr=resolve_remote_3d_region(p->dstPtr.ptr,p->dstPos,p->dstPtr.pitch,ds,extent,&dst);
        if(rr!=RESOLVE_OK) G6E_RETURN(map_resolve_error(rr));
    } else {
        if(checked_3d_region(0,p->dstPos,p->dstPtr.pitch,ds,extent,SIZE_MAX-(uintptr_t)p->dstPtr.ptr,&offset)!=0) G6E_RETURN(cudaErrorInvalidValue);
        host_dst=(unsigned char *)p->dstPtr.ptr+offset;
    }
    if(mode==0) {
        for(size_t z=0;z<extent.depth;++z)
            for(size_t y=0;y<extent.height;++y)
                memmove(host_dst+z*ds+y*p->dstPtr.pitch,host_src+z*ss+y*p->srcPtr.pitch,extent.width);
        return cudaSuccess;
    }

    HiddenTransfer *hidden=async&&mode!=3?find_free_hidden_transfer():NULL;
    if(async&&mode!=3&&!hidden) G6E_RETURN(cudaErrorMemoryAllocation);
    unsigned char *flat=NULL;
    if(mode==1||(!async&&mode==2)) {
        flat=malloc(volume);if(!flat) G6E_RETURN(cudaErrorMemoryAllocation);
    }
    if(mode==1)
        for(size_t z=0;z<extent.depth;++z)
            for(size_t y=0;y<extent.height;++y)
                memcpy(flat+(z*extent.height+y)*extent.width,host_src+z*ss+y*p->srcPtr.pitch,extent.width);
    uint64_t transfer=0;
    int rc=remote_memcpy3d((uint32_t)mode,dst.allocation_id,dst.byte_offset,p->dstPtr.pitch,ds,
                          src.allocation_id,src.byte_offset,p->srcPtr.pitch,ss,
                          extent.width,extent.height,extent.depth,mode==1?flat:NULL,
                          mode==2?flat:NULL,async,sv.stream_id,&transfer);
    if(rc==0&&!async&&mode==2)
        for(size_t z=0;z<extent.depth;++z)
            for(size_t y=0;y<extent.height;++y)
                memcpy(host_dst+z*ds+y*p->dstPtr.pitch,flat+(z*extent.height+y)*extent.width,extent.width);
    free(flat);
    if(rc) G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    if(async) {
        uint64_t seq=++(*sv.next_transfer_seq);
        if(hidden) {
            memset(hidden,0,sizeof(*hidden));hidden->live=1;
            hidden->session_generation=g_active_session_generation;hidden->transfer_id=transfer;
            hidden->kind=mode==1?HIDDEN_TRANSFER_H2D_3D:HIDDEN_TRANSFER_D2H_3D;
            hidden->allocation_id=mode==1?dst.allocation_id:src.allocation_id;
            hidden->origin_stream_slot=sv.slot_index;hidden->origin_stream_seq=seq;
            hidden->submit_order=++g_transfer_submit_order;hidden->bytes=volume;
            hidden->host_dst=host_dst;hidden->host_pitch=p->dstPtr.pitch;hidden->host_slice_pitch=ds;
            hidden->width=extent.width;hidden->height=extent.height;hidden->depth=extent.depth;
        }
        sv.frontier[sv.slot_index]=seq;
    }
    return cudaSuccess;
}

static cudaError_t cudaMemcpyAsync_locked(
    void *dst,
    const void *src,
    size_t count,
    cudaMemcpyKind kind,
    cudaStream_t stream)
{
    if (capture_active_locked()) {
        if (!count) return cudaSuccess;
        if (kind != cudaMemcpyDeviceToDevice && kind != cudaMemcpyDefault) return capture_reject_locked();
        cudaMemcpy3DParms p={0};p.srcPtr=(cudaPitchedPtr){(void *)src,count,count,1};
        p.dstPtr=(cudaPitchedPtr){dst,count,count,1};p.extent=(cudaExtent){count,1,1};p.kind=kind;
        return capture_submit_locked(stream,cudaGraphNodeTypeMemcpy,&p);
    }

    if (count == 0)
        return cudaSuccess;
    if (!dst || !src)
        G6E_RETURN(cudaErrorInvalidValue);

    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    G6EStreamView sv;
    if (get_stream_view(stream, &sv) != 0)
        G6E_RETURN(cudaErrorInvalidResourceHandle);
    apply_legacy_default_ordering(&sv);

    int dst_remote = pointer_in_remote_arena(dst);
    int src_remote = pointer_in_remote_arena(src);
    if (kind == cudaMemcpyDefault) {
        if (dst_remote && src_remote)
            kind = cudaMemcpyDeviceToDevice;
        else if (dst_remote)
            kind = cudaMemcpyHostToDevice;
        else if (src_remote)
            kind = cudaMemcpyDeviceToHost;
        else
            kind = cudaMemcpyHostToHost;
    }

    ResolvedRemotePtr remote;
    ResolveResult rr;

    if (kind == cudaMemcpyHostToDevice) {
        if (src_remote)
            G6E_RETURN(cudaErrorInvalidValue);
        rr = resolve_remote_ptr(dst, count, &remote);
        if (rr != RESOLVE_OK)
            G6E_RETURN(map_resolve_error(rr));

        const unsigned char *host = (const unsigned char *)src;
        size_t done = 0;

        while (done < count) {
            size_t chunk = count - done;
            if (chunk > (size_t)G6A_COPY_CHUNK)
                chunk = (size_t)G6A_COPY_CHUNK;

            HiddenTransfer *slot = find_free_hidden_transfer();
            if (!slot)
                G6E_RETURN(cudaErrorMemoryAllocation);

            uint64_t transfer_id = 0;
            if (remote_h2d_async_submit(
                    remote.allocation_id,
                    remote.byte_offset + done,
                    sv.stream_id,
                    host + done,
                    chunk,
                    &transfer_id) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));

            uint64_t seq = (*sv.next_transfer_seq) + 1;
            memset(slot, 0, sizeof(*slot));
            slot->live = 1;
            slot->session_generation = g_active_session_generation;
            slot->transfer_id = transfer_id;
            slot->kind = HIDDEN_TRANSFER_H2D;
            slot->allocation_id = remote.allocation_id;
            slot->origin_stream_slot = sv.slot_index;
            slot->origin_stream_seq = seq;
            slot->submit_order = ++g_transfer_submit_order;
            slot->host_dst = NULL;
            slot->bytes = chunk;

            (*sv.next_transfer_seq) = seq;
            sv.frontier[sv.slot_index] = seq;

            printf("G6E_CUDA_MEMCPY_ASYNC kind=H2D transfer_id=%llu stream_id=%llu stream_slot=%zu seq=%llu allocation_id=%llu offset=%llu bytes=%zu hidden=YES\n",
                   (unsigned long long)transfer_id,
                   (unsigned long long)sv.stream_id,
                   sv.slot_index,
                   (unsigned long long)seq,
                   (unsigned long long)remote.allocation_id,
                   (unsigned long long)(remote.byte_offset + done),
                   chunk);

            done += chunk;
        }

        return cudaSuccess;
    }

    if (kind == cudaMemcpyDeviceToHost) {
        if (dst_remote)
            G6E_RETURN(cudaErrorInvalidValue);
        rr = resolve_remote_ptr(src, count, &remote);
        if (rr != RESOLVE_OK)
            G6E_RETURN(map_resolve_error(rr));

        unsigned char *host = (unsigned char *)dst;
        size_t done = 0;

        while (done < count) {
            size_t chunk = count - done;
            if (chunk > (size_t)G6A_COPY_CHUNK)
                chunk = (size_t)G6A_COPY_CHUNK;

            HiddenTransfer *slot = find_free_hidden_transfer();
            if (!slot)
                G6E_RETURN(cudaErrorMemoryAllocation);

            uint64_t transfer_id = 0;
            if (remote_d2h_async_submit(
                    remote.allocation_id,
                    remote.byte_offset + done,
                    sv.stream_id,
                    chunk,
                    &transfer_id) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));

            uint64_t seq = (*sv.next_transfer_seq) + 1;
            memset(slot, 0, sizeof(*slot));
            slot->live = 1;
            slot->session_generation = g_active_session_generation;
            slot->transfer_id = transfer_id;
            slot->kind = HIDDEN_TRANSFER_D2H;
            slot->allocation_id = remote.allocation_id;
            slot->origin_stream_slot = sv.slot_index;
            slot->origin_stream_seq = seq;
            slot->submit_order = ++g_transfer_submit_order;
            slot->host_dst = host + done;
            slot->bytes = chunk;

            (*sv.next_transfer_seq) = seq;
            sv.frontier[sv.slot_index] = seq;

            printf("G6E_CUDA_MEMCPY_ASYNC kind=D2H transfer_id=%llu stream_id=%llu stream_slot=%zu seq=%llu allocation_id=%llu offset=%llu bytes=%zu host_dst=%p hidden=YES\n",
                   (unsigned long long)transfer_id,
                   (unsigned long long)sv.stream_id,
                   sv.slot_index,
                   (unsigned long long)seq,
                   (unsigned long long)remote.allocation_id,
                   (unsigned long long)(remote.byte_offset + done),
                   chunk,
                   (void *)(host + done));

            done += chunk;
        }

        return cudaSuccess;
    }

    if (kind == cudaMemcpyHostToHost) {
        if (dst_remote || src_remote)
            G6E_RETURN(cudaErrorInvalidValue);
        memmove(dst, src, count);
        return cudaSuccess;
    }

    if (kind == cudaMemcpyDeviceToDevice) {
        if (!dst_remote || !src_remote)
            G6E_RETURN(cudaErrorInvalidValue);
        ResolvedRemotePtr dst_remote_ptr, src_remote_ptr;
        if (resolve_remote_ptr(dst, count, &dst_remote_ptr) != RESOLVE_OK || resolve_remote_ptr(src, count, &src_remote_ptr) != RESOLVE_OK)
            G6E_RETURN(cudaErrorInvalidValue);
        if (dst_remote_ptr.allocation_id == src_remote_ptr.allocation_id && dst_remote_ptr.byte_offset < src_remote_ptr.byte_offset + count && src_remote_ptr.byte_offset < dst_remote_ptr.byte_offset + count)
            G6E_RETURN(cudaErrorInvalidValue);
        if (remote_d2d_async(dst_remote_ptr.allocation_id,dst_remote_ptr.byte_offset,src_remote_ptr.allocation_id,src_remote_ptr.byte_offset,count,sv.stream_id)!=0)
            G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
        uint64_t seq=++(*sv.next_transfer_seq); sv.frontier[sv.slot_index]=seq;
        return cudaSuccess;
    }

    G6E_RETURN(cudaErrorInvalidMemcpyDirection);
}

static cudaError_t cudaMemset_locked(void *devPtr, int value, size_t count)
{
    if(capture_active_locked())return capture_reject_locked();

    if (count == 0)
        return cudaSuccess;
    if (!devPtr)
        G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);
    ResolvedRemotePtr remote;
    ResolveResult result = resolve_remote_ptr(devPtr, count, &remote);
    if (result != RESOLVE_OK)
        G6E_RETURN(map_resolve_error(result));
    if (remote_memset(remote.allocation_id, remote.byte_offset,
                      (unsigned char)value, count) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    printf("G6A_CUDA_MEMSET allocation_id=%llu offset=%llu value=%u bytes=%zu result=PASS\n",
           (unsigned long long)remote.allocation_id,
           (unsigned long long)remote.byte_offset,
           (unsigned)((unsigned char)value), count);
    return cudaSuccess;
}

static cudaError_t cudaMemsetAsync_locked(
    void *devPtr, int value, size_t count, cudaStream_t stream)
{
    if (capture_active_locked()) {
        if (!count) return cudaSuccess;
        struct cudaMemsetParams p={.dst=devPtr,.value=(unsigned char)value,.elementSize=1,.width=count,.height=1};
        return capture_submit_locked(stream,cudaGraphNodeTypeMemset,&p);
    }

    if (count == 0)
        return cudaSuccess;
    if (!devPtr)
        G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);
    G6EStreamView sv;
    if (get_stream_view(stream, &sv) != 0)
        G6E_RETURN(cudaErrorInvalidResourceHandle);
    apply_legacy_default_ordering(&sv);
    ResolvedRemotePtr remote;
    ResolveResult result = resolve_remote_ptr(devPtr, count, &remote);
    if (result != RESOLVE_OK)
        G6E_RETURN(map_resolve_error(result));
    if (remote_memset_async(remote.allocation_id, remote.byte_offset,
                            (unsigned char)value, count, sv.stream_id) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    uint64_t sequence = (*sv.next_transfer_seq) + 1;
    *sv.next_transfer_seq = sequence;
    sv.frontier[sv.slot_index] = sequence;
    printf("G6E_CUDA_MEMSET_ASYNC allocation_id=%llu offset=%llu value=%u bytes=%zu stream_id=%llu result=PASS\n",
           (unsigned long long)remote.allocation_id,
           (unsigned long long)remote.byte_offset,
           (unsigned)((unsigned char)value), count,
           (unsigned long long)sv.stream_id);
    return cudaSuccess;
}

static cudaError_t cudaDeviceSynchronize_locked(void)
{
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    if (remote_sync() != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));

    cudaError_t drain_err = drain_all_transfers_blocking();
    if (drain_err != cudaSuccess)
        G6E_RETURN(drain_err);

    printf("G6E_CUDA_DEVICE_SYNCHRONIZE hidden_transfers=0 result=PASS\n");
    return cudaSuccess;
}

static cudaError_t cudaStreamCreate_impl_locked(cudaStream_t *pStream, unsigned int flags, int priority, int with_priority)
{
    if (!pStream)
        G6E_RETURN(cudaErrorInvalidValue);
    *pStream = NULL;

    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    if (g_stream_handle_next >= G6C_MAX_STREAM_HANDLES)
        G6E_RETURN(cudaErrorMemoryAllocation);

    uint64_t *frontier =
        (uint64_t *)calloc(G6E_FRONTIER_SLOTS, sizeof(uint64_t));
    if (!frontier)
        G6E_RETURN(cudaErrorMemoryAllocation);

    uint64_t stream_id = 0;
    int created = with_priority ? remote_create_stream_priority(flags, priority, &stream_id)
                               : remote_create_stream_flags(flags, &stream_id);
    if (created != 0) {
        free(frontier);
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    }

    struct corexCudaStreamHandle *h = &g_stream_handles[g_stream_handle_next];
    memset(h, 0, sizeof(*h));
    h->cookie = G6C_STREAM_COOKIE;
    h->session_generation = g_active_session_generation;
    h->stream_id = stream_id;
    h->flags = flags;
    h->priority = priority;
    h->live = 1;
    h->slot_index = g_stream_handle_next;
    h->next_transfer_seq = 0;
    h->frontier = frontier;
    g_stream_handle_next++;
    *pStream = (cudaStream_t)h;

    printf("G6C_CUDA_STREAM_CREATE handle=%p stream_id=%llu result=PASS\n",
           (void *)*pStream,
           (unsigned long long)stream_id);
    return cudaSuccess;
}

static cudaError_t cudaStreamCreate_locked(cudaStream_t *pStream)
{ return cudaStreamCreate_impl_locked(pStream, cudaStreamDefault, 0, 0); }

static cudaError_t cudaStreamCreateWithFlags_locked(cudaStream_t *pStream, unsigned int flags)
{ return cudaStreamCreate_impl_locked(pStream, flags, 0, 0); }

static cudaError_t cudaStreamCreateWithPriority_locked(cudaStream_t *pStream, unsigned int flags, int priority)
{ return cudaStreamCreate_impl_locked(pStream, flags, priority, 1); }

static cudaError_t cudaStreamGetFlags_locked(cudaStream_t stream, unsigned int *flags)
{
    if (!flags) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    struct corexCudaStreamHandle *h = resolve_stream_handle(stream);
    if (!h) G6E_RETURN(cudaErrorInvalidResourceHandle);
    if (remote_stream_get_flags(h->stream_id, flags) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    return cudaSuccess;
}

static cudaError_t cudaStreamGetPriority_locked(cudaStream_t stream, int *priority)
{
    if (!priority) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    struct corexCudaStreamHandle *h = resolve_stream_handle(stream);
    if (!h) G6E_RETURN(cudaErrorInvalidResourceHandle);
    if (remote_stream_get_priority(h->stream_id, priority) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    return cudaSuccess;
}

static cudaError_t cudaStreamDestroy_locked(cudaStream_t stream)
{
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    struct corexCudaStreamHandle *h = resolve_stream_handle(stream);
    if (!h)
        G6E_RETURN(cudaErrorInvalidResourceHandle);

    uint64_t stream_id = h->stream_id;

    /*
     * Gate 6C V1 keeps destruction conservative: establish completion and
     * host visibility before destroying the remote StreamID. This avoids a
     * local-live/remote-dead split if transfer retirement fails.
     */
    if (remote_stream_sync(stream_id) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));

    cudaError_t drain_err = drain_frontier_blocking(h->frontier);
    if (drain_err != cudaSuccess)
        G6E_RETURN(drain_err);

    if (remote_destroy_stream(stream_id) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));

    printf("G6C_CUDA_STREAM_DESTROY handle=%p stream_id=%llu hidden_transfers_drained=YES result=PASS tombstone=YES\n",
           (void *)stream,
           (unsigned long long)stream_id);

    h->live = 0;
    h->stream_id = 0;
    free(h->frontier);
    h->frontier = NULL;
    return cudaSuccess;
}

static cudaError_t cudaStreamSynchronize_locked(cudaStream_t stream)
{
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    if (stream == NULL) {
        /* Correctness-first V1: context-wide barrier for legacy default stream. */
        if (remote_sync() != 0)
            G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
        cudaError_t err = drain_all_transfers_blocking();
        if (err != cudaSuccess)
            G6E_RETURN(err);
        printf("G6E_CUDA_STREAM_SYNC handle=NULL stream_id=0 mode=LEGACY_CONTEXT_BARRIER host_visible=YES result=PASS\n");
        return cudaSuccess;
    }

    struct corexCudaStreamHandle *h = resolve_stream_handle(stream);
    if (!h)
        G6E_RETURN(cudaErrorInvalidResourceHandle);

    if (remote_stream_sync(h->stream_id) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));

    cudaError_t drain_err = drain_frontier_blocking(h->frontier);
    if (drain_err != cudaSuccess)
        G6E_RETURN(drain_err);

    printf("G6E_CUDA_STREAM_SYNC handle=%p stream_id=%llu host_visible=YES result=PASS\n",
           (void *)stream,
           (unsigned long long)h->stream_id);
    return cudaSuccess;
}

/* Client function pointers never cross CRX9. The worker uses the same stream
 * completion and host-transfer frontier as synchronization, then calls user
 * code outside the Runtime mutex. Subsequent Runtime entries wait at the
 * context boundary, so GPU submissions cannot overtake the host function.
 * This deliberately retains the existing process-wide serialization policy. */
static void *host_callback_worker(void *opaque)
{
    CorexRuntimeContext *context = opaque;
    pthread_mutex_lock(&context->mutex);
    for (;;) {
        while (!context->callback_pending)
            pthread_cond_wait(&context->callback_condition, &context->mutex);
        cudaError_t status = cudaSuccess;
        if (remote_stream_sync(context->callback_stream_id) != 0)
            status = map_last_rpc_error(cudaErrorUnknown);
        if (status == cudaSuccess)
            status = drain_frontier_blocking(context->callback_frontier);
        void (*host)(void *) = context->host_function;
        void (*callback)(cudaStream_t, cudaError_t, void *) = context->stream_callback;
        cudaStream_t stream = context->callback_stream;
        void *data = context->callback_data;
        pthread_mutex_unlock(&context->mutex);
        if (callback) callback(stream, status, data);
        else if (status == cudaSuccess) host(data);
        pthread_mutex_lock(&context->mutex);
        context->callback_pending = 0;
        context->host_function = NULL;
        context->stream_callback = NULL;
        context->callback_data = NULL;
        pthread_cond_broadcast(&context->callback_condition);
    }
    return NULL;
}

static cudaError_t prepare_host_callback_worker_locked(void) {
    CorexRuntimeContext *context = corex_runtime_context_get();
    if (!context->callback_worker_started) {
        pthread_t worker;
        if (pthread_create(&worker, NULL, host_callback_worker, context))
            G6E_RETURN(cudaErrorMemoryAllocation);
        pthread_detach(worker);
        context->callback_worker_started = 1;
    }
    return cudaSuccess;
}
static cudaError_t submit_host_callback_locked(cudaStream_t stream,
    void (*host)(void *), void (*callback)(cudaStream_t, cudaError_t, void *), void *data)
{
    if(capture_active_locked())return capture_reject_locked();
    if (!host && !callback) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess) G6E_RETURN(init);
    G6EStreamView view;
    if (get_stream_view(stream, &view) != 0) G6E_RETURN(cudaErrorInvalidResourceHandle);
    apply_legacy_default_ordering(&view);
    init=prepare_host_callback_worker_locked();if(init)return init;
    CorexRuntimeContext *context = corex_runtime_context_get();
    context->callback_stream = stream;
    context->callback_stream_id = view.stream_id;
    memcpy(context->callback_frontier, view.frontier, sizeof(context->callback_frontier));
    context->host_function = host;
    context->stream_callback = callback;
    context->callback_data = data;
    context->callback_pending = 1;
    pthread_cond_broadcast(&context->callback_condition);
    return cudaSuccess;
}

cudaError_t cudaLaunchHostFunc(cudaStream_t stream, void (*function)(void *), void *data)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = submit_host_callback_locked(stream, function, NULL, data);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaStreamAddCallback(cudaStream_t stream,
    void (*callback)(cudaStream_t, cudaError_t, void *), void *data, unsigned flags)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = flags ? record_error(cudaErrorInvalidValue)
        : submit_host_callback_locked(stream, NULL, callback, data);
    corex_runtime_context_unlock(context);
    return result;
}

static cudaError_t cudaStreamQuery_locked(cudaStream_t stream)
{
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    G6EStreamView sv;
    if (get_stream_view(stream, &sv) != 0)
        G6E_RETURN(cudaErrorInvalidResourceHandle);
    apply_legacy_default_ordering(&sv);

    uint32_t state = STREAM_STATE_READY;
    if (remote_stream_query(sv.stream_id, &state) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));

    printf("G6E_CUDA_STREAM_QUERY handle=%p stream_id=%llu state=%s\n",
           (void *)stream,
           (unsigned long long)sv.stream_id,
           state == STREAM_STATE_READY ? "READY" : "PENDING");

    if (state == STREAM_STATE_PENDING)
        G6E_RETURN(cudaErrorNotReady);
    if (state != STREAM_STATE_READY)
        G6E_RETURN(cudaErrorUnknown);

    int all_ready = 0;
    cudaError_t drain_err =
        drain_frontier_if_ready(sv.frontier, &all_ready);
    if (drain_err != cudaSuccess)
        G6E_RETURN(drain_err);
    if (!all_ready)
        G6E_RETURN(cudaErrorNotReady);

    return cudaSuccess;
}

static cudaError_t cudaEventCreate_locked(cudaEvent_t *event)
{
    if (!event)
        G6E_RETURN(cudaErrorInvalidValue);
    *event = NULL;

    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    if (g_event_handle_next >= G6C_MAX_EVENT_HANDLES)
        G6E_RETURN(cudaErrorMemoryAllocation);

    uint64_t *frontier =
        (uint64_t *)calloc(G6E_FRONTIER_SLOTS, sizeof(uint64_t));
    if (!frontier)
        G6E_RETURN(cudaErrorMemoryAllocation);

    uint64_t event_id = 0;
    if (remote_create_event(&event_id) != 0) {
        free(frontier);
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    }

    struct corexCudaEventHandle *h = &g_event_handles[g_event_handle_next++];
    memset(h, 0, sizeof(*h));
    h->cookie = G6C_EVENT_COOKIE;
    h->session_generation = g_active_session_generation;
    h->event_id = event_id;
    h->live = 1;
    h->recorded = 0;
    h->frontier = frontier;
    *event = (cudaEvent_t)h;

    printf("G6C_CUDA_EVENT_CREATE handle=%p event_id=%llu result=PASS\n",
           (void *)*event,
           (unsigned long long)event_id);
    return cudaSuccess;
}

static cudaError_t cudaEventCreateWithFlags_locked(cudaEvent_t *event, unsigned int flags)
{
    if (!event) G6E_RETURN(cudaErrorInvalidValue);
    if (flags != cudaEventDefault && flags != cudaEventBlockingSync &&
        flags != cudaEventDisableTiming)
        G6E_RETURN(cudaErrorInvalidValue);
    *event = NULL;
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    if (g_event_handle_next >= G6C_MAX_EVENT_HANDLES) G6E_RETURN(cudaErrorMemoryAllocation);
    uint64_t *frontier = calloc(G6E_FRONTIER_SLOTS, sizeof(uint64_t));
    if (!frontier) G6E_RETURN(cudaErrorMemoryAllocation);
    uint64_t event_id = 0;
    if (remote_create_event_flags(flags, &event_id) != 0) { free(frontier); G6E_RETURN(map_last_rpc_error(cudaErrorUnknown)); }
    struct corexCudaEventHandle *h = &g_event_handles[g_event_handle_next++];
    memset(h, 0, sizeof(*h)); h->cookie = G6C_EVENT_COOKIE; h->session_generation = g_active_session_generation;
    h->event_id = event_id; h->flags = flags; h->live = 1; h->frontier = frontier; *event = (cudaEvent_t)h;
    return cudaSuccess;
}

static cudaError_t cudaEventElapsedTime_locked(float *ms, cudaEvent_t start, cudaEvent_t end)
{
    if (!ms) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    struct corexCudaEventHandle *s = resolve_event_handle(start);
    struct corexCudaEventHandle *e = resolve_event_handle(end);
    if (!s || !e) G6E_RETURN(cudaErrorInvalidResourceHandle);
    if ((s->flags & cudaEventDisableTiming) || (e->flags & cudaEventDisableTiming))
        G6E_RETURN(cudaErrorInvalidValue);
    if (remote_event_elapsed(s->event_id, e->event_id, ms) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    return cudaSuccess;
}

static cudaError_t cudaEventDestroy_locked(cudaEvent_t event)
{
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    struct corexCudaEventHandle *h = resolve_event_handle(event);
    if (!h)
        G6E_RETURN(cudaErrorInvalidResourceHandle);

    uint64_t event_id = h->event_id;

    if (h->recorded) {
        if (remote_event_sync(event_id) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));

        cudaError_t drain_err = drain_frontier_blocking(h->frontier);
        if (drain_err != cudaSuccess)
            G6E_RETURN(drain_err);
    }

    if (remote_destroy_event(event_id) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));

    printf("G6C_CUDA_EVENT_DESTROY handle=%p event_id=%llu covered_transfers_drained=%s result=PASS tombstone=YES\n",
           (void *)event,
           (unsigned long long)event_id,
           h->recorded ? "YES" : "N/A");

    h->live = 0;
    h->event_id = 0;
    h->recorded = 0;
    free(h->frontier);
    h->frontier = NULL;
    return cudaSuccess;
}

static cudaError_t cudaEventRecord_locked(cudaEvent_t event, cudaStream_t stream)
{
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    struct corexCudaEventHandle *eh = resolve_event_handle(event);
    if (!eh)
        G6E_RETURN(cudaErrorInvalidResourceHandle);

    G6EStreamView sv;
    if (get_stream_view(stream, &sv) != 0)
        G6E_RETURN(cudaErrorInvalidResourceHandle);
    apply_legacy_default_ordering(&sv);

    if (remote_event_record(eh->event_id, sv.stream_id) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));

    memcpy(eh->frontier,
           sv.frontier,
           G6E_FRONTIER_SLOTS * sizeof(uint64_t));
    eh->recorded = 1;

    printf("G6E_CUDA_EVENT_RECORD event_handle=%p event_id=%llu stream_handle=%p stream_id=%llu frontier_snapshot=YES result=PASS\n",
           (void *)event,
           (unsigned long long)eh->event_id,
           (void *)stream,
           (unsigned long long)sv.stream_id);
    return cudaSuccess;
}

static cudaError_t cudaEventSynchronize_locked(cudaEvent_t event)
{
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    struct corexCudaEventHandle *h = resolve_event_handle(event);
    if (!h)
        G6E_RETURN(cudaErrorInvalidResourceHandle);

    if (remote_event_sync(h->event_id) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));

    cudaError_t drain_err = drain_frontier_blocking(h->frontier);
    if (drain_err != cudaSuccess)
        G6E_RETURN(drain_err);

    printf("G6E_CUDA_EVENT_SYNC handle=%p event_id=%llu host_visible=YES result=PASS\n",
           (void *)event,
           (unsigned long long)h->event_id);
    return cudaSuccess;
}

static cudaError_t cudaEventQuery_locked(cudaEvent_t event)
{
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    struct corexCudaEventHandle *h = resolve_event_handle(event);
    if (!h)
        G6E_RETURN(cudaErrorInvalidResourceHandle);

    uint32_t state = STREAM_STATE_READY;
    if (remote_event_query(h->event_id, &state) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));

    printf("G6E_CUDA_EVENT_QUERY handle=%p event_id=%llu state=%s\n",
           (void *)event,
           (unsigned long long)h->event_id,
           state == STREAM_STATE_READY ? "READY" : "PENDING");

    if (state == STREAM_STATE_PENDING)
        G6E_RETURN(cudaErrorNotReady);
    if (state != STREAM_STATE_READY)
        G6E_RETURN(cudaErrorUnknown);

    int all_ready = 0;
    cudaError_t drain_err =
        drain_frontier_if_ready(h->frontier, &all_ready);
    if (drain_err != cudaSuccess)
        G6E_RETURN(drain_err);
    if (!all_ready)
        G6E_RETURN(cudaErrorNotReady);

    return cudaSuccess;
}

static cudaError_t cudaStreamWaitEvent_locked(
    cudaStream_t stream,
    cudaEvent_t event,
    unsigned int flags)
{
    if (flags != 0)
        G6E_RETURN(cudaErrorInvalidValue);

    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    struct corexCudaEventHandle *eh = resolve_event_handle(event);
    if (!eh)
        G6E_RETURN(cudaErrorInvalidResourceHandle);

    G6EStreamView sv;
    if (get_stream_view(stream, &sv) != 0)
        G6E_RETURN(cudaErrorInvalidResourceHandle);
    apply_legacy_default_ordering(&sv);

    if (remote_stream_wait_event(sv.stream_id, eh->event_id) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));

    if (eh->recorded)
        frontier_merge(sv.frontier, eh->frontier);

    printf("G6E_CUDA_STREAM_WAIT_EVENT stream_handle=%p stream_id=%llu event_handle=%p event_id=%llu causal_frontier_merged=%s result=PASS\n",
           (void *)stream,
           (unsigned long long)sv.stream_id,
           (void *)event,
           (unsigned long long)eh->event_id,
           eh->recorded ? "YES" : "NO");
    return cudaSuccess;
}


static cudaError_t corexRemoteModuleLoad_locked(
    const char *cubin_path,
    corexRemoteModule_t *module_out)
{
    if (!cubin_path || !module_out)
        G6E_RETURN(cudaErrorInvalidValue);
    *module_out = NULL;

    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    if (g_module_handle_next >= G6D_MAX_MODULE_HANDLES)
        G6E_RETURN(cudaErrorMemoryAllocation);

    size_t image_size = 0;
    unsigned char *image = read_file_bytes(cubin_path, &image_size);
    if (!image)
        G6E_RETURN(cudaErrorUnknown);

    const char *base = strrchr(cubin_path, '/');
    base = base ? base + 1 : cubin_path;

    cudaError_t result =
        module_load_bytes_after_runtime(
            base,
            image,
            image_size,
            module_out);

    free(image);

    if (result != cudaSuccess)
        G6E_RETURN(result);

    struct corexRemoteModuleHandle *h =
        resolve_module_handle(*module_out);
    if (!h)
        G6E_RETURN(cudaErrorUnknown);

    printf("G6D_MODULE_LOAD handle=%p module_id=%llu path=%s result=PASS\n",
           (void *)*module_out,
           (unsigned long long)h->module_id,
           cubin_path);
    return cudaSuccess;
}

static cudaError_t corexRemoteModuleUnload_locked(corexRemoteModule_t module)
{
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    G6E_RETURN(module_unload_after_runtime(module));
}


static cudaError_t bind_kernel_identity_after_runtime(
    struct corexRemoteModuleHandle *mh,
    const char *kernel_name,
    G7DKernelOrigin origin,
    const void *host_fun,
    uint64_t registration_generation,
    corexRemoteKernelHandle **kernel_out)
{
    if (!mh || !kernel_name || !kernel_out)
        return cudaErrorInvalidValue;

    *kernel_out = NULL;

    size_t name_len = strlen(kernel_name);
    if (name_len == 0 || name_len >= sizeof(g_kernel_handles[0].name))
        return cudaErrorInvalidValue;

    if (origin == G7D_KERNEL_ORIGIN_COMPILER) {
        if (!host_fun)
            return cudaErrorInvalidValue;

        corexRemoteKernelHandle *existing =
            find_live_compiler_kernel_by_host_fun(host_fun);

        if (existing) {
            if (existing->module_id == mh->module_id &&
                strcmp(existing->name, kernel_name) == 0 &&
                existing->registration_generation == registration_generation) {
                *kernel_out = existing;
                printf("G7D_FUNCTION_BIND_IDEMPOTENT host_fun=%p kernel_id=%llu module_id=%llu generation=%llu name=%s abi=%s\n",
                       host_fun,
                       (unsigned long long)existing->kernel_id,
                       (unsigned long long)existing->module_id,
                       (unsigned long long)existing->registration_generation,
                       existing->name,
                       existing->abi_state == G7D_ABI_READY ? "READY" : "UNKNOWN");
                return cudaSuccess;
            }

            fprintf(stderr,
                    "G7D_FUNCTION_BIND_CONFLICT host_fun=%p existing_module_id=%llu existing_generation=%llu existing_name=%s requested_module_id=%llu requested_generation=%llu requested_name=%s\n",
                    host_fun,
                    (unsigned long long)existing->module_id,
                    (unsigned long long)existing->registration_generation,
                    existing->name,
                    (unsigned long long)mh->module_id,
                    (unsigned long long)registration_generation,
                    kernel_name);
            return cudaErrorInvalidValue;
        }
    }

    if (g_kernel_handle_next >= G6D_MAX_KERNEL_HANDLES)
        return cudaErrorMemoryAllocation;

    uint64_t kernel_id = 0;
    if (remote_get_kernel(mh->module_id, kernel_name, &kernel_id) != 0)
        return map_last_rpc_error(cudaErrorUnknown);

    corexRemoteKernelHandle *kh = &g_kernel_handles[g_kernel_handle_next++];
    memset(kh, 0, sizeof(*kh));
    kh->cookie = G6D_KERNEL_COOKIE;
    kh->session_generation = g_active_session_generation;
    kh->kernel_id = kernel_id;
    kh->module_id = mh->module_id;
    kh->live = 1;
    kh->origin = origin;
    kh->abi_state = G7D_ABI_UNKNOWN;
    kh->host_fun = host_fun;
    kh->registration_generation = registration_generation;
    snprintf(kh->name, sizeof(kh->name), "%s", kernel_name);

    *kernel_out = kh;
    return cudaSuccess;
}

static cudaError_t corexRemoteRegisterKernel_locked(
    corexRemoteModule_t module,
    const char *kernel_name,
    const corexRemoteKernelArgDesc *args,
    size_t argc,
    const void **func_out)
{
    if (!kernel_name || !func_out || argc > G6D_MAX_KERNEL_ARGS)
        G6E_RETURN(cudaErrorInvalidValue);
    if (argc > 0 && !args)
        G6E_RETURN(cudaErrorInvalidValue);
    *func_out = NULL;

    /*
     * Validate the explicit ABI before creating a remote KernelID so a bad
     * controlled descriptor cannot leave a half-registered client object.
     */
    for (size_t i = 0; i < argc; ++i) {
        if (args[i].kind == COREX_REMOTE_KERNEL_ARG_DEVICE_PTR) {
            if (args[i].size != sizeof(void *))
                G6E_RETURN(cudaErrorInvalidValue);
        } else if (args[i].kind == COREX_REMOTE_KERNEL_ARG_BY_VALUE) {
            if (args[i].size == 0)
                G6E_RETURN(cudaErrorInvalidValue);
        } else {
            G6E_RETURN(cudaErrorInvalidValue);
        }
    }

    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        G6E_RETURN(init);

    struct corexRemoteModuleHandle *mh = resolve_module_handle(module);
    if (!mh)
        G6E_RETURN(cudaErrorInvalidResourceHandle);

    corexRemoteKernelHandle *kh = NULL;
    cudaError_t bind_rc = bind_kernel_identity_after_runtime(
        mh,
        kernel_name,
        G7D_KERNEL_ORIGIN_CONTROLLED,
        NULL,
        0,
        &kh);
    if (bind_rc != cudaSuccess)
        G6E_RETURN(bind_rc);

    kh->argc = argc;
    kh->packed_layout_ready = 0;
    if (argc > 0)
        memcpy(kh->args, args, argc * sizeof(args[0]));
    kh->abi_state = G7D_ABI_READY;

    *func_out = (const void *)kh;
    printf("G6D_KERNEL_REGISTER token=%p kernel_id=%llu module_id=%llu name=%s argc=%zu abi=READY origin=CONTROLLED result=PASS\n",
           *func_out,
           (unsigned long long)kh->kernel_id,
           (unsigned long long)kh->module_id,
           kh->name,
           argc);
    return cudaSuccess;
}


static const char *g7e_abi_state_name(G7DAbiState state)
{
    switch (state) {
    case G7D_ABI_UNKNOWN:
        return "UNKNOWN";
    case G7D_ABI_READY:
        return "READY";
    case G7D_ABI_FAILED:
        return "FAILED";
    default:
        return "INVALID";
    }
}

static cudaError_t g7e_attach_compiler_abi_from_metadata(
    const G7CFatbinRegistration *reg,
    corexRemoteKernelHandle *kh,
    const char *device_name)
{
    if (!reg || !kh || !device_name)
        return cudaErrorInvalidValue;

    if (!reg->image_ptr || reg->image_size == 0) {
        kh->abi_state = G7D_ABI_FAILED;
        return cudaErrorInvalidValue;
    }

    if (kh->abi_state == G7D_ABI_READY) {
        printf("G7E_ABI_ATTACH_IDEMPOTENT kernel_id=%llu name=%s argc=%zu abi=READY\n",
               (unsigned long long)kh->kernel_id,
               kh->name,
               kh->argc);
        return cudaSuccess;
    }

    CorexModuleMeta *module_meta =
        (CorexModuleMeta *)calloc(1, sizeof(*module_meta));
    if (!module_meta) {
        kh->abi_state = G7D_ABI_FAILED;
        return cudaErrorMemoryAllocation;
    }

    char parse_error[384];
    int parse_rc = corex_parse_metadata(
        reg->image_ptr,
        reg->image_size,
        module_meta,
        parse_error,
        sizeof(parse_error));

    if (parse_rc != 0) {
        fprintf(stderr,
                "G7E_METADATA_PARSE_FAIL generation=%llu module_id=%llu kernel_id=%llu name=%s error=%s\n",
                (unsigned long long)reg->generation,
                (unsigned long long)kh->module_id,
                (unsigned long long)kh->kernel_id,
                device_name,
                parse_error);
        kh->abi_state = G7D_ABI_FAILED;
        free(module_meta);
        return cudaErrorInvalidValue;
    }

    const CorexKernelMeta *meta =
        corex_find_kernel_meta(module_meta, device_name);
    if (!meta) {
        fprintf(stderr,
                "G7E_METADATA_KERNEL_NOT_FOUND generation=%llu module_id=%llu kernel_id=%llu name=%s\n",
                (unsigned long long)reg->generation,
                (unsigned long long)kh->module_id,
                (unsigned long long)kh->kernel_id,
                device_name);
        kh->abi_state = G7D_ABI_FAILED;
        free(module_meta);
        return cudaErrorInvalidValue;
    }

    if (meta->argc > G6D_MAX_KERNEL_ARGS) {
        fprintf(stderr,
                "G7E_ABI_NORMALIZE_FAIL kernel_id=%llu name=%s reason=ARGC argc=%u max=%u\n",
                (unsigned long long)kh->kernel_id,
                device_name,
                meta->argc,
                (unsigned)G6D_MAX_KERNEL_ARGS);
        kh->abi_state = G7D_ABI_FAILED;
        free(module_meta);
        return cudaErrorNotSupported;
    }

    corexRemoteKernelArgDesc normalized[G6D_MAX_KERNEL_ARGS];
    memset(normalized, 0, sizeof(normalized));

    uint64_t prior_end = 0;
    for (uint32_t i = 0; i < meta->argc; ++i) {
        const CorexArgMeta *arg = &meta->args[i];

        if (arg->size == 0) {
            fprintf(stderr,
                    "G7E_ABI_NORMALIZE_FAIL kernel_id=%llu name=%s arg=%u reason=ZERO_SIZE\n",
                    (unsigned long long)kh->kernel_id,
                    device_name,
                    i);
            kh->abi_state = G7D_ABI_FAILED;
            free(module_meta);
            return cudaErrorNotSupported;
        }

        uint64_t arg_end = (uint64_t)arg->offset + (uint64_t)arg->size;
        if (arg_end < arg->offset ||
            arg_end > meta->kernarg_segment_size ||
            (i > 0 && (uint64_t)arg->offset < prior_end)) {
            fprintf(stderr,
                    "G7E_ABI_NORMALIZE_FAIL kernel_id=%llu name=%s arg=%u reason=LAYOUT offset=%u size=%u kernarg=%u prior_end=%llu\n",
                    (unsigned long long)kh->kernel_id,
                    device_name,
                    i,
                    arg->offset,
                    arg->size,
                    meta->kernarg_segment_size,
                    (unsigned long long)prior_end);
            kh->abi_state = G7D_ABI_FAILED;
            free(module_meta);
            return cudaErrorNotSupported;
        }
        prior_end = arg_end;

        if (arg->kind == COREX_META_ARG_GLOBAL_BUFFER) {
            if (arg->size != sizeof(void *) ||
                strcmp(arg->address_space, "global") != 0) {
                fprintf(stderr,
                        "G7E_ABI_NORMALIZE_FAIL kernel_id=%llu name=%s arg=%u reason=GLOBAL_BUFFER_SHAPE size=%u address_space=%s\n",
                        (unsigned long long)kh->kernel_id,
                        device_name,
                        i,
                        arg->size,
                        arg->address_space);
                kh->abi_state = G7D_ABI_FAILED;
                free(module_meta);
                return cudaErrorNotSupported;
            }

            normalized[i].kind =
                COREX_REMOTE_KERNEL_ARG_DEVICE_PTR;
            normalized[i].size = (uint32_t)sizeof(void *);
        } else if (arg->kind == COREX_META_ARG_BY_VALUE) {
            normalized[i].kind =
                COREX_REMOTE_KERNEL_ARG_BY_VALUE;
            normalized[i].size = arg->size;
        } else {
            fprintf(stderr,
                    "G7E_ABI_NORMALIZE_FAIL kernel_id=%llu name=%s arg=%u reason=UNKNOWN_KIND value_kind=%s\n",
                    (unsigned long long)kh->kernel_id,
                    device_name,
                    i,
                    arg->value_kind);
            kh->abi_state = G7D_ABI_FAILED;
            free(module_meta);
            return cudaErrorNotSupported;
        }

        printf("G7E_ABI_ARG kernel_id=%llu name=%s arg=%u meta_kind=%s offset=%u size=%u normalized=%s\n",
               (unsigned long long)kh->kernel_id,
               device_name,
               i,
               corex_meta_arg_kind_name(arg->kind),
               arg->offset,
               arg->size,
               normalized[i].kind == COREX_REMOTE_KERNEL_ARG_DEVICE_PTR
                   ? "DEVICE_PTR"
                   : "BY_VALUE");
    }

    kh->argc = meta->argc;
    if (kh->argc > 0)
        memcpy(kh->args, normalized, kh->argc * sizeof(normalized[0]));
    for (size_t i = 0; i < kh->argc; ++i)
        kh->arg_offsets[i] = meta->args[i].offset;
    kh->packed_layout_ready = 1;
    kh->abi_state = G7D_ABI_READY;

    printf("G7E_ABI_ATTACH generation=%llu module_id=%llu kernel_id=%llu name=%s argc=%zu kernarg_size=%u kernarg_align=%u abi=READY result=PASS\n",
           (unsigned long long)reg->generation,
           (unsigned long long)kh->module_id,
           (unsigned long long)kh->kernel_id,
           device_name,
           kh->argc,
           meta->kernarg_segment_size,
           meta->kernarg_segment_align);

    free(module_meta);
    return cudaSuccess;
}

/*
 * Gate 7E compiler registration hooks.
 *
 * Gate 7D identity binding is preserved:
 *     hostFun + deviceName -> existing GET_KERNEL -> existing KernelID.
 *
 * Gate 7E then parses the exact Gate-7C extracted ELF locally with the canonical
 * CoreX metadata parser and attaches normalized DEVICE_PTR/BY_VALUE descriptors
 * to the same existing kernel handle.
 */
static void **__cudaRegisterFatBinary_locked(void *fatCubin)
{
    if (g_g7c_registration_next >= G7C_MAX_FATBIN_REGISTRATIONS) {
        fprintf(stderr,
                "G7C_REGISTER_FATBINARY_FAIL stage=ALLOC error=NO_REGISTRATION_SLOT\n");
        return NULL;
    }

    G7CFatbinRegistration *reg =
        &g_g7c_registrations[g_g7c_registration_next++];
    memset(reg, 0, sizeof(*reg));

    reg->cookie = G7C_REG_COOKIE;
    reg->generation = g_g7c_generation_next++;
    reg->state = G7C_REG_REGISTERING;
    reg->compiler_wrapper = fatCubin;
    reg->registration_error = cudaSuccess;

    printf("G7C_REGISTER_FATBINARY handle=%p generation=%llu wrapper=%p\n",
           (void *)reg,
           (unsigned long long)reg->generation,
           fatCubin);

    CorexLoadableImage image;
    char extraction_error[384];

    int extraction_rc =
        corex_image_from_compiler_wrapper(
            fatCubin,
            &image,
            extraction_error,
            sizeof(extraction_error));

    if (extraction_rc != 0) {
        reg->state = G7C_REG_FAILED;
        reg->registration_error = cudaErrorInvalidValue;
        reg->extraction_error = extraction_rc;

        fprintf(stderr,
                "G7C_REGISTER_FATBINARY_FAIL handle=%p generation=%llu stage=EXTRACT rc=%d error=%s\n",
                (void *)reg,
                (unsigned long long)reg->generation,
                extraction_rc,
                extraction_error);
        return (void **)reg;
    }

    reg->fatbin_ptr = image.fatbin_bytes;
    reg->fatbin_size = image.fatbin_size;
    reg->image_ptr = image.image_bytes;
    reg->image_size = image.image_size;
    reg->image_offset = image.image_offset;

    printf("G7C_FATBIN_SPAN handle=%p generation=%llu bytes=%zu object=%s\n",
           (void *)reg,
           (unsigned long long)reg->generation,
           reg->fatbin_size,
           image.object_name);

    printf("G7C_IMAGE_EXTRACT handle=%p generation=%llu offset=%zu bytes=%zu result=PASS\n",
           (void *)reg,
           (unsigned long long)reg->generation,
           reg->image_offset,
           reg->image_size);

    char wire_name[96];
    int name_len =
        snprintf(
            wire_name,
            sizeof(wire_name),
            "g7c-auto-%llu.cubin",
            (unsigned long long)reg->generation);

    if (name_len <= 0 || (size_t)name_len >= sizeof(wire_name)) {
        reg->state = G7C_REG_FAILED;
        reg->registration_error = cudaErrorInvalidValue;

        fprintf(stderr,
                "G7C_REGISTER_FATBINARY_FAIL handle=%p generation=%llu stage=NAME\n",
                (void *)reg,
                (unsigned long long)reg->generation);
        return (void **)reg;
    }

    cudaError_t load_result =
        g7c_hidden_module_load_bytes(
            wire_name,
            reg->image_ptr,
            reg->image_size,
            &reg->remote_module);

    if (load_result != cudaSuccess) {
        reg->state = G7C_REG_FAILED;
        reg->registration_error = load_result;

        fprintf(stderr,
                "G7C_REGISTER_FATBINARY_FAIL handle=%p generation=%llu stage=UPLOAD cuda_error=%d(%s)\n",
                (void *)reg,
                (unsigned long long)reg->generation,
                (int)load_result,
                cudaGetErrorString(load_result));
        return (void **)reg;
    }

    struct corexRemoteModuleHandle *module_handle =
        resolve_module_handle(reg->remote_module);
    if (!module_handle) {
        reg->state = G7C_REG_FAILED;
        reg->registration_error = cudaErrorUnknown;

        fprintf(stderr,
                "G7C_REGISTER_FATBINARY_FAIL handle=%p generation=%llu stage=MODULE_HANDLE\n",
                (void *)reg,
                (unsigned long long)reg->generation);
        return (void **)reg;
    }

    reg->module_id_snapshot = module_handle->module_id;
    reg->session_generation = g_active_session_generation;
    reg->state = G7C_REG_REMOTE_READY;

    printf("G7C_MODULE_AUTO_LOAD handle=%p generation=%llu module_handle=%p module_id=%llu bytes=%zu result=PASS\n",
           (void *)reg,
           (unsigned long long)reg->generation,
           (void *)reg->remote_module,
           (unsigned long long)reg->module_id_snapshot,
           reg->image_size);

    return (void **)reg;
}

/* Globals share the allocation/fake-VA registry; their native storage belongs
 * to the module. Compiler hooks must preserve the caller's TLS error state. */
static VirtualAllocation *find_registered_symbol(const void *symbol)
{
    if (!symbol) return NULL;
    for (size_t i = 0; i < G6A_MAX_ALLOCS; ++i) {
        VirtualAllocation *allocation = &g_allocs[i];
        if (allocation->live && allocation->session_generation == g_active_session_generation &&
            allocation->parent_module_id && allocation->host_symbol == symbol)
            return allocation;
    }
    return NULL;
}

static void __cudaRegisterVar_locked(void **handle, char *host_var,
                                    const char *device_name, size_t size)
{
    G7CFatbinRegistration *reg = g7c_resolve_registration(handle);
    if (!reg || (reg->state != G7C_REG_REMOTE_READY && reg->state != G7C_REG_LIVE) ||
        !reg->remote_module || !host_var || !device_name || !size)
        return;
    size_t name_length = strlen(device_name);
    if (!name_length || name_length > COREX_GENERATED_CUDAGETSYMBOLADDRESS_REQUEST_NAME_MAX_BYTES)
        return;
    if (find_registered_symbol(host_var)) return;

    G7CHiddenErrorSnapshot snapshot = g7c_snapshot_hidden_error_state();
    cudaError_t result = ensure_runtime();
    VirtualAllocation *slot = NULL;
    size_t aligned = 0, span = 0;
    if (result == cudaSuccess) {
        slot = find_free_slot();
        if (!slot || align_up_size(size, (size_t)G6A_VA_ALIGNMENT, &aligned) != 0 ||
            aligned > SIZE_MAX - (size_t)G6A_VA_GUARD_BYTES)
            result = cudaErrorMemoryAllocation;
        else {
            span = aligned + (size_t)G6A_VA_GUARD_BYTES;
            if (g_va_next > (size_t)G6A_VA_ARENA_BYTES ||
                span > (size_t)G6A_VA_ARENA_BYTES - g_va_next)
                result = cudaErrorMemoryAllocation;
        }
    }
    if (result == cudaSuccess) {
        CorexGeneratedcudaGetSymbolAddressRequest request = {.module = reg->module_id_snapshot,
                                                             .name_length = (uint32_t)name_length};
        memcpy(request.name, device_name, name_length + 1);
        CorexGeneratedcudaGetSymbolAddressResponse response;
        if (corex_generated_call_cudaGetSymbolAddress(generated_rpc_call, &request, &response) != 0)
            result = map_last_rpc_error(cudaErrorInvalidSymbol);
        else if (!response.allocation || response.bytes != size)
            result = cudaErrorInvalidSymbol;
        else {
            memset(slot, 0, sizeof(*slot));
            slot->live = 1;
            slot->session_generation = g_active_session_generation;
            slot->virtual_base = (uintptr_t)(g_va_arena + g_va_next);
            slot->size = size;
            slot->allocation_id = response.allocation;
            slot->parent_module_id = reg->module_id_snapshot;
            slot->host_symbol = host_var;
            slot->layout_kind = COREX_LAYOUT_LINEAR;
            slot->logical_width_bytes = size;
            slot->logical_height = slot->logical_depth = 1;
            slot->pitch = slot->slice_pitch = size;
            g_va_next += span;
        }
    }
    g7c_restore_hidden_error_state(snapshot);
    fprintf(stderr, "REGISTER_VAR name=%s module=%llu bytes=%zu result=%d\n",
            device_name, (unsigned long long)reg->module_id_snapshot, size, (int)result);
}

static void __cudaRegisterFunction_locked(
    void **fatCubinHandle,
    const char *hostFun,
    char *deviceFun,
    const char *deviceName,
    int thread_limit,
    void *tid,
    void *bid,
    void *bDim,
    void *gDim,
    int *wSize)
{
    (void)deviceFun;
    (void)thread_limit;
    (void)tid;
    (void)bid;
    (void)bDim;
    (void)gDim;
    (void)wSize;

    G7CFatbinRegistration *reg =
        g7c_resolve_registration(fatCubinHandle);

    if (!reg) {
        fprintf(stderr,
                "G7D_REGISTER_FUNCTION_REJECT reason=INVALID_PARENT handle=%p host_fun=%p name=%s\n",
                (void *)fatCubinHandle,
                (const void *)hostFun,
                deviceName ? deviceName : "<null>");
        return;
    }

    reg->function_registration_calls++;

    if (reg->state == G7C_REG_FAILED ||
        reg->state == G7C_REG_UNLOAD_FAILED ||
        reg->state == G7C_REG_DEAD ||
        !reg->remote_module) {
        fprintf(stderr,
                "G7D_REGISTER_FUNCTION_REJECT reason=PARENT_NOT_READY handle=%p generation=%llu state=%s host_fun=%p name=%s count=%u\n",
                (void *)reg,
                (unsigned long long)reg->generation,
                g7c_registration_state_name(reg->state),
                (const void *)hostFun,
                deviceName ? deviceName : "<null>",
                reg->function_registration_calls);
        return;
    }

    if (reg->state != G7C_REG_REMOTE_READY &&
        reg->state != G7C_REG_LIVE) {
        fprintf(stderr,
                "G7D_REGISTER_FUNCTION_REJECT reason=PARENT_STATE handle=%p generation=%llu state=%s host_fun=%p name=%s count=%u\n",
                (void *)reg,
                (unsigned long long)reg->generation,
                g7c_registration_state_name(reg->state),
                (const void *)hostFun,
                deviceName ? deviceName : "<null>",
                reg->function_registration_calls);
        return;
    }

    if (!hostFun || !deviceName || deviceName[0] == '\0') {
        fprintf(stderr,
                "G7D_REGISTER_FUNCTION_REJECT reason=INVALID_IDENTITY handle=%p generation=%llu host_fun=%p name=%s\n",
                (void *)reg,
                (unsigned long long)reg->generation,
                (const void *)hostFun,
                deviceName ? deviceName : "<null>");
        return;
    }

    struct corexRemoteModuleHandle *mh =
        resolve_module_handle(reg->remote_module);
    if (!mh) {
        fprintf(stderr,
                "G7D_REGISTER_FUNCTION_REJECT reason=MODULE_HANDLE handle=%p generation=%llu host_fun=%p name=%s\n",
                (void *)reg,
                (unsigned long long)reg->generation,
                (const void *)hostFun,
                deviceName);
        return;
    }

    /*
     * Registration occurs in a compiler-generated static constructor. Preserve
     * the user's TLS Runtime error state exactly like Gate 7C module auto-load.
     */
    G7CHiddenErrorSnapshot snapshot =
        g7c_snapshot_hidden_error_state();

    cudaError_t init = ensure_runtime();
    corexRemoteKernelHandle *kh = NULL;
    cudaError_t bind_rc = init;

    if (init == cudaSuccess) {
        bind_rc = bind_kernel_identity_after_runtime(
            mh,
            deviceName,
            G7D_KERNEL_ORIGIN_COMPILER,
            (const void *)hostFun,
            reg->generation,
            &kh);
    }

    g7c_restore_hidden_error_state(snapshot);

    if (bind_rc != cudaSuccess || !kh) {
        fprintf(stderr,
                "G7D_REGISTER_FUNCTION_FAIL handle=%p generation=%llu module_id=%llu host_fun=%p name=%s rc=%d(%s)\n",
                (void *)reg,
                (unsigned long long)reg->generation,
                (unsigned long long)reg->module_id_snapshot,
                (const void *)hostFun,
                deviceName,
                (int)bind_rc,
                cudaGetErrorString(bind_rc));
        return;
    }

    printf("G7D_FUNCTION_BIND handle=%p generation=%llu module_id=%llu host_fun=%p kernel_handle=%p kernel_id=%llu name=%s abi=%s result=PASS\n",
           (void *)reg,
           (unsigned long long)reg->generation,
           (unsigned long long)kh->module_id,
           (const void *)hostFun,
           (void *)kh,
           (unsigned long long)kh->kernel_id,
           kh->name,
           g7e_abi_state_name(kh->abi_state));

    cudaError_t abi_rc =
        g7e_attach_compiler_abi_from_metadata(reg, kh, deviceName);

    if (abi_rc != cudaSuccess) {
        fprintf(stderr,
                "G7E_REGISTER_FUNCTION_ABI_FAIL handle=%p generation=%llu module_id=%llu host_fun=%p kernel_id=%llu name=%s rc=%d(%s) abi=%s\n",
                (void *)reg,
                (unsigned long long)reg->generation,
                (unsigned long long)kh->module_id,
                (const void *)hostFun,
                (unsigned long long)kh->kernel_id,
                kh->name,
                (int)abi_rc,
                cudaGetErrorString(abi_rc),
                g7e_abi_state_name(kh->abi_state));
        return;
    }
}

static void __cudaRegisterFatBinaryEnd_locked(void **fatCubinHandle)
{
    G7CFatbinRegistration *reg =
        g7c_resolve_registration(fatCubinHandle);

    if (!reg) {
        fprintf(stderr,
                "G7C_REGISTER_FATBINARY_END invalid_handle=%p\n",
                (void *)fatCubinHandle);
        return;
    }

    if (reg->state == G7C_REG_REMOTE_READY)
        reg->state = G7C_REG_LIVE;

    printf("G7C_REGISTER_FATBINARY_END handle=%p generation=%llu state=%s module_id=%llu function_registrations=%u\n",
           (void *)reg,
           (unsigned long long)reg->generation,
           g7c_registration_state_name(reg->state),
           (unsigned long long)reg->module_id_snapshot,
           reg->function_registration_calls);
}

static void __cudaUnregisterFatBinary_locked(void **fatCubinHandle)
{
    G7CFatbinRegistration *reg =
        g7c_resolve_registration(fatCubinHandle);

    if (!reg) {
        fprintf(stderr,
                "G7C_UNREGISTER_FATBINARY invalid_handle=%p\n",
                (void *)fatCubinHandle);
        return;
    }

    printf("G7C_UNREGISTER_FATBINARY handle=%p generation=%llu module_id=%llu state=%s\n",
           (void *)reg,
           (unsigned long long)reg->generation,
           (unsigned long long)reg->module_id_snapshot,
           g7c_registration_state_name(reg->state));

    if ((reg->state == G7C_REG_LIVE ||
         reg->state == G7C_REG_REMOTE_READY ||
         reg->state == G7C_REG_UNLOAD_FAILED) &&
        reg->remote_module) {

        cudaError_t unload_result =
            g7c_hidden_module_unload(reg->remote_module);

        if (unload_result == cudaSuccess) {
            printf("G7C_MODULE_AUTO_UNLOAD handle=%p generation=%llu module_id=%llu result=PASS\n",
                   (void *)reg,
                   (unsigned long long)reg->generation,
                   (unsigned long long)reg->module_id_snapshot);

            reg->remote_module = NULL;
            reg->state = G7C_REG_DEAD;
        } else {
            reg->registration_error = unload_result;
            reg->state = G7C_REG_UNLOAD_FAILED;

            fprintf(stderr,
                    "G7C_MODULE_AUTO_UNLOAD_FAIL handle=%p generation=%llu module_id=%llu cuda_error=%d(%s)\n",
                    (void *)reg,
                    (unsigned long long)reg->generation,
                    (unsigned long long)reg->module_id_snapshot,
                    (int)unload_result,
                    cudaGetErrorString(unload_result));
        }
    } else if (reg->state == G7C_REG_FAILED) {
        reg->state = G7C_REG_DEAD;
    }

    printf("G7C_REGISTRATION_TOMBSTONE handle=%p generation=%llu state=%s\n",
           (void *)reg,
           (unsigned long long)reg->generation,
           g7c_registration_state_name(reg->state));
}

static void g7c_cleanup_registrations_before_runtime_shutdown(void)
{
    for (size_t i = 0; i < g_g7c_registration_next; ++i) {
        G7CFatbinRegistration *reg = &g_g7c_registrations[i];

        if (reg->cookie != G7C_REG_COOKIE)
            continue;

        if ((reg->state == G7C_REG_LIVE ||
             reg->state == G7C_REG_REMOTE_READY ||
             reg->state == G7C_REG_UNLOAD_FAILED) &&
            reg->remote_module) {

            cudaError_t unload_result =
                g7c_hidden_module_unload(reg->remote_module);

            if (unload_result == cudaSuccess) {
                printf("G7C_SHUTDOWN_AUTO_UNLOAD handle=%p generation=%llu module_id=%llu result=PASS\n",
                       (void *)reg,
                       (unsigned long long)reg->generation,
                       (unsigned long long)reg->module_id_snapshot);

                reg->remote_module = NULL;
                reg->state = G7C_REG_DEAD;
            } else {
                reg->registration_error = unload_result;
                reg->state = G7C_REG_UNLOAD_FAILED;

                fprintf(stderr,
                        "G7C_SHUTDOWN_AUTO_UNLOAD_FAIL handle=%p generation=%llu module_id=%llu cuda_error=%d(%s)\n",
                        (void *)reg,
                        (unsigned long long)reg->generation,
                        (unsigned long long)reg->module_id_snapshot,
                        (int)unload_result,
                        cudaGetErrorString(unload_result));
            }
        } else if (reg->state == G7C_REG_FAILED) {
            reg->state = G7C_REG_DEAD;
        }
    }
}

static void g7c_finalize_registrations_after_session_close(void)
{
    for (size_t i = 0; i < g_g7c_registration_next; ++i) {
        G7CFatbinRegistration *reg = &g_g7c_registrations[i];

        if (reg->cookie != G7C_REG_COOKIE)
            continue;

        if (reg->remote_module) {
            printf("G7C_REGISTRATION_SESSION_CLEANUP handle=%p generation=%llu module_id=%llu prior_state=%s\n",
                   (void *)reg,
                   (unsigned long long)reg->generation,
                   (unsigned long long)reg->module_id_snapshot,
                   g7c_registration_state_name(reg->state));

            reg->remote_module = NULL;
            reg->state = G7C_REG_DEAD;
        }
    }
}



static cudaError_t serialize_kernel_launch(const void *func, dim3 gridDim, dim3 blockDim,
                                           void **args, size_t sharedMem, uint64_t stream_id,
                                           unsigned char **payload_out, uint32_t *length_out,int graph_resources) {
    corexRemoteKernelHandle *kh = resolve_kernel_reference(func);
    if (!kh)
        G6E_RETURN(cudaErrorInvalidResourceHandle);

    if (kh->abi_state != G7D_ABI_READY) {
        printf("G7E_LAUNCH_REJECT_ABI_NOT_READY func=%p kernel_handle=%p kernel_id=%llu "
               "module_id=%llu name=%s origin=%s abi=%s result=LOCAL_REJECT\n",
               func, (void *)kh, (unsigned long long)kh->kernel_id,
               (unsigned long long)kh->module_id, kh->name,
               kh->origin == G7D_KERNEL_ORIGIN_COMPILER ? "COMPILER" : "CONTROLLED",
               g7e_abi_state_name(kh->abi_state));
        G6E_RETURN(cudaErrorNotSupported);
    }

    if (gridDim.x == 0 || gridDim.y == 0 || gridDim.z == 0 || blockDim.x == 0 || blockDim.y == 0 ||
        blockDim.z == 0 || sharedMem > UINT32_MAX)
        G6E_RETURN(cudaErrorInvalidValue);
    if (kh->argc > 0 && !args)
        G6E_RETURN(cudaErrorInvalidValue);

    uint64_t total64 = 48;
    for (size_t i = 0; i < kh->argc; ++i) {
        if (!args[i])
            G6E_RETURN(cudaErrorInvalidValue);
        if (kh->args[i].kind == COREX_REMOTE_KERNEL_ARG_DEVICE_PTR)
            total64 += 24;
        else
            total64 += 8ULL + kh->args[i].size;
    }
    if (total64 > UINT32_MAX)
        G6E_RETURN(cudaErrorInvalidValue);

    uint32_t payload_len = (uint32_t)total64;
    unsigned char *payload = (unsigned char *)malloc(payload_len);
    if (!payload)
        G6E_RETURN(cudaErrorMemoryAllocation);

    size_t pos = 0;
    corex_protocol_write_u64(payload, &pos, kh->kernel_id);
    corex_protocol_write_u64(payload, &pos, stream_id);
    corex_protocol_write_u32(payload, &pos, gridDim.x);
    corex_protocol_write_u32(payload, &pos, gridDim.y);
    corex_protocol_write_u32(payload, &pos, gridDim.z);
    corex_protocol_write_u32(payload, &pos, blockDim.x);
    corex_protocol_write_u32(payload, &pos, blockDim.y);
    corex_protocol_write_u32(payload, &pos, blockDim.z);
    corex_protocol_write_u32(payload, &pos, (uint32_t)sharedMem);
    corex_protocol_write_u32(payload, &pos, (uint32_t)kh->argc);

    cudaError_t result = cudaSuccess;
    for (size_t i = 0; i < kh->argc; ++i) {
        if (kh->args[i].kind == COREX_REMOTE_KERNEL_ARG_DEVICE_PTR) {
            void *device_ptr = NULL;
            memcpy(&device_ptr, args[i], sizeof(device_ptr));

            ResolvedRemotePtr remote;
            ResolveResult rr = resolve_remote_ptr_mode(device_ptr, 1, &remote,graph_resources);
            if (rr != RESOLVE_OK) {
                result = map_resolve_error(rr);
                goto out;
            }

            corex_protocol_write_u32(payload, &pos, ARG_REMOTE_PTR);
            corex_protocol_write_u32(payload, &pos, 16);
            corex_protocol_write_u64(payload, &pos, remote.allocation_id);
            corex_protocol_write_u64(payload, &pos, remote.byte_offset);

            printf("G6D_LAUNCH_ARG arg=%zu kind=REMOTE_PTR allocation_id=%llu offset=%llu\n", i,
                   (unsigned long long)remote.allocation_id,
                   (unsigned long long)remote.byte_offset);
        } else {
            uint32_t raw_size = kh->args[i].size;
            corex_protocol_write_u32(payload, &pos, ARG_RAW_VALUE);
            corex_protocol_write_u32(payload, &pos, raw_size);
            memcpy(payload + pos, args[i], raw_size);
            pos += raw_size;

            printf("G6D_LAUNCH_ARG arg=%zu kind=RAW_VALUE bytes=%u\n", i, raw_size);
        }
    }

    if (pos != payload_len) {
        result = cudaErrorUnknown;
        goto out;
    }

    *payload_out = payload;
    *length_out = payload_len;
    return cudaSuccess;
out:
    free(payload);
    return record_error(result);
}

static cudaError_t cudaLaunchKernel_locked(const void *func, dim3 gridDim, dim3 blockDim,
                                           void **args, size_t sharedMem, cudaStream_t stream) {
    if (capture_active_locked()) {
        if (sharedMem > UINT32_MAX)
            return capture_reject_locked();
        struct cudaKernelNodeParams p = {.func = (void *)func,
                                         .gridDim = gridDim,
                                         .blockDim = blockDim,
                                         .sharedMemBytes = (unsigned)sharedMem,
                                         .kernelParams = args};
        return capture_submit_locked(stream, cudaGraphNodeTypeKernel, &p);
    }

    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess)
        return init;
    G6EStreamView sv;
    if (get_stream_view(stream, &sv) != 0)
        G6E_RETURN(cudaErrorInvalidResourceHandle);
    apply_legacy_default_ordering(&sv);
    unsigned char *payload = NULL;
    uint32_t len = 0;
    cudaError_t result = serialize_kernel_launch(func, gridDim, blockDim, args, sharedMem,
                                                 sv.stream_id, &payload, &len,0);
    if (result != cudaSuccess)
        return result;
    if (rpc(g_fd, OP_LAUNCH_GENERIC, payload, len, NULL, NULL) != 0)
        result = map_last_rpc_error(cudaErrorUnknown);
    free(payload);
    return record_error(result);
}

cudaError_t cudaPeekAtLastError(void)
{
    return g_last_error;
}

cudaError_t cudaGetLastError(void)
{
    cudaError_t error = g_last_error;
    g_last_error = cudaSuccess;
    return error;
}

const char *cudaGetErrorString(cudaError_t error)
{
    switch ((int)error) {
#define COREX_ERROR(value, name, description) case value: return description;
#include "corex_error_catalog.inc"
#undef COREX_ERROR
    default:
        return "internal error";
    }
}

static size_t corexRemoteDebugLiveTransfers_locked(void)
{
    return live_hidden_transfer_count();
}

static void corexRemoteRuntimeShutdown_locked(void)
{
    invalidate_client_graphs();
    if (g_lifecycle != COREX_RUNTIME_ACTIVE || g_fd < 0) {
        g_lifecycle = COREX_RUNTIME_DISCONNECTED;
        g_active_session_generation = 0;
        printf("M1_S2_RUNTIME_SHUTDOWN state=DISCONNECTED action=NOOP result=PASS\n");
        return;
    }

    uint64_t closing_generation = g_active_session_generation;
    g_lifecycle = COREX_RUNTIME_SHUTTING_DOWN;

    /*
     * Compiler registrations normally unregister before this atexit handler.
     * This explicit cleanup also makes a user-invoked RuntimeShutdown safe.
     */
    g7c_cleanup_registrations_before_runtime_shutdown();

    size_t live_before_close = live_hidden_transfer_count();
    if (live_before_close > 0) {
        fprintf(stderr,
                "G6C_SHUTDOWN live_hidden_transfers=%zu action=SERVER_SESSION_CLEANUP\n",
                live_before_close);
    }

    for (size_t i = 0; i < g_stream_handle_next; ++i) {
        free(g_stream_handles[i].frontier);
        g_stream_handles[i].frontier = NULL;
        g_stream_handles[i].live = 0;
        g_stream_handles[i].stream_id = 0;
    }
    for (size_t i = 0; i < g_event_handle_next; ++i) {
        free(g_event_handles[i].frontier);
        g_event_handles[i].frontier = NULL;
        g_event_handles[i].live = 0;
        g_event_handles[i].event_id = 0;
        g_event_handles[i].recorded = 0;
    }

    for (size_t i = 0; i < g_module_handle_next; ++i) {
        free(g_module_handles[i].library_image);
        g_module_handles[i].library_image=NULL;
        g_module_handles[i].library_image_size=0;
        g_module_handles[i].live = 0;
        g_module_handles[i].module_id = 0;
    }
    for (size_t i = 0; i < g_kernel_handle_next; ++i) {
        g_kernel_handles[i].live = 0;
        g_kernel_handles[i].kernel_id = 0;
        g_kernel_handles[i].module_id = 0;
    }

    if (g_fd >= 0) {
        (void)rpc(g_fd, OP_CLOSE, NULL, 0, NULL, NULL);
        close(g_fd);
        g_fd = -1;
    }

    /*
     * OP_CLOSE / socket close is the final server-side session-cleanup barrier.
     * Any registration that could not individually unload is now a local
     * tombstone so a later compiler dtor cannot chase a reset module handle.
     */
    g7c_finalize_registrations_after_session_close();

    /*
     * Keep the PROT_NONE arena and its cursor for the process lifetime.
     * Session shutdown tombstones mappings, but never permits an old fake VA
     * to become the address of an unrelated allocation in a later generation.
     * Exhaustion is therefore deliberate and reported as allocation failure.
     */
    free(g_default_frontier);
    g_default_frontier = NULL;
    g_default_next_transfer_seq = 0;

    memset(g_allocs, 0, sizeof(g_allocs));
    for (size_t i=0;i<corex_runtime_context_get()->pool_handle_next;++i)
        corex_runtime_context_get()->pool_handles[i].live=0;
    memset(g_hidden_transfers, 0, sizeof(g_hidden_transfers));
    g_transfer_submit_order = 0;

    g_active_session_generation = 0;
    g_lifecycle = COREX_RUNTIME_DISCONNECTED;
    g_hello_state = COREX_HELLO_UNDETERMINED;
    memset(&g_hello, 0, sizeof(g_hello));
    printf("M1_S2_RUNTIME_SHUTDOWN generation=%llu state=DISCONNECTED result=PASS\n",
           (unsigned long long)closing_generation);
}

/*
 * Public/shared entry boundaries.  The implementation bodies above use the
 * `_locked` convention and never acquire the RuntimeContext mutex themselves.
 * This keeps one non-recursive lock acquisition around each operation and the
 * complete RPC/local semantic transaction.
 */

int corexRemoteGetDeviceInfoInternal(
    uint32_t logical_device,
    CorexRemoteDeviceInfo *info_out)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    int result = corexRemoteGetDeviceInfoInternal_locked(
        logical_device,
        info_out);
    corex_runtime_context_unlock(context);
    return result;
}

int corexRemoteGetDeviceInfo(
    uint32_t logical_device,
    CorexRemoteDeviceInfo *info_out)
{
    return corexRemoteGetDeviceInfoInternal(logical_device, info_out);
}

cudaError_t cudaGetDeviceCount(int *count)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaGetDeviceCount_locked(count);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaGetDevice(int *device)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaGetDevice_locked(device);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaDriverGetVersion(int *version)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaDriverGetVersion_locked(version);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaRuntimeGetVersion(int *version)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaRuntimeGetVersion_locked(version);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaDeviceGetAttribute(int *value, cudaDeviceAttr attr, int device)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaDeviceGetAttribute_locked(value, attr, device);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaDeviceGetPCIBusId(char *pciBusId, int len, int device)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaDeviceGetPCIBusId_locked(pciBusId, len, device);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaDeviceGetByPCIBusId(int *device, const char *pciBusId)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaDeviceGetByPCIBusId_locked(device, pciBusId);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaGetDeviceFlags(unsigned int *flags)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaGetDeviceFlags_locked(flags);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaDeviceGetStreamPriorityRange(int *least_priority, int *greatest_priority)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaDeviceGetStreamPriorityRange_locked(least_priority, greatest_priority);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaDeviceGetLimit(size_t *value, cudaLimit limit)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaDeviceGetLimit_locked(value, limit);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaDeviceGetCacheConfig(cudaFuncCache *config)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaDeviceGetCacheConfig_locked(config);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaDeviceGetSharedMemConfig(cudaSharedMemConfig *config)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaDeviceGetSharedMemConfig_locked(config);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaFuncGetAttributes(cudaFuncAttributes *attr, const void *func)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaFuncGetAttributes_locked(attr, func);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaFuncSetAttribute(const void *func, cudaFuncAttribute attr, int value)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaFuncSetAttribute_locked(func, attr, value);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaFuncSetCacheConfig(const void *func, cudaFuncCache config)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaFuncSetCacheConfig_locked(func, config);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaOccupancyMaxActiveBlocksPerMultiprocessor(int *blocks, const void *func, int block_size, size_t dynamic_shared)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaOccupancy_locked(blocks, func, block_size, dynamic_shared);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaSetDevice(int device)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaSetDevice_locked(device);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaMalloc(void **devPtr, size_t size)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaMalloc_locked(devPtr, size);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaMallocPitch(void **devPtr, size_t *pitch, size_t width, size_t height)
{ CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);cudaError_t result=cudaMallocPitch_locked(devPtr,pitch,width,height);corex_runtime_context_unlock(context);return result; }

cudaError_t cudaMalloc3D(cudaPitchedPtr *pitchedDevPtr,cudaExtent extent)
{ CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);cudaError_t result=cudaMalloc3D_locked(pitchedDevPtr,extent);corex_runtime_context_unlock(context);return result; }

cudaError_t cudaFree(void *devPtr)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaFree_locked(devPtr);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaIpcGetMemHandle(cudaIpcMemHandle_t *handle, void *devPtr)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaSuccess;
    if (!handle || !devPtr) {
        result = cudaErrorInvalidValue;
    } else if ((result = ensure_runtime()) == cudaSuccess) {
        VirtualAllocation *allocation = find_exact_live_base(devPtr);
        if (!allocation || allocation->ipc_imported || allocation->parent_module_id ||
            allocation->graph_id) {
            result = cudaErrorInvalidDevicePointer;
        } else {
            CorexGeneratedcudaIpcGetMemHandleRequest request = {
                .allocation = allocation->allocation_id,
            };
            CorexGeneratedcudaIpcGetMemHandleResponse response = {0};
            if (corex_generated_call_cudaIpcGetMemHandle(generated_rpc_call, &request, &response))
                result = map_last_rpc_error(cudaErrorInvalidDevicePointer);
            else if (response.handle_length != sizeof(*handle))
                result = cudaErrorUnknown;
            else
                memcpy(handle, response.handle, sizeof(*handle));
        }
    }
    corex_runtime_context_unlock(context);
    return record_error(result);
}

cudaError_t cudaIpcOpenMemHandle(void **devPtr, cudaIpcMemHandle_t handle, unsigned int flags)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaSuccess;
    if (!devPtr || flags != cudaIpcMemLazyEnablePeerAccess) {
        result = cudaErrorInvalidValue;
    } else {
        *devPtr = NULL;
        result = ensure_runtime();
        if (result == cudaSuccess && capture_active_locked())
            result = cudaErrorStreamCaptureUnsupported;
        if (result == cudaSuccess) {
            for (size_t i = 0; i < G6A_MAX_ALLOCS; ++i) {
                VirtualAllocation *existing = &g_allocs[i];
                if (existing->live && existing->ipc_imported &&
                    memcmp(existing->ipc_handle, &handle, sizeof(handle)) == 0) {
                    if (existing->ipc_open_references == UINT32_MAX)
                        result = cudaErrorUnknown;
                    else {
                        ++existing->ipc_open_references;
                        *devPtr = (void *)existing->virtual_base;
                    }
                    break;
                }
            }
        }
        if (result == cudaSuccess && !*devPtr) {
            CorexGeneratedcudaIpcOpenMemHandleRequest request = {
                .handle_length = sizeof(handle),
                .flags = flags,
            };
            memcpy(request.handle, &handle, sizeof(handle));
            CorexGeneratedcudaIpcOpenMemHandleResponse response;
            if (corex_generated_call_cudaIpcOpenMemHandle(generated_rpc_call, &request, &response)) {
                result = map_last_rpc_error(cudaErrorInvalidResourceHandle);
            } else if (!response.allocation || !response.bytes || response.bytes > SIZE_MAX) {
                result = cudaErrorUnknown;
            } else {
                VirtualAllocation *slot = NULL;
                size_t span = 0;
                result = prepare_linear_identity((size_t)response.bytes, &slot, &span);
                if (result == cudaSuccess)
                    result = commit_linear_identity(slot, (size_t)response.bytes,
                                                    response.allocation, span, devPtr);
                if (result == cudaSuccess)
                    slot->ipc_imported = 1;
                if (result == cudaSuccess) {
                    slot->ipc_open_references = 1;
                    memcpy(slot->ipc_handle, &handle, sizeof(handle));
                }
                else {
                    CorexGeneratedcudaIpcCloseMemHandleRequest close_request = {
                        .allocation = response.allocation,
                    };
                    CorexGeneratedcudaIpcCloseMemHandleResponse close_response;
                    (void)corex_generated_call_cudaIpcCloseMemHandle(
                        generated_rpc_call, &close_request, &close_response);
                }
            }
        }
    }
    corex_runtime_context_unlock(context);
    return record_error(result);
}

cudaError_t cudaIpcCloseMemHandle(void *devPtr)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = devPtr ? ensure_runtime() : cudaErrorInvalidValue;
    VirtualAllocation *allocation = result == cudaSuccess ? find_exact_live_base(devPtr) : NULL;
    if (result == cudaSuccess && (!allocation || !allocation->ipc_imported))
        result = cudaErrorInvalidValue;
    if (result == cudaSuccess && allocation->ipc_open_references > 1) {
        --allocation->ipc_open_references;
    } else if (result == cudaSuccess) {
        result = drain_allocation_transfers_blocking(allocation->allocation_id);
        if (result == cudaSuccess) {
            CorexGeneratedcudaIpcCloseMemHandleRequest request = {
                .allocation = allocation->allocation_id,
            };
            CorexGeneratedcudaIpcCloseMemHandleResponse response;
            if (corex_generated_call_cudaIpcCloseMemHandle(generated_rpc_call, &request, &response))
                result = map_last_rpc_error(cudaErrorUnknown);
            else {
                allocation->live = 0;
                allocation->allocation_id = 0;
            }
        }
    }
    corex_runtime_context_unlock(context);
    return record_error(result);
}

cudaError_t cudaMemcpy(
    void *dst,
    const void *src,
    size_t count,
    cudaMemcpyKind kind)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaMemcpy_locked(dst, src, count, kind);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaMemcpyAsync(
    void *dst,
    const void *src,
    size_t count,
    cudaMemcpyKind kind,
    cudaStream_t stream)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaMemcpyAsync_locked(
        dst,
        src,
        count,
        kind,
        stream);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaMemcpy2D(void *dst,size_t dpitch,const void *src,size_t spitch,size_t width,size_t height,cudaMemcpyKind kind)
{ CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);cudaError_t result=cudaMemcpy2D_locked(dst,dpitch,src,spitch,width,height,kind);corex_runtime_context_unlock(context);return result; }

cudaError_t cudaMemcpy2DAsync(void *dst,size_t dpitch,const void *src,size_t spitch,size_t width,size_t height,cudaMemcpyKind kind,cudaStream_t stream)
{ CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);cudaError_t result=cudaMemcpy2DAsync_locked(dst,dpitch,src,spitch,width,height,kind,stream);corex_runtime_context_unlock(context);return result; }

cudaError_t cudaMemcpy3D(const cudaMemcpy3DParms *p)
{ CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);cudaError_t result=cudaMemcpy3D_locked(p,NULL,0);corex_runtime_context_unlock(context);return result; }

cudaError_t cudaMemcpy3DAsync(const cudaMemcpy3DParms *p,cudaStream_t stream)
{ CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);cudaError_t result=cudaMemcpy3D_locked(p,stream,1);corex_runtime_context_unlock(context);return result; }

cudaError_t cudaMemset(void *devPtr, int value, size_t count)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaMemset_locked(devPtr, value, count);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaMemsetAsync(
    void *devPtr, int value, size_t count, cudaStream_t stream)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaMemsetAsync_locked(devPtr, value, count, stream);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaMemset2D(void *devPtr,size_t pitch,int value,size_t width,size_t height)
{ CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);cudaError_t result=cudaMemset2D_locked(devPtr,pitch,value,width,height);corex_runtime_context_unlock(context);return result; }

cudaError_t cudaMemset2DAsync(void *devPtr,size_t pitch,int value,size_t width,size_t height,cudaStream_t stream)
{ CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);cudaError_t result=cudaMemset2DAsync_locked(devPtr,pitch,value,width,height,stream);corex_runtime_context_unlock(context);return result; }

cudaError_t corexRemoteMemsetElements(void *devPtr, unsigned int element_size,
                                      unsigned int value, size_t count,
                                      cudaStream_t stream, int async)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaMemsetElements_locked(
        devPtr, element_size, value, count, stream, async != 0);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t corexRemoteMemset2DElements(void *devPtr, size_t pitch,
                                        unsigned int element_size,
                                        unsigned int value, size_t width,
                                        size_t height, cudaStream_t stream,
                                        int async)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaMemset2DElements_locked(
        devPtr, pitch, element_size, value, width, height, stream, async != 0);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaDeviceSynchronize(void)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaDeviceSynchronize_locked();
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaStreamCreate(cudaStream_t *pStream)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaStreamCreate_locked(pStream);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaStreamCreateWithFlags(cudaStream_t *pStream, unsigned int flags)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaStreamCreateWithFlags_locked(pStream, flags);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaStreamCreateWithPriority(cudaStream_t *pStream, unsigned int flags, int priority)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaStreamCreateWithPriority_locked(pStream, flags, priority);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaStreamGetFlags(cudaStream_t stream, unsigned int *flags)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaStreamGetFlags_locked(stream, flags);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaStreamGetPriority(cudaStream_t stream, int *priority)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaStreamGetPriority_locked(stream, priority);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t corexRemoteStreamSetDriverContext(cudaStream_t stream, void *owner)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    struct corexCudaStreamHandle *handle = resolve_stream_handle(stream);
    if (!handle) {
        corex_runtime_context_unlock(context);
        return cudaErrorInvalidResourceHandle;
    }
    handle->driver_context = owner;
    corex_runtime_context_unlock(context);
    return cudaSuccess;
}

cudaError_t corexRemoteStreamGetDriverContext(cudaStream_t stream, void **owner)
{
    if (!owner)
        return cudaErrorInvalidValue;
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    struct corexCudaStreamHandle *handle = resolve_stream_handle(stream);
    if (!handle) {
        corex_runtime_context_unlock(context);
        return cudaErrorInvalidResourceHandle;
    }
    *owner = handle->driver_context;
    corex_runtime_context_unlock(context);
    return cudaSuccess;
}

cudaError_t cudaStreamDestroy(cudaStream_t stream)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaStreamDestroy_locked(stream);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaStreamSynchronize(cudaStream_t stream)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaStreamSynchronize_locked(stream);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaStreamQuery(cudaStream_t stream)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaStreamQuery_locked(stream);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaEventCreate(cudaEvent_t *event)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaEventCreate_locked(event);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaEventCreateWithFlags(cudaEvent_t *event, unsigned int flags)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaEventCreateWithFlags_locked(event, flags);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaEventDestroy(cudaEvent_t event)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaEventDestroy_locked(event);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaEventRecord(cudaEvent_t event, cudaStream_t stream)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaEventRecord_locked(event, stream);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaEventSynchronize(cudaEvent_t event)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaEventSynchronize_locked(event);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaEventQuery(cudaEvent_t event)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaEventQuery_locked(event);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaEventElapsedTime(float *ms, cudaEvent_t start, cudaEvent_t end)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaEventElapsedTime_locked(ms, start, end);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaStreamWaitEvent(
    cudaStream_t stream,
    cudaEvent_t event,
    unsigned int flags)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaStreamWaitEvent_locked(
        stream,
        event,
        flags);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t corexRemoteModuleLoad(
    const char *cubin_path,
    corexRemoteModule_t *module_out)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = corexRemoteModuleLoad_locked(cubin_path, module_out);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t corexRemoteModuleLoadData(
    const void *image,
    corexRemoteModule_t *module_out)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    if (!image || !module_out) {
        corex_runtime_context_unlock(context);
        return cudaErrorInvalidValue;
    }

    const unsigned char *normalized = NULL;
    size_t image_size = 0;
    if (corex_library_image(image, 64u * 1024u * 1024u,
                            &normalized, &image_size) != 0) {
        corex_runtime_context_unlock(context);
        return cudaErrorInvalidValue;
    }
    cudaError_t result = module_load_bytes_after_runtime(
        "driver-module.cubin", normalized, image_size, module_out);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t corexRemoteModuleUnload(corexRemoteModule_t module)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = corexRemoteModuleUnload_locked(module);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t corexRemoteRegisterKernel(
    corexRemoteModule_t module,
    const char *kernel_name,
    const corexRemoteKernelArgDesc *args,
    size_t argc,
    const void **func_out)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = corexRemoteRegisterKernel_locked(
        module,
        kernel_name,
        args,
        argc,
        func_out);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t corexRemoteModuleGetGlobal(
    corexRemoteModule_t module,
    const char *name,
    void **device_pointer,
    size_t *bytes)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    if (!device_pointer || !bytes || !name || !*name) {
        corex_runtime_context_unlock(context);
        return cudaErrorInvalidValue;
    }
    *device_pointer = NULL;
    *bytes = 0;
    cudaError_t init = ensure_runtime();
    struct corexRemoteModuleHandle *mh = resolve_module_handle(module);
    if (init != cudaSuccess || !mh) {
        corex_runtime_context_unlock(context);
        return init != cudaSuccess ? init : cudaErrorInvalidResourceHandle;
    }
    size_t name_length = strlen(name);
    if (name_length > COREX_GENERATED_CUDAGETSYMBOLADDRESS_REQUEST_NAME_MAX_BYTES) {
        corex_runtime_context_unlock(context);
        return cudaErrorInvalidValue;
    }
    CorexGeneratedcudaGetSymbolAddressRequest request = {
        .module = mh->module_id,
        .name_length = (uint32_t)name_length,
    };
    memcpy(request.name, name, name_length + 1);
    CorexGeneratedcudaGetSymbolAddressResponse response;
    if (corex_generated_call_cudaGetSymbolAddress(generated_rpc_call,
                                                  &request, &response) != 0) {
        corex_runtime_context_unlock(context);
        return map_last_rpc_error(cudaErrorInvalidSymbol);
    }
    if (!response.allocation || !response.bytes || g_va_next > G6A_VA_ARENA_BYTES) {
        corex_runtime_context_unlock(context);
        return cudaErrorInvalidSymbol;
    }
    for (size_t i = 0; i < G6A_MAX_ALLOCS; ++i) {
        VirtualAllocation *existing = &g_allocs[i];
        if (existing->live && existing->session_generation == g_active_session_generation &&
            existing->parent_module_id == mh->module_id &&
            existing->allocation_id == response.allocation) {
            *device_pointer = (void *)existing->virtual_base;
            *bytes = existing->size;
            corex_runtime_context_unlock(context);
            return cudaSuccess;
        }
    }
    VirtualAllocation *slot = find_free_slot();
    size_t aligned = 0;
    if (!slot || align_up_size((size_t)response.bytes, (size_t)G6A_VA_ALIGNMENT, &aligned) != 0 ||
        aligned > SIZE_MAX - (size_t)G6A_VA_GUARD_BYTES ||
        aligned + (size_t)G6A_VA_GUARD_BYTES > G6A_VA_ARENA_BYTES - g_va_next) {
        corex_runtime_context_unlock(context);
        return cudaErrorMemoryAllocation;
    }
    memset(slot, 0, sizeof(*slot));
    slot->live = 1;
    slot->session_generation = g_active_session_generation;
    slot->virtual_base = (uintptr_t)(g_va_arena + g_va_next);
    slot->size = (size_t)response.bytes;
    slot->allocation_id = response.allocation;
    slot->parent_module_id = mh->module_id;
    slot->layout_kind = COREX_LAYOUT_LINEAR;
    slot->logical_width_bytes = slot->size;
    slot->logical_height = slot->logical_depth = 1;
    slot->pitch = slot->slice_pitch = slot->size;
    g_va_next += aligned + (size_t)G6A_VA_GUARD_BYTES;
    *device_pointer = (void *)slot->virtual_base;
    *bytes = slot->size;
    corex_runtime_context_unlock(context);
    return cudaSuccess;
}

void **__cudaRegisterFatBinary(void *fatCubin)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    void **result = __cudaRegisterFatBinary_locked(fatCubin);
    corex_runtime_context_unlock(context);
    return result;
}

void __cudaRegisterVar(void **handle, char *host_var, char *device_address,
                       const char *device_name, int ext, size_t size, int constant, int global)
{
    (void)device_address; (void)ext; (void)constant; (void)global;
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    __cudaRegisterVar_locked(handle, host_var, device_name, size);
    corex_runtime_context_unlock(context);
}

static cudaError_t symbol_address_locked(const void *symbol, size_t count, size_t offset, void **address)
{
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess) G6E_RETURN(init);
    VirtualAllocation *allocation = find_registered_symbol(symbol);
    if (!allocation) G6E_RETURN(cudaErrorInvalidSymbol);
    if (offset > allocation->size || count > allocation->size - offset)
        G6E_RETURN(cudaErrorInvalidValue);
    *address = (void *)(allocation->virtual_base + offset);
    return cudaSuccess;
}

cudaError_t cudaGetSymbolAddress(void **pointer, const void *symbol)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = pointer ? symbol_address_locked(symbol, 0, 0, pointer) : record_error(cudaErrorInvalidValue);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaGetSymbolSize(size_t *size, const void *symbol)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    void *address = NULL;
    cudaError_t result = size ? symbol_address_locked(symbol, 0, 0, &address) : record_error(cudaErrorInvalidValue);
    if (result == cudaSuccess) *size = find_registered_symbol(symbol)->size;
    corex_runtime_context_unlock(context);
    return result;
}

static cudaError_t symbol_copy_locked(const void *symbol, void *other, size_t count,
                                     size_t offset, cudaMemcpyKind kind, cudaStream_t stream,
                                     int to_symbol, int async)
{
    void *address = NULL;
    cudaError_t result = symbol_address_locked(symbol, count, offset, &address);
    if (result != cudaSuccess) return result;
    if (kind != cudaMemcpyDefault && kind != cudaMemcpyDeviceToDevice &&
        kind != (to_symbol ? cudaMemcpyHostToDevice : cudaMemcpyDeviceToHost))
        G6E_RETURN(cudaErrorInvalidMemcpyDirection);
    void *dst = to_symbol ? address : other;
    const void *src = to_symbol ? other : address;
    return async ? cudaMemcpyAsync_locked(dst, src, count, kind, stream) :
                   cudaMemcpy_locked(dst, src, count, kind);
}

cudaError_t cudaMemcpyToSymbol(const void *symbol, const void *src, size_t count, size_t offset, cudaMemcpyKind kind)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = symbol_copy_locked(symbol, (void *)src, count, offset, kind, NULL, 1, 0);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaMemcpyFromSymbol(void *dst, const void *symbol, size_t count, size_t offset, cudaMemcpyKind kind)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = symbol_copy_locked(symbol, dst, count, offset, kind, NULL, 0, 0);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaMemcpyToSymbolAsync(const void *symbol, const void *src, size_t count, size_t offset, cudaMemcpyKind kind, cudaStream_t stream)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = symbol_copy_locked(symbol, (void *)src, count, offset, kind, stream, 1, 1);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaMemcpyFromSymbolAsync(void *dst, const void *symbol, size_t count, size_t offset, cudaMemcpyKind kind, cudaStream_t stream)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = symbol_copy_locked(symbol, dst, count, offset, kind, stream, 0, 1);
    corex_runtime_context_unlock(context);
    return result;
}

void __cudaRegisterFunction(
    void **fatCubinHandle,
    const char *hostFun,
    char *deviceFun,
    const char *deviceName,
    int thread_limit,
    void *tid,
    void *bid,
    void *bDim,
    void *gDim,
    int *wSize)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    __cudaRegisterFunction_locked(
        fatCubinHandle,
        hostFun,
        deviceFun,
        deviceName,
        thread_limit,
        tid,
        bid,
        bDim,
        gDim,
        wSize);
    corex_runtime_context_unlock(context);
}

void __cudaRegisterFatBinaryEnd(void **fatCubinHandle)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    __cudaRegisterFatBinaryEnd_locked(fatCubinHandle);
    corex_runtime_context_unlock(context);
}

void __cudaUnregisterFatBinary(void **fatCubinHandle)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    __cudaUnregisterFatBinary_locked(fatCubinHandle);
    corex_runtime_context_unlock(context);
}

cudaError_t cudaLaunchKernel(
    const void *func,
    dim3 gridDim,
    dim3 blockDim,
    void **args,
    size_t sharedMem,
    cudaStream_t stream)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaLaunchKernel_locked(
        func,
        gridDim,
        blockDim,
        args,
        sharedMem,
        stream);
    corex_runtime_context_unlock(context);
    return result;
}

size_t corexRemoteDebugLiveTransfers(void)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    size_t result = corexRemoteDebugLiveTransfers_locked();
    corex_runtime_context_unlock(context);
    return result;
}

void corexRemoteRuntimeShutdown(void)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    corexRemoteRuntimeShutdown_locked();
    corex_runtime_context_unlock(context);
}

static cudaError_t cudaDeviceSetLimit_locked(cudaLimit limit, size_t value)
{
    if ((int)limit < 0 || (int)limit > 6) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess) G6E_RETURN(init);
    CorexGeneratedcudaDeviceSetLimitRequest request = { .limit = (int)limit, .value = value };
    CorexGeneratedcudaDeviceSetLimitResponse response = {0};
    if (corex_generated_call_cudaDeviceSetLimit(generated_rpc_call, &request, &response) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorNotSupported));
    return cudaSuccess;
}

cudaError_t cudaDeviceSetLimit(cudaLimit limit, size_t value)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaDeviceSetLimit_locked(limit, value);
    corex_runtime_context_unlock(context);
    return result;
}

static cudaError_t cudaDeviceSetCacheConfig_locked(cudaFuncCache config)
{
    if ((int)config < 0 || (int)config > 3) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess) G6E_RETURN(init);
    CorexGeneratedcudaDeviceSetCacheConfigRequest request = { .config = (int)config };
    CorexGeneratedcudaDeviceSetCacheConfigResponse response = {0};
    if (corex_generated_call_cudaDeviceSetCacheConfig(generated_rpc_call, &request, &response) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorNotSupported));
    return cudaSuccess;
}

cudaError_t cudaDeviceSetCacheConfig(cudaFuncCache config)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaDeviceSetCacheConfig_locked(config);
    corex_runtime_context_unlock(context);
    return result;
}

static cudaError_t cudaDeviceSetSharedMemConfig_locked(cudaSharedMemConfig config)
{
    if ((int)config < 0 || (int)config > 2) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess) G6E_RETURN(init);
    CorexGeneratedcudaDeviceSetSharedMemConfigRequest request = { .config = (int)config };
    CorexGeneratedcudaDeviceSetSharedMemConfigResponse response = {0};
    if (corex_generated_call_cudaDeviceSetSharedMemConfig(generated_rpc_call, &request, &response) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorNotSupported));
    return cudaSuccess;
}

cudaError_t cudaDeviceSetSharedMemConfig(cudaSharedMemConfig config)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaDeviceSetSharedMemConfig_locked(config);
    corex_runtime_context_unlock(context);
    return result;
}

static cudaError_t cudaStreamCopyAttributes_locked(cudaStream_t dst, cudaStream_t src)
{
    cudaError_t init = ensure_runtime();
    if (init != cudaSuccess) G6E_RETURN(init);
    struct corexCudaStreamHandle *d = dst ? resolve_stream_handle(dst) : NULL;
    struct corexCudaStreamHandle *s = src ? resolve_stream_handle(src) : NULL;
    if ((dst && !d) || (src && !s)) G6E_RETURN(cudaErrorInvalidResourceHandle);
    CorexGeneratedcudaStreamCopyAttributesRequest request = {
        .dst = d ? d->stream_id : 0, .src = s ? s->stream_id : 0
    };
    CorexGeneratedcudaStreamCopyAttributesResponse response = {0};
    if (corex_generated_call_cudaStreamCopyAttributes(generated_rpc_call, &request, &response) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorNotSupported));
    return cudaSuccess;
}

cudaError_t cudaStreamCopyAttributes(cudaStream_t dst, cudaStream_t src)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaStreamCopyAttributes_locked(dst, src);
    corex_runtime_context_unlock(context);
    return result;
}

static HostAllocation *find_host_allocation(const void *ptr, int exact)
{
    uintptr_t address = (uintptr_t)ptr;
    HostAllocation *allocs = corex_runtime_context_get()->host_allocs;
    for (size_t i = 0; i < G6A_MAX_ALLOCS; ++i) {
        HostAllocation *a = &allocs[i];
        if (a->base && address >= (uintptr_t)a->base &&
            address - (uintptr_t)a->base < a->size &&
            (!exact || ptr == a->base)) return a;
    }
    return NULL;
}

static HostAllocation *host_slot(void)
{
    HostAllocation *allocs = corex_runtime_context_get()->host_allocs;
    for (size_t i = 0; i < G6A_MAX_ALLOCS; ++i)
        if (!allocs[i].base) return &allocs[i];
    return NULL;
}

static cudaError_t cudaHostAlloc_locked(void **ptr, size_t size, unsigned int flags)
{
    if (!ptr || (flags & ~7u)) G6E_RETURN(cudaErrorInvalidValue);
    *ptr = NULL;
    /* GPU mapping and write-combined cache policy cannot be provided by
     * client page locking. Never silently replace them with cached pages. */
    if (flags & 6u) G6E_RETURN(cudaErrorNotSupported);
    if (!size) return cudaSuccess;
    HostAllocation *a = host_slot();
    if (!a) G6E_RETURN(cudaErrorMemoryAllocation);
    void *base = mmap(NULL, size, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) G6E_RETURN(cudaErrorMemoryAllocation);
    if (mlock(base, size) != 0) {
        munmap(base, size);
        G6E_RETURN(cudaErrorMemoryAllocation);
    }
    *a = (HostAllocation){base, size, size, flags, 1, 0};
    *ptr = base;
    return cudaSuccess;
}

static cudaError_t cudaHostRegister_locked(void *ptr, size_t size, unsigned int flags)
{
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    if (!ptr || !size || (flags & ~15u) || !page ||
        size > SIZE_MAX - (page - 1) ||
        (uintptr_t)ptr > UINTPTR_MAX - size || pointer_in_remote_arena(ptr))
        G6E_RETURN(cudaErrorInvalidValue);
    if (flags & ~1u) G6E_RETURN(cudaErrorNotSupported);
    uintptr_t start = (uintptr_t)ptr;
    uintptr_t lock_start = start / page * page;
    size_t offset = start - lock_start;
    if (size > SIZE_MAX - offset - (page - 1)) G6E_RETURN(cudaErrorInvalidValue);
    size_t locked = (size + offset + page - 1) / page * page;
    if (lock_start > UINTPTR_MAX - locked) G6E_RETURN(cudaErrorInvalidValue);
    HostAllocation *allocs = corex_runtime_context_get()->host_allocs;
    for (size_t i = 0; i < G6A_MAX_ALLOCS; ++i) {
        HostAllocation *a = &allocs[i];
        if (a->base) {
            uintptr_t base = (uintptr_t)a->base;
            /* Owned mappings cover their whole page even when the requested
             * size is smaller; free must not unmap a second registration. */
            size_t span = a->owned ? (a->size + page - 1) / page * page : a->size;
            if (start < base + span && base < start + size)
                G6E_RETURN(cudaErrorHostMemoryAlreadyRegistered);
        }
    }
    HostAllocation *a = host_slot();
    if (!a) G6E_RETURN(cudaErrorMemoryAllocation);
    if (mlock((void *)lock_start, locked) != 0) G6E_RETURN(cudaErrorMemoryAllocation);
    *a = (HostAllocation){ptr, size, locked, flags, 0, 0};
    return cudaSuccess;
}

static cudaError_t release_host_locked(void *ptr, int owned)
{
    if (owned && !ptr) return cudaSuccess;
    HostAllocation *a = find_host_allocation(ptr, 1);
    if (!a || a->owned != owned)
        G6E_RETURN(owned ? cudaErrorInvalidValue : cudaErrorHostMemoryNotRegistered);
    /* Pending D2H destinations must be scattered before the application
     * releases their storage. Reuse the existing retirement machinery. */
    if (live_hidden_transfer_count()) {
        cudaError_t result = cudaDeviceSynchronize_locked();
        if (result != cudaSuccess) return result;
    }
    /* mlock is page-granular and does not count registrations. Disjoint
     * byte ranges may share a page; unlock only pages with no remaining
     * owner in the existing host registry. */
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    uintptr_t cursor = (uintptr_t)a->base / page * page;
    uintptr_t end = cursor + (a->locked_size + page - 1) / page * page;
    HostAllocation *allocs = corex_runtime_context_get()->host_allocs;
    while (cursor < end) {
        uintptr_t covered_end = cursor, next = end;
        for (size_t i = 0; i < G6A_MAX_ALLOCS; ++i) {
            HostAllocation *other = &allocs[i];
            if (other == a || !other->base) continue;
            uintptr_t first = (uintptr_t)other->base / page * page;
            uintptr_t last = first + (other->locked_size + page - 1) / page * page;
            if (first <= cursor && last > covered_end) covered_end = last;
            if (first > cursor && first < next) next = first;
        }
        if (covered_end > cursor) {
            cursor = covered_end < end ? covered_end : end;
        } else {
            if (munlock((void *)cursor, next - cursor) != 0) G6E_RETURN(cudaErrorUnknown);
            cursor = next;
        }
    }
    if (owned && munmap(a->base, a->size) != 0) G6E_RETURN(cudaErrorUnknown);
    memset(a, 0, sizeof(*a));
    return cudaSuccess;
}

static cudaError_t cudaHostGetFlags_locked(unsigned int *flags, void *ptr)
{
    if (!flags) G6E_RETURN(cudaErrorInvalidValue);
    HostAllocation *a = find_host_allocation(ptr, 0);
    if (!a) G6E_RETURN(cudaErrorInvalidValue);
    *flags = a->flags;
    return cudaSuccess;
}

static cudaError_t cudaHostGetDevicePointer_locked(void **device, void *host, unsigned int flags)
{
    if (!device || !host || flags) G6E_RETURN(cudaErrorInvalidValue);
    *device = NULL;
    if (!find_host_allocation(host, 0)) G6E_RETURN(cudaErrorInvalidValue);
    G6E_RETURN(cudaErrorNotSupported);
}

static cudaError_t cudaPointerGetAttributes_locked(cudaPointerAttributes *attributes, const void *ptr)
{
    if (!attributes || !ptr) G6E_RETURN(cudaErrorInvalidValue);
    cudaPointerAttributes result = {0};
    result.device = 0;
    if (pointer_in_remote_arena(ptr)) {
        ResolvedRemotePtr resolved;
        if (resolve_remote_ptr(ptr, 1, &resolved) != RESOLVE_OK)
            G6E_RETURN(cudaErrorInvalidValue);
        result.memoryType = result.type = cudaMemoryTypeDevice;
        result.devicePointer = (void *)ptr;
    } else if (find_host_allocation(ptr, 0)) {
        result.memoryType = result.type = cudaMemoryTypeHost;
        result.hostPointer = (void *)ptr;
    } else {
        result.memoryType = result.type = cudaMemoryTypeUnregistered;
        result.device = -1;
        result.hostPointer = (void *)ptr;
    }
    *attributes = result;
    return cudaSuccess;
}

const char *cudaGetErrorName(cudaError_t error)
{
    switch ((int)error) {
#define COREX_ERROR(value, name, description) case value: return name;
#include "corex_error_catalog.inc"
#undef COREX_ERROR
    default: return "unrecognized error code";
    }
}

cudaError_t cudaHostAlloc(void **ptr, size_t size, unsigned int flags)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaHostAlloc_locked(ptr, size, flags);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaMallocHost(void **ptr, size_t size)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaHostAlloc_locked(ptr, size, 0);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaFreeHost(void *ptr)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = release_host_locked(ptr, 1);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaHostRegister(void *ptr, size_t size, unsigned int flags)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaHostRegister_locked(ptr, size, flags);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaHostUnregister(void *ptr)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = release_host_locked(ptr, 0);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaHostGetFlags(unsigned int *flags, void *ptr)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaHostGetFlags_locked(flags, ptr);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaHostGetDevicePointer(void **device, void *host, unsigned int flags)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaHostGetDevicePointer_locked(device, host, flags);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaPointerGetAttributes(cudaPointerAttributes *attributes, const void *ptr)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaPointerGetAttributes_locked(attributes, ptr);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t corexRemotePointerGetRange(const void *ptr, void **base, size_t *bytes)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    if (!ptr || !base || !bytes) {
        corex_runtime_context_unlock(context);
        return cudaErrorInvalidValue;
    }
    ResolvedRemotePtr resolved;
    if (resolve_remote_ptr(ptr, 1, &resolved) != RESOLVE_OK) {
        corex_runtime_context_unlock(context);
        return cudaErrorInvalidDevicePointer;
    }
    VirtualAllocation *allocation = NULL;
    for (size_t i = 0; i < G6A_MAX_ALLOCS; ++i) {
        if (g_allocs[i].live && g_allocs[i].session_generation == g_active_session_generation &&
            g_allocs[i].allocation_id == resolved.allocation_id) {
            allocation = &g_allocs[i];
            break;
        }
    }
    if (!allocation) {
        corex_runtime_context_unlock(context);
        return cudaErrorInvalidDevicePointer;
    }
    *base = (void *)allocation->virtual_base;
    *bytes = allocation->size;
    corex_runtime_context_unlock(context);
    return cudaSuccess;
}

cudaError_t corexRemotePointerSetSyncMemops(const void *ptr, unsigned int value)
{
    if (!ptr || value > 1)
        return cudaErrorInvalidValue;
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    if (pointer_in_remote_arena(ptr)) {
        ResolvedRemotePtr resolved;
        if (resolve_remote_ptr(ptr, 1, &resolved) != RESOLVE_OK) {
            corex_runtime_context_unlock(context);
            return cudaErrorInvalidDevicePointer;
        }
        for (size_t i = 0; i < G6A_MAX_ALLOCS; ++i) {
            VirtualAllocation *allocation = &g_allocs[i];
            if (allocation->live &&
                allocation->session_generation == g_active_session_generation &&
                allocation->allocation_id == resolved.allocation_id) {
                allocation->sync_memops = value;
                corex_runtime_context_unlock(context);
                return cudaSuccess;
            }
        }
        corex_runtime_context_unlock(context);
        return cudaErrorInvalidDevicePointer;
    }
    HostAllocation *allocation = find_host_allocation(ptr, 0);
    if (!allocation) {
        corex_runtime_context_unlock(context);
        return cudaErrorInvalidValue;
    }
    allocation->sync_memops = value;
    corex_runtime_context_unlock(context);
    return cudaSuccess;
}

cudaError_t corexRemotePointerGetSyncMemops(const void *ptr, unsigned int *value)
{
    if (!ptr || !value)
        return cudaErrorInvalidValue;
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    if (pointer_in_remote_arena(ptr)) {
        ResolvedRemotePtr resolved;
        if (resolve_remote_ptr(ptr, 1, &resolved) != RESOLVE_OK) {
            corex_runtime_context_unlock(context);
            return cudaErrorInvalidDevicePointer;
        }
        for (size_t i = 0; i < G6A_MAX_ALLOCS; ++i) {
            VirtualAllocation *allocation = &g_allocs[i];
            if (allocation->live &&
                allocation->session_generation == g_active_session_generation &&
                allocation->allocation_id == resolved.allocation_id) {
                *value = allocation->sync_memops;
                corex_runtime_context_unlock(context);
                return cudaSuccess;
            }
        }
        corex_runtime_context_unlock(context);
        return cudaErrorInvalidDevicePointer;
    }
    HostAllocation *allocation = find_host_allocation(ptr, 0);
    if (!allocation) {
        corex_runtime_context_unlock(context);
        return cudaErrorInvalidValue;
    }
    *value = allocation->sync_memops;
    corex_runtime_context_unlock(context);
    return cudaSuccess;
}

static cudaError_t cudaStreamGetAttribute_locked(cudaStream_t stream, cudaStreamAttrID attr,
                                                cudaStreamAttrValue *value)
{
    if (!value || ((int)attr != 1 && (int)attr != 3)) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    struct corexCudaStreamHandle *handle = stream ? resolve_stream_handle(stream) : NULL;
    if (stream && !handle) G6E_RETURN(cudaErrorInvalidResourceHandle);
    CorexGeneratedcudaStreamGetAttributeRequest request = {
        .stream = handle ? handle->stream_id : 0, .attribute = (int)attr
    };
    CorexGeneratedcudaStreamGetAttributeResponse response;
    if (corex_generated_call_cudaStreamGetAttribute(generated_rpc_call, &request, &response) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorNotSupported));
    cudaStreamAttrValue result = {0};
    if ((int)attr == 1) {
        if (response.allocation) {
            VirtualAllocation *found = NULL;
            for (size_t i = 0; i < G6A_MAX_ALLOCS; ++i) {
                VirtualAllocation *a = &g_allocs[i];
                if (a->live && a->session_generation == g_active_session_generation &&
                    a->allocation_id == response.allocation) { found = a; break; }
            }
            if (!found || response.offset > found->size || response.bytes > found->size - response.offset)
                G6E_RETURN(cudaErrorUnknown);
            result.accessPolicyWindow.base_ptr = (void *)(found->virtual_base + response.offset);
        } else if (response.offset || response.bytes) G6E_RETURN(cudaErrorUnknown);
        result.accessPolicyWindow.num_bytes = (size_t)response.bytes;
        memcpy(&result.accessPolicyWindow.hitRatio, &response.hit_ratio_bits, sizeof(float));
        result.accessPolicyWindow.hitProp = (cudaAccessProperty)response.hit_property;
        result.accessPolicyWindow.missProp = (cudaAccessProperty)response.miss_property;
    } else result.syncPolicy = response.sync_policy;
    *value = result;
    return cudaSuccess;
}

static cudaError_t cudaStreamSetAttribute_locked(cudaStream_t stream, cudaStreamAttrID attr,
                                                const cudaStreamAttrValue *value)
{
    if (!value || ((int)attr != 1 && (int)attr != 3)) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init = ensure_runtime(); if (init != cudaSuccess) G6E_RETURN(init);
    struct corexCudaStreamHandle *handle = stream ? resolve_stream_handle(stream) : NULL;
    if (stream && !handle) G6E_RETURN(cudaErrorInvalidResourceHandle);
    CorexGeneratedcudaStreamSetAttributeRequest request = {
        .stream = handle ? handle->stream_id : 0, .attribute = (int)attr
    };
    if ((int)attr == 1) {
        const cudaAccessPolicyWindow *w = &value->accessPolicyWindow;
        ResolvedRemotePtr resolved = {0};
        if (w->base_ptr) {
            ResolveResult r = resolve_remote_ptr(w->base_ptr, w->num_bytes, &resolved);
            if (r != RESOLVE_OK) G6E_RETURN(map_resolve_error(r));
        } else if (w->num_bytes) G6E_RETURN(cudaErrorInvalidValue);
        request.allocation = resolved.allocation_id; request.offset = resolved.byte_offset;
        request.bytes = w->num_bytes;
        memcpy(&request.hit_ratio_bits, &w->hitRatio, sizeof(float));
        request.hit_property = (int)w->hitProp; request.miss_property = (int)w->missProp;
    } else request.sync_policy = value->syncPolicy;
    CorexGeneratedcudaStreamSetAttributeResponse response = {0};
    if (corex_generated_call_cudaStreamSetAttribute(generated_rpc_call, &request, &response) != 0)
        G6E_RETURN(map_last_rpc_error(cudaErrorNotSupported));
    return cudaSuccess;
}

cudaError_t cudaStreamGetAttribute(cudaStream_t stream, cudaStreamAttrID attr, cudaStreamAttrValue *value)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaStreamGetAttribute_locked(stream, attr, value);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaStreamSetAttribute(cudaStream_t stream, cudaStreamAttrID attr, const cudaStreamAttrValue *value)
{
    CorexRuntimeContext *context = corex_runtime_context_get(); corex_runtime_context_lock(context);
    cudaError_t result = cudaStreamSetAttribute_locked(stream, attr, value);
    corex_runtime_context_unlock(context); return result;
}

cudaError_t cudaMemset3D(cudaPitchedPtr ptr,int value,cudaExtent extent)
{
    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result=cudaMemset3D_locked(ptr,value,extent,NULL,0);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaMemset3DAsync(cudaPitchedPtr ptr,int value,cudaExtent extent,cudaStream_t stream)
{
    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result=cudaMemset3D_locked(ptr,value,extent,stream,1);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaFuncSetSharedMemConfig(const void *func,cudaSharedMemConfig config)
{
    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result=cudaFuncSetSharedMemConfig_locked(func,config);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaOccupancyMaxActiveBlocksPerMultiprocessorWithFlags(int *blocks,const void *func,int block_size,size_t dynamic_shared,unsigned int flags)
{
    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result=cudaOccupancyFlags_locked(blocks,func,block_size,dynamic_shared,flags);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaOccupancyMaxPotentialBlockSize(int *grid,int *block,const void *func,size_t dynamic_shared,int block_limit)
{
    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result=cudaOccupancyPotential_locked(grid,block,func,dynamic_shared,block_limit);
    corex_runtime_context_unlock(context);
    return result;
}
/* Libraries share the module registry; the retained image supplies the existing
 * metadata normalizer when a public kernel token is requested. */
static cudaError_t library_load_image_locked(cudaLibrary_t *library,const void *image,size_t size)
{
    if(!library || !image || !size) G6E_RETURN(cudaErrorInvalidValue);
    if(size>64u*1024u*1024u-128u) G6E_RETURN(cudaErrorNotSupported);
    if(g_module_handle_next>=G6D_MAX_MODULE_HANDLES) G6E_RETURN(cudaErrorMemoryAllocation);
    size_t exact=0; const unsigned char *normalized=NULL;
    if(corex_library_image(image,size,&normalized,&exact)!=0) G6E_RETURN(cudaErrorInvalidValue);
    unsigned char *owned=malloc(exact);
    if(!owned) G6E_RETURN(cudaErrorMemoryAllocation);
    memcpy(owned,normalized,exact);
    uint64_t module_id=0;
    if(remote_upload_module_bytes(OP_UPLOAD_LIBRARY,"library.cubin",owned,exact,&module_id)!=0) {
        free(owned);G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    }
    struct corexRemoteModuleHandle *handle=&g_module_handles[g_module_handle_next++];
    memset(handle,0,sizeof(*handle));
    handle->cookie=G6D_MODULE_COOKIE;handle->session_generation=g_active_session_generation;
    handle->module_id=module_id;handle->live=1;
    handle->library_image=owned;handle->library_image_size=exact;
    *library=(cudaLibrary_t)handle;
    return cudaSuccess;
}

static cudaError_t library_load_locked(cudaLibrary_t *library,const void *code,
                                       const char *file,unsigned int jit_count,
                                       const int *options,void **values,unsigned int option_count)
{
    if(!library || (!code && !file)) G6E_RETURN(cudaErrorInvalidValue);
    *library=NULL;
    if(jit_count) G6E_RETURN(cudaErrorNotSupported);
    if(option_count && (!options || !values)) G6E_RETURN(cudaErrorInvalidValue);
    for(unsigned i=0;i<option_count;++i) {
        /* BinaryIsPreserved is an optional memory-use hint, not permission to
         * borrow a client address on the server. Keep the existing owned copy. */
        if(options[i]!=1) G6E_RETURN(cudaErrorNotSupported);
        if(file) G6E_RETURN(cudaErrorInvalidValue);
    }
    cudaError_t init=ensure_runtime();if(init!=cudaSuccess)G6E_RETURN(init);
    if(file) {
        size_t size=0;unsigned char *image=read_file_bytes(file,&size);
        if(!image) G6E_RETURN(cudaErrorInvalidValue);
        cudaError_t result=library_load_image_locked(library,image,size);
        free(image);return result;
    }
    if(pointer_in_remote_arena(code)) G6E_RETURN(cudaErrorInvalidValue);
    size_t size=0; const unsigned char *normalized=NULL;
    if(corex_library_image(code,64u*1024u*1024u,&normalized,&size)!=0) G6E_RETURN(cudaErrorNotSupported);
    return library_load_image_locked(library,normalized,size);
}

static cudaError_t library_get_kernel_locked(cudaKernel_t *out,cudaLibrary_t library,const char *name)
{
    if(!out || !name) G6E_RETURN(cudaErrorInvalidValue);
    *out=NULL;
    cudaError_t init=ensure_runtime();if(init!=cudaSuccess)G6E_RETURN(init);
    struct corexRemoteModuleHandle *module=resolve_module_handle((corexRemoteModule_t)library);
    if(!module || !module->library_image) G6E_RETURN(cudaErrorInvalidResourceHandle);
    for(size_t i=0;i<g_kernel_handle_next;++i) {
        corexRemoteKernelHandle *kernel=&g_kernel_handles[i];
        if(kernel->live && kernel->module_id==module->module_id &&
           kernel->session_generation==g_active_session_generation && strcmp(kernel->name,name)==0) {
            *out=(cudaKernel_t)kernel;return cudaSuccess;
        }
    }
    corexRemoteKernelHandle *kernel=NULL;
    cudaError_t result=bind_kernel_identity_after_runtime(module,name,G7D_KERNEL_ORIGIN_CONTROLLED,NULL,0,&kernel);
    if(result!=cudaSuccess) G6E_RETURN(result);
    G7CFatbinRegistration registration={.image_ptr=module->library_image,
                                       .image_size=module->library_image_size};
    result=g7e_attach_compiler_abi_from_metadata(&registration,kernel,name);
    if(result!=cudaSuccess) {kernel->live=0;G6E_RETURN(result);}
    *out=(cudaKernel_t)kernel;
    return cudaSuccess;
}

static cudaError_t library_count_locked(unsigned int *count,cudaLibrary_t library)
{
    if(!count) G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t init=ensure_runtime();if(init!=cudaSuccess)G6E_RETURN(init);
    struct corexRemoteModuleHandle *module=resolve_module_handle((corexRemoteModule_t)library);
    if(!module || !module->library_image) G6E_RETURN(cudaErrorInvalidResourceHandle);
    CorexGeneratedcudaLibraryGetKernelCountRequest request={.module=module->module_id};
    CorexGeneratedcudaLibraryGetKernelCountResponse response;
    if(corex_generated_call_cudaLibraryGetKernelCount(generated_rpc_call,&request,&response)!=0)
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    *count=response.count;return cudaSuccess;
}

static cudaError_t library_enumerate_locked(cudaKernel_t *kernels,unsigned int capacity,cudaLibrary_t library)
{
    /* CoreX Runtime and Driver reject a null output even at capacity zero.
     * A nonnull zero-capacity array remains a valid no-write query. */
    if(!kernels) G6E_RETURN(cudaErrorInvalidResourceHandle);
    unsigned int count=0;cudaError_t result=library_count_locked(&count,library);
    if(result!=cudaSuccess) return result;
    if(count>COREX_META_MAX_KERNELS) G6E_RETURN(cudaErrorNotSupported);
    struct corexRemoteModuleHandle *module=resolve_module_handle((corexRemoteModule_t)library);
    unsigned int take=capacity<count ? capacity : count;
    for(unsigned int i=0;i<take;++i) {
        CorexGeneratedcudaLibraryEnumerateKernelsRequest request={.module=module->module_id,.index=i};
        CorexGeneratedcudaLibraryEnumerateKernelsResponse response;
        if(corex_generated_call_cudaLibraryEnumerateKernels(generated_rpc_call,&request,&response)!=0)
            G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
        result=library_get_kernel_locked(&kernels[i],library,response.name);
        if(result!=cudaSuccess) return result;
    }
    return cudaSuccess;
}

static cudaError_t library_unload_locked(cudaLibrary_t library)
{
    cudaError_t init=ensure_runtime();if(init!=cudaSuccess)G6E_RETURN(init);
    struct corexRemoteModuleHandle *module=resolve_module_handle((corexRemoteModule_t)library);
    if(!module || !module->library_image) G6E_RETURN(cudaErrorInvalidResourceHandle);
    cudaError_t result=module_unload_after_runtime((corexRemoteModule_t)library);
    if(result!=cudaSuccess)G6E_RETURN(result);
    return cudaSuccess;
}


cudaError_t cudaLibraryLoadData(cudaLibrary_t *library,const void *code,int *jit_options,void **jit_values,unsigned int jit_count,int *library_options,void **library_values,unsigned int library_count)
{
    (void)jit_options;(void)jit_values;
    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result=library_load_locked(library,code,NULL,jit_count,library_options,library_values,library_count);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaLibraryLoadFromFile(cudaLibrary_t *library,const char *file,int *jit_options,void **jit_values,unsigned int jit_count,int *library_options,void **library_values,unsigned int library_count)
{
    (void)jit_options;(void)jit_values;
    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result=library_load_locked(library,NULL,file,jit_count,library_options,library_values,library_count);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaLibraryUnload(cudaLibrary_t library)
{

    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result=library_unload_locked(library);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaLibraryGetKernel(cudaKernel_t *kernel,cudaLibrary_t library,const char *name)
{

    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result=library_get_kernel_locked(kernel,library,name);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaLibraryGetKernelCount(unsigned int *count,cudaLibrary_t library)
{

    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result=library_count_locked(count,library);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaLibraryEnumerateKernels(cudaKernel_t *kernels,unsigned int count,cudaLibrary_t library)
{

    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result=library_enumerate_locked(kernels,count,library);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t corexRemoteLibraryGetModule(corexRemoteModule_t *out,
                                        cudaLibrary_t library)
{
    if (!out || !library)
        return cudaErrorInvalidValue;
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = ensure_runtime();
    struct corexRemoteModuleHandle *module = result == cudaSuccess
        ? resolve_module_handle((corexRemoteModule_t)library) : NULL;
    if (result == cudaSuccess && (!module || !module->library_image))
        result = cudaErrorInvalidResourceHandle;
    if (result == cudaSuccess)
        *out = (corexRemoteModule_t)module;
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t corexRemoteKernelGetInfo(cudaKernel_t token,
                                     corexRemoteModule_t *module_out,
                                     const char **name_out,
                                     size_t param_index,
                                     size_t *param_offset,
                                     size_t *param_size,
                                     size_t *param_count)
{
    if (!token)
        return cudaErrorInvalidValue;
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = ensure_runtime();
    corexRemoteKernelHandle *kernel = result == cudaSuccess
        ? resolve_kernel_reference((const void *)token) : NULL;
    if (result == cudaSuccess && !kernel)
        result = cudaErrorInvalidResourceHandle;

    if (result == cudaSuccess && param_count)
        *param_count = kernel->argc;

    struct corexRemoteModuleHandle *module = NULL;
    if (result == cudaSuccess && (module_out || name_out)) {
        for (size_t i = 0; i < g_module_handle_next; ++i) {
            struct corexRemoteModuleHandle *candidate = &g_module_handles[i];
            if (candidate->module_id == kernel->module_id &&
                candidate->cookie == G6D_MODULE_COOKIE && candidate->live &&
                candidate->session_generation == g_active_session_generation) {
                module = candidate;
                break;
            }
        }
        if (!module)
            result = cudaErrorInvalidResourceHandle;
    }

    if (result == cudaSuccess && (param_offset || param_size)) {
        if (!kernel->packed_layout_ready)
            result = cudaErrorNotSupported;
        else if (param_index < kernel->argc) {
            if (param_offset)
                *param_offset = kernel->arg_offsets[param_index];
            if (param_size)
                *param_size = kernel->args[param_index].size;
        }
    }
    if (result == cudaSuccess && module_out)
        *module_out = (corexRemoteModule_t)module;
    if (result == cudaSuccess && name_out)
        *name_out = kernel->name;
    corex_runtime_context_unlock(context);
    return result;
}

/* Runtime-facing identity tokens remain local; no native address crosses CRX9. */
static cudaError_t kernel_identity_locked(const void **out,const void *symbol)
{
    if(!out || !symbol) G6E_RETURN(cudaErrorInvalidValue);
    *out=NULL;
    cudaError_t init=ensure_runtime();if(init!=cudaSuccess)G6E_RETURN(init);
    corexRemoteKernelHandle *kernel=resolve_kernel_reference(symbol);
    if(!kernel) G6E_RETURN(cudaErrorInvalidResourceHandle);
    *out=(const void *)kernel;
    return cudaSuccess;
}

cudaError_t cudaGetFuncBySymbol(cudaFunction_t *function,const void *symbol)
{
    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    const void *token=NULL;
    cudaError_t result=kernel_identity_locked(function ? &token : NULL,symbol);
    if(function)*function=(cudaFunction_t)token;
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaGetKernel(cudaKernel_t *kernel,const void *symbol)
{
    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    const void *token=NULL;
    cudaError_t result=kernel_identity_locked(kernel ? &token : NULL,symbol);
    if(kernel)*kernel=(cudaKernel_t)token;
    corex_runtime_context_unlock(context);
    return result;
}

/* Deprecated names retain their documented modern Runtime semantics. */
cudaError_t cudaThreadSynchronize(void) { return cudaDeviceSynchronize(); }
cudaError_t cudaThreadGetLimit(size_t *value,cudaLimit limit) { return cudaDeviceGetLimit(value,limit); }
cudaError_t cudaThreadSetLimit(cudaLimit limit,size_t value) { return cudaDeviceSetLimit(limit,value); }
cudaError_t cudaThreadGetCacheConfig(cudaFuncCache *config) { return cudaDeviceGetCacheConfig(config); }
cudaError_t cudaThreadSetCacheConfig(cudaFuncCache config) { return cudaDeviceSetCacheConfig(config); }
cudaError_t cudaSetValidDevices(int *devices,int length)
{
    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result;
    if(length<0 || length>1 || (length && !devices)) result=record_error(cudaErrorInvalidValue);
    else if(length && devices[0]!=0) result=record_error(cudaErrorInvalidDevice);
    else result=cudaSetDevice_locked(0);
    corex_runtime_context_unlock(context);
    return result;
}

cudaError_t cudaSetDeviceFlags(unsigned flags)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = ensure_runtime();
    if (result == cudaSuccess) {
        CorexGeneratedcudaSetDeviceFlagsRequest request = {.flags=flags};
        CorexGeneratedcudaSetDeviceFlagsResponse response;
        if (corex_generated_call_cudaSetDeviceFlags(generated_rpc_call, &request, &response))
            result = map_last_rpc_error(cudaErrorInvalidValue);
    }
    corex_runtime_context_unlock(context);
    return record_error(result);
}

cudaError_t cudaDeviceReset(void)
{
    CorexRuntimeContext *context = corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaSuccess;
    if (g_lifecycle == COREX_RUNTIME_ACTIVE) {
        result = cudaDeviceSynchronize_locked();
        corexRemoteRuntimeShutdown_locked();
    }
    g_current_device = 0;
    corex_runtime_context_unlock(context);
    return record_error(result);
}

cudaError_t cudaThreadExit(void) { return cudaDeviceReset(); }

/* Pool tokens follow the existing session-generation/tombstone policy. Native
 * pool pointers, like native allocation and stream pointers, never leave the
 * server. The fake-VA allocator above is shared by sync and async allocation. */
static cudaError_t pool_runtime_locked(void)
{
    cudaError_t result=ensure_runtime();
    if (result!=cudaSuccess) return result;
    if (g_hello_state==COREX_HELLO_NEGOTIATED)
        for (uint32_t i=0;i<g_hello.capability_count;++i)
            if (g_hello.capabilities[i]==CRX_CAP_MEMORY_POOLS) return cudaSuccess;
    G6E_RETURN(cudaErrorNotSupported);
}

static struct corexCudaPoolHandle *resolve_pool_handle(cudaMemPool_t handle)
{
    CorexRuntimeContext *context=corex_runtime_context_get();
    for (size_t i=0;i<context->pool_handle_next;++i) {
        struct corexCudaPoolHandle *entry=&context->pool_handles[i];
        if (entry==handle && entry->live && entry->session_generation==g_active_session_generation)
            return entry;
    }
    return NULL;
}

static cudaError_t remember_pool(uint64_t id,cudaMemPool_t *handle)
{
    CorexRuntimeContext *context=corex_runtime_context_get();
    for (size_t i=0;i<context->pool_handle_next;++i) {
        struct corexCudaPoolHandle *entry=&context->pool_handles[i];
        if (entry->live && entry->session_generation==g_active_session_generation && entry->pool_id==id) {
            *handle=entry;return cudaSuccess;
        }
    }
    if (context->pool_handle_next==COREX_MAX_POOL_HANDLES) G6E_RETURN(cudaErrorMemoryAllocation);
    struct corexCudaPoolHandle *entry=&context->pool_handles[context->pool_handle_next++];
    *entry=(struct corexCudaPoolHandle){g_active_session_generation,id,1};
    *handle=entry;return cudaSuccess;
}

static cudaError_t device_pool_locked(cudaMemPool_t *pool,int device,int is_default)
{
    if (!pool) G6E_RETURN(cudaErrorInvalidValue);
    if (device!=0) G6E_RETURN(cudaErrorInvalidDevice);
    *pool=NULL;
    cudaError_t result=pool_runtime_locked();if(result!=cudaSuccess)return result;
    uint64_t id=0;
    if (is_default) {
        CorexGeneratedcudaDeviceGetDefaultMemPoolRequest request={.device=device};
        CorexGeneratedcudaDeviceGetDefaultMemPoolResponse response;
        if (corex_generated_call_cudaDeviceGetDefaultMemPool(generated_rpc_call,&request,&response))
            G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
        id=response.pool;
    } else {
        CorexGeneratedcudaDeviceGetMemPoolRequest request={.device=device};
        CorexGeneratedcudaDeviceGetMemPoolResponse response;
        if (corex_generated_call_cudaDeviceGetMemPool(generated_rpc_call,&request,&response))
            G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
        id=response.pool;
    }
    return remember_pool(id,pool);
}

cudaError_t cudaDeviceGetDefaultMemPool(cudaMemPool_t *pool,int device)
{
    CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);
    cudaError_t result=device_pool_locked(pool,device,1);
    corex_runtime_context_unlock(context);return result;
}

cudaError_t cudaDeviceGetMemPool(cudaMemPool_t *pool,int device)
{
    CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);
    cudaError_t result=device_pool_locked(pool,device,0);
    corex_runtime_context_unlock(context);return result;
}

static cudaError_t set_device_pool_locked(int device,cudaMemPool_t pool)
{
    if (device!=0) G6E_RETURN(cudaErrorInvalidDevice);
    cudaError_t result=pool_runtime_locked();if(result!=cudaSuccess)return result;
    struct corexCudaPoolHandle *entry=resolve_pool_handle(pool);
    if(!entry)G6E_RETURN(cudaErrorInvalidResourceHandle);
    CorexGeneratedcudaDeviceSetMemPoolRequest request={.device=device,.pool=entry->pool_id};
    CorexGeneratedcudaDeviceSetMemPoolResponse response;
    if(corex_generated_call_cudaDeviceSetMemPool(generated_rpc_call,&request,&response))
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    return cudaSuccess;
}

cudaError_t cudaDeviceSetMemPool(int device,cudaMemPool_t pool)
{
    CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);
    cudaError_t result=set_device_pool_locked(device,pool);
    corex_runtime_context_unlock(context);return result;
}

static cudaError_t pool_create_locked(cudaMemPool_t *pool,const struct cudaMemPoolProps *props)
{
    if (!pool || !props) G6E_RETURN(cudaErrorInvalidValue);
    *pool=NULL;
    if (props->allocType!=cudaMemAllocationTypePinned || props->location.type!=cudaMemLocationTypeDevice ||
        props->win32SecurityAttributes) G6E_RETURN(cudaErrorInvalidValue);
    if(props->location.id!=0) G6E_RETURN(cudaErrorInvalidDevice);
    for(size_t i=0;i<sizeof(props->reserved);++i)if(props->reserved[i])G6E_RETURN(cudaErrorInvalidValue);
    if(props->handleTypes!=cudaMemHandleTypeNone &&
       props->handleTypes!=cudaMemHandleTypePosixFileDescriptor)
        G6E_RETURN(cudaErrorNotSupported);
    cudaError_t result=pool_runtime_locked();if(result!=cudaSuccess)return result;
    CorexRuntimeContext *context=corex_runtime_context_get();
    if(context->pool_handle_next==COREX_MAX_POOL_HANDLES)G6E_RETURN(cudaErrorMemoryAllocation);
    CorexGeneratedcudaMemPoolCreateRequest request={.allocation_type=props->allocType,.handle_types=props->handleTypes,.location_type=props->location.type,.device=0};
    CorexGeneratedcudaMemPoolCreateResponse response;
    if(corex_generated_call_cudaMemPoolCreate(generated_rpc_call,&request,&response))
        G6E_RETURN(map_last_rpc_error(cudaErrorMemoryAllocation));
    return remember_pool(response.pool,pool);
}

cudaError_t cudaMemPoolCreate(cudaMemPool_t *pool,const struct cudaMemPoolProps *props)
{
    CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);
    cudaError_t result=pool_create_locked(pool,props);
    corex_runtime_context_unlock(context);return result;
}

#define COREX_POOL_HANDLE_MAGIC 0x43585048u
#define COREX_POOL_HANDLE_VERSION 1u
#define COREX_POOL_HANDLE_BYTES 24u

static cudaError_t write_pool_handle_fd(int fd, const uint8_t token[16])
{
    unsigned char bytes[COREX_POOL_HANDLE_BYTES] = {0};
    uint32_t magic = htonl(COREX_POOL_HANDLE_MAGIC);
    uint32_t version = htonl(COREX_POOL_HANDLE_VERSION);
    memcpy(bytes, &magic, sizeof(magic));
    memcpy(bytes + 4, &version, sizeof(version));
    memcpy(bytes + 8, token, 16);
    return pwrite(fd, bytes, sizeof(bytes), 0) == (ssize_t)sizeof(bytes)
        ? cudaSuccess : cudaErrorInvalidResourceHandle;
}

static cudaError_t read_pool_handle_fd(int fd, uint8_t token[16])
{
    unsigned char bytes[COREX_POOL_HANDLE_BYTES];
    if (fd < 0 || pread(fd, bytes, sizeof(bytes), 0) != (ssize_t)sizeof(bytes))
        return cudaErrorInvalidResourceHandle;
    uint32_t magic = 0, version = 0;
    memcpy(&magic, bytes, sizeof(magic));
    memcpy(&version, bytes + 4, sizeof(version));
    if (ntohl(magic) != COREX_POOL_HANDLE_MAGIC ||
        ntohl(version) != COREX_POOL_HANDLE_VERSION)
        return cudaErrorInvalidResourceHandle;
    memcpy(token, bytes + 8, 16);
    return cudaSuccess;
}

cudaError_t cudaMemPoolExportToShareableHandle(void *shareableHandle, cudaMemPool_t pool,
    enum cudaMemAllocationHandleType handleType, unsigned int flags)
{
    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaSuccess;
    if (!shareableHandle || handleType != cudaMemHandleTypePosixFileDescriptor || flags != 0) {
        result = cudaErrorInvalidValue;
    } else {
        result = pool_runtime_locked();
        struct corexCudaPoolHandle *entry = result == cudaSuccess ? resolve_pool_handle(pool) : NULL;
        if (result == cudaSuccess && !entry)
            result = cudaErrorInvalidResourceHandle;
        int fd = result == cudaSuccess ? memfd_create("corex-remote-pool", MFD_CLOEXEC) : -1;
        if (result == cudaSuccess && fd < 0)
            result = cudaErrorMemoryAllocation;
        if (result == cudaSuccess) {
            CorexGeneratedcudaMemPoolExportToShareableHandleRequest request = {
                .pool=entry->pool_id, .handle_type=handleType, .flags=flags};
            CorexGeneratedcudaMemPoolExportToShareableHandleResponse response = {0};
            if (corex_generated_call_cudaMemPoolExportToShareableHandle(generated_rpc_call,&request,&response))
                result = map_last_rpc_error(cudaErrorInvalidResourceHandle);
            else if (response.token_length != 16)
                result = cudaErrorUnknown;
            else
                result = write_pool_handle_fd(fd, response.token);
        }
        if (result == cudaSuccess)
            memcpy(shareableHandle, &fd, sizeof(fd));
        else if (fd >= 0)
            close(fd);
    }
    corex_runtime_context_unlock(context);
    return record_error(result);
}

cudaError_t cudaMemPoolImportFromShareableHandle(cudaMemPool_t *pool, void *shareableHandle,
    enum cudaMemAllocationHandleType handleType, unsigned int flags)
{
    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = cudaSuccess;
    if (!pool || !shareableHandle || handleType != cudaMemHandleTypePosixFileDescriptor || flags != 0) {
        result = cudaErrorInvalidValue;
    } else {
        *pool = NULL;
        result = pool_runtime_locked();
        if (result == cudaSuccess && context->pool_handle_next == COREX_MAX_POOL_HANDLES)
            result = cudaErrorMemoryAllocation;
        uint8_t token[16] = {0};
        int fd = -1;
        if (result == cudaSuccess) {
            memcpy(&fd, shareableHandle, sizeof(fd));
            result = read_pool_handle_fd(fd, token);
        }
        if (result == cudaSuccess) {
            CorexGeneratedcudaMemPoolImportFromShareableHandleRequest request = {
                .token_length=sizeof(token), .handle_type=handleType, .flags=flags};
            memcpy(request.token, token, sizeof(token));
            CorexGeneratedcudaMemPoolImportFromShareableHandleResponse response = {0};
            if (corex_generated_call_cudaMemPoolImportFromShareableHandle(generated_rpc_call,&request,&response))
                result = map_last_rpc_error(cudaErrorInvalidResourceHandle);
            else
                result = remember_pool(response.pool, pool);
        }
    }
    corex_runtime_context_unlock(context);
    return record_error(result);
}

cudaError_t cudaMemPoolExportPointer(struct cudaMemPoolPtrExportData *exportData, void *ptr)
{
    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = (!exportData || !ptr) ? cudaErrorInvalidValue : pool_runtime_locked();
    VirtualAllocation *allocation = result == cudaSuccess ? find_exact_live_base(ptr) : NULL;
    if (result == cudaSuccess && (!allocation || !allocation->pool_id ||
        allocation->ipc_imported || allocation->pool_imported_pointer))
        result = cudaErrorInvalidDevicePointer;
    if (result == cudaSuccess) {
        CorexGeneratedcudaMemPoolExportPointerRequest request = {.allocation=allocation->allocation_id};
        CorexGeneratedcudaMemPoolExportPointerResponse response = {0};
        if (corex_generated_call_cudaMemPoolExportPointer(generated_rpc_call,&request,&response))
            result = map_last_rpc_error(cudaErrorInvalidDevicePointer);
        else if (response.export_data_length != sizeof(*exportData))
            result = cudaErrorUnknown;
        else
            memcpy(exportData, response.export_data, sizeof(*exportData));
    }
    corex_runtime_context_unlock(context);
    return record_error(result);
}

cudaError_t cudaMemPoolImportPointer(void **ptr, cudaMemPool_t pool,
    struct cudaMemPoolPtrExportData *exportData)
{
    CorexRuntimeContext *context=corex_runtime_context_get();
    corex_runtime_context_lock(context);
    cudaError_t result = (!ptr || !exportData) ? cudaErrorInvalidValue : pool_runtime_locked();
    if (ptr) *ptr = NULL;
    struct corexCudaPoolHandle *entry = result == cudaSuccess ? resolve_pool_handle(pool) : NULL;
    if (result == cudaSuccess && !entry)
        result = cudaErrorInvalidResourceHandle;
    if (result == cudaSuccess) {
        if (result == cudaSuccess) {
            CorexGeneratedcudaMemPoolImportPointerRequest request = {
                .pool=entry->pool_id, .export_data_length=sizeof(*exportData)};
            memcpy(request.export_data, exportData, sizeof(*exportData));
            CorexGeneratedcudaMemPoolImportPointerResponse response = {0};
            if (corex_generated_call_cudaMemPoolImportPointer(generated_rpc_call,&request,&response)) {
                result = map_last_rpc_error(cudaErrorInvalidDevicePointer);
            } else if (!response.allocation || !response.bytes || response.bytes > SIZE_MAX) {
                result = cudaErrorUnknown;
            } else {
                VirtualAllocation *slot = NULL;
                size_t span = 0;
                result = prepare_linear_identity((size_t)response.bytes,&slot,&span);
                if (result == cudaSuccess)
                    result = commit_linear_identity(slot,(size_t)response.bytes,response.allocation,span,ptr);
                if (result == cudaSuccess)
                    slot->pool_id = entry->pool_id;
                if (result == cudaSuccess)
                    slot->pool_imported_pointer = 1;
                else {
                    (void)remote_free(response.allocation);
                }
            }
        }
    }
    corex_runtime_context_unlock(context);
    return record_error(result);
}

static cudaError_t pool_destroy_locked(cudaMemPool_t pool)
{
    cudaError_t result=pool_runtime_locked();if(result!=cudaSuccess)return result;
    struct corexCudaPoolHandle *entry=resolve_pool_handle(pool);
    if(!entry)G6E_RETURN(cudaErrorInvalidResourceHandle);
    CorexGeneratedcudaMemPoolDestroyRequest request={.pool=entry->pool_id};
    CorexGeneratedcudaMemPoolDestroyResponse response;
    if(corex_generated_call_cudaMemPoolDestroy(generated_rpc_call,&request,&response))
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    entry->live=0;return cudaSuccess;
}

cudaError_t cudaMemPoolDestroy(cudaMemPool_t pool)
{
    CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);
    cudaError_t result=pool_destroy_locked(pool);
    corex_runtime_context_unlock(context);return result;
}

static cudaError_t pool_trim_locked(cudaMemPool_t pool,size_t bytes)
{
    cudaError_t result=pool_runtime_locked();if(result!=cudaSuccess)return result;
    struct corexCudaPoolHandle *entry=resolve_pool_handle(pool);
    if(!entry)G6E_RETURN(cudaErrorInvalidResourceHandle);
    CorexGeneratedcudaMemPoolTrimToRequest request={.pool=entry->pool_id,.bytes=bytes};
    CorexGeneratedcudaMemPoolTrimToResponse response;
    if(corex_generated_call_cudaMemPoolTrimTo(generated_rpc_call,&request,&response))
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    return cudaSuccess;
}

cudaError_t cudaMemPoolTrimTo(cudaMemPool_t pool,size_t bytes)
{
    CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);
    cudaError_t result=pool_trim_locked(pool,bytes);
    corex_runtime_context_unlock(context);return result;
}

static cudaError_t pool_attribute_locked(cudaMemPool_t pool,enum cudaMemPoolAttr attr,void *value,int set)
{
    if(!value || attr<1 || attr>8)G6E_RETURN(cudaErrorInvalidValue);
    cudaError_t result=pool_runtime_locked();if(result!=cudaSuccess)return result;
    struct corexCudaPoolHandle *entry=resolve_pool_handle(pool);
    if(!entry)G6E_RETURN(cudaErrorInvalidResourceHandle);
    uint64_t scalar=0;
    if(set) {
        if(attr<=3){int small;memcpy(&small,value,sizeof(small));scalar=(uint64_t)(int64_t)small;}
        else memcpy(&scalar,value,sizeof(scalar));
        CorexGeneratedcudaMemPoolSetAttributeRequest request={.pool=entry->pool_id,.attribute=attr,.value=scalar};
        CorexGeneratedcudaMemPoolSetAttributeResponse response;
        if(corex_generated_call_cudaMemPoolSetAttribute(generated_rpc_call,&request,&response))
            G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    } else {
        CorexGeneratedcudaMemPoolGetAttributeRequest request={.pool=entry->pool_id,.attribute=attr};
        CorexGeneratedcudaMemPoolGetAttributeResponse response;
        if(corex_generated_call_cudaMemPoolGetAttribute(generated_rpc_call,&request,&response))
            G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
        if(attr<=3){int small=(int)response.value;memcpy(value,&small,sizeof(small));}
        else memcpy(value,&response.value,sizeof(response.value));
    }
    return cudaSuccess;
}

cudaError_t cudaMemPoolGetAttribute(cudaMemPool_t pool,enum cudaMemPoolAttr attr,void *value)
{
    CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);
    cudaError_t result=pool_attribute_locked(pool,attr,value,0);
    corex_runtime_context_unlock(context);return result;
}

cudaError_t cudaMemPoolSetAttribute(cudaMemPool_t pool,enum cudaMemPoolAttr attr,void *value)
{
    CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);
    cudaError_t result=pool_attribute_locked(pool,attr,value,1);
    corex_runtime_context_unlock(context);return result;
}

static cudaError_t pool_get_access_locked(enum cudaMemAccessFlags *flags,cudaMemPool_t pool,struct cudaMemLocation *location)
{
    if(!flags || !location || location->type!=cudaMemLocationTypeDevice)G6E_RETURN(cudaErrorInvalidValue);
    if(location->id!=0)G6E_RETURN(cudaErrorInvalidDevice);
    cudaError_t result=pool_runtime_locked();if(result!=cudaSuccess)return result;
    struct corexCudaPoolHandle *entry=resolve_pool_handle(pool);
    if(!entry)G6E_RETURN(cudaErrorInvalidResourceHandle);
    CorexGeneratedcudaMemPoolGetAccessRequest request={.pool=entry->pool_id,.location_type=location->type,.device=location->id};
    CorexGeneratedcudaMemPoolGetAccessResponse response;
    if(corex_generated_call_cudaMemPoolGetAccess(generated_rpc_call,&request,&response))
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    *flags=(enum cudaMemAccessFlags)response.flags;return cudaSuccess;
}

cudaError_t cudaMemPoolGetAccess(enum cudaMemAccessFlags *flags,cudaMemPool_t pool,struct cudaMemLocation *location)
{
    CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);
    cudaError_t result=pool_get_access_locked(flags,pool,location);
    corex_runtime_context_unlock(context);return result;
}

static cudaError_t pool_set_access_locked(cudaMemPool_t pool,const struct cudaMemAccessDesc *desc,size_t count)
{
    if(count>1 || (count && !desc))G6E_RETURN(cudaErrorInvalidValue);
    if(count && desc->location.type!=cudaMemLocationTypeDevice)G6E_RETURN(cudaErrorInvalidValue);
    if(count && desc->location.id!=0)G6E_RETURN(cudaErrorInvalidDevice);
    cudaError_t result=pool_runtime_locked();if(result!=cudaSuccess)return result;
    struct corexCudaPoolHandle *entry=resolve_pool_handle(pool);
    if(!entry)G6E_RETURN(cudaErrorInvalidResourceHandle);
    CorexGeneratedcudaMemPoolSetAccessRequest request={.pool=entry->pool_id,.count=(uint32_t)count};
    if(count){request.location_type=desc->location.type;request.device=desc->location.id;request.flags=desc->flags;}
    CorexGeneratedcudaMemPoolSetAccessResponse response;
    if(corex_generated_call_cudaMemPoolSetAccess(generated_rpc_call,&request,&response))
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    return cudaSuccess;
}

cudaError_t cudaMemPoolSetAccess(cudaMemPool_t pool,const struct cudaMemAccessDesc *desc,size_t count)
{
    CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);
    cudaError_t result=pool_set_access_locked(pool,desc,count);
    corex_runtime_context_unlock(context);return result;
}

static cudaError_t malloc_async_locked(void **ptr,size_t bytes,cudaMemPool_t pool,cudaStream_t stream,int explicit_pool)
{
    if(!ptr)G6E_RETURN(cudaErrorInvalidValue);
    *ptr=NULL;
    cudaError_t result=pool_runtime_locked();if(result!=cudaSuccess)return result;
    uint64_t pool_id=0;
    if(explicit_pool){struct corexCudaPoolHandle *entry=resolve_pool_handle(pool);if(!entry)G6E_RETURN(cudaErrorInvalidResourceHandle);pool_id=entry->pool_id;}
    G6EStreamView view;
    if(get_stream_view(stream,&view))G6E_RETURN(cudaErrorInvalidResourceHandle);
    /* Native Runtime normalizes zero allocations before the Driver call:
     * cuMemAllocAsync rejects zero, cudaMallocAsync returns a null success. */
    if(!bytes) {
        /* CoreX's explicit-pool Runtime entry differs: its zero request
         * returns InvalidValue, as does cuMemAllocFromPoolAsync. */
        if(explicit_pool)G6E_RETURN(cudaErrorInvalidValue);
        return cudaSuccess;
    }
    apply_legacy_default_ordering(&view);
    return allocate_linear_locked(ptr,bytes,&view,pool_id);
}

cudaError_t cudaMallocAsync(void **ptr,size_t bytes,cudaStream_t stream)
{
    CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);
    cudaError_t result=malloc_async_locked(ptr,bytes,NULL,stream,0);
    corex_runtime_context_unlock(context);return result;
}

cudaError_t cudaMallocFromPoolAsync(void **ptr,size_t bytes,cudaMemPool_t pool,cudaStream_t stream)
{
    CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);
    cudaError_t result=malloc_async_locked(ptr,bytes,pool,stream,1);
    corex_runtime_context_unlock(context);return result;
}

static cudaError_t free_async_locked(void *ptr,cudaStream_t stream)
{
    if(!ptr)return cudaSuccess;
    cudaError_t result=pool_runtime_locked();if(result!=cudaSuccess)return result;
    VirtualAllocation *slot=find_exact_live_base(ptr);
    if(!slot || slot->parent_module_id || slot->ipc_imported ||
       slot->pool_imported_pointer)G6E_RETURN(cudaErrorInvalidDevicePointer);
    if(slot->graph_id && !slot->graph_active)G6E_RETURN(cudaErrorNotSupported);
    G6EStreamView view;
    if(get_stream_view(stream,&view))G6E_RETURN(cudaErrorInvalidResourceHandle);
    apply_legacy_default_ordering(&view);
    CorexGeneratedcudaFreeAsyncRequest request={.allocation=slot->allocation_id,.stream=view.stream_id};
    CorexGeneratedcudaFreeAsyncResponse response;
    if(corex_generated_call_cudaFreeAsync(generated_rpc_call,&request,&response))
        G6E_RETURN(map_last_rpc_error(cudaErrorUnknown));
    uint64_t seq=++(*view.next_transfer_seq);view.frontier[view.slot_index]=seq;
    if(slot->graph_id){slot->graph_active=0;retire_client_graph_allocations();}
    else {slot->live=0;slot->allocation_id=0;}
    return cudaSuccess;
}

cudaError_t cudaFreeAsync(void *ptr,cudaStream_t stream)
{
    CorexRuntimeContext *context=corex_runtime_context_get();corex_runtime_context_lock(context);
    cudaError_t result=free_async_locked(ptr,stream);
    corex_runtime_context_unlock(context);return result;
}

#include "corex_graph_runtime.inc"
