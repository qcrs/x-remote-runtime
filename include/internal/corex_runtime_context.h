#ifndef COREX_RUNTIME_CONTEXT_H
#define COREX_RUNTIME_CONTEXT_H

#include "corex_remote_cuda.h"
#include "corex_protocol.h"
#include "corex_graph_client.h"

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define G6A_MAX_ALLOCS              1024
#define G6C_MAX_STREAM_HANDLES      1024
#define G6E_FRONTIER_SLOTS         (G6C_MAX_STREAM_HANDLES + 1)
#define G6E_DEFAULT_STREAM_SLOT    G6C_MAX_STREAM_HANDLES
#define G6C_MAX_EVENT_HANDLES       1024
#define G6C_MAX_HIDDEN_TRANSFERS    2048
#define G6D_MAX_MODULE_HANDLES      128
#define G6D_MAX_KERNEL_HANDLES      512
#define G6D_MAX_KERNEL_ARGS         32
#define G7C_MAX_FATBIN_REGISTRATIONS 128
#define COREX_MAX_POOL_HANDLES 128

typedef struct {
    int live;
    uint64_t session_generation;
    uintptr_t virtual_base;
    size_t size;
    uint64_t allocation_id;
    uint64_t pool_id;
    uint64_t parent_module_id; /* nonzero: module-owned global storage */
    uint64_t graph_id; /* graph reservation shares this allocation/fake-VA record */
    int graph_active, graph_paired;
    int ipc_imported;
    int pool_imported_pointer;
    uint32_t ipc_open_references;
    unsigned char ipc_handle[64];
    const void *host_symbol;
    unsigned int sync_memops;
    uint32_t layout_kind;
    size_t logical_width_bytes;
    size_t logical_height;
    size_t logical_depth;
    size_t pitch;
    size_t slice_pitch;
} VirtualAllocation;

typedef enum {
    COREX_LAYOUT_LINEAR = 0,
    COREX_LAYOUT_PITCHED_2D = 1,
    COREX_LAYOUT_PITCHED_3D = 2,
} CorexMemoryLayoutKind;

/* Client page locking is independent of the remote session. It does not
 * create a GPU mapping or a server-side host allocation. */
typedef struct {
    void *base;
    size_t size;
    size_t locked_size;
    unsigned int flags;
    int owned;
    unsigned int sync_memops;
} HostAllocation;

struct corexCudaStreamHandle {
    uint64_t cookie;
    uint64_t session_generation;
    uint64_t stream_id;
    unsigned int flags;
    int priority;
    int live;
    size_t slot_index;
    void *driver_context;
    uint64_t next_transfer_seq;
    uint64_t *frontier;
};

struct corexCudaEventHandle {
    uint64_t cookie;
    uint64_t session_generation;
    uint64_t event_id;
    unsigned int flags;
    int live;
    int recorded;
    uint64_t *frontier;
};

struct corexCudaPoolHandle {
    uint64_t session_generation;
    uint64_t pool_id;
    int live;
};

struct corexRemoteModuleHandle {
    uint64_t cookie;
    uint64_t session_generation;
    uint64_t module_id;
    int live;
    unsigned char *library_image;
    size_t library_image_size;
};

typedef enum {
    G7D_KERNEL_ORIGIN_CONTROLLED = 1,
    G7D_KERNEL_ORIGIN_COMPILER = 2,
} G7DKernelOrigin;

typedef enum {
    G7D_ABI_UNKNOWN = 0,
    G7D_ABI_READY = 1,
    G7D_ABI_FAILED = 2,
} G7DAbiState;

typedef struct corexRemoteKernelHandle {
    uint64_t cookie;
    uint64_t session_generation;
    uint64_t kernel_id;
    uint64_t module_id;
    int live;

    G7DKernelOrigin origin;
    G7DAbiState abi_state;

    const void *host_fun;
    uint64_t registration_generation;

    size_t argc;
    corexRemoteKernelArgDesc args[G6D_MAX_KERNEL_ARGS];
    /* Compiler/library metadata gives exact packed-buffer offsets. Controlled
     * registration's kind/size descriptors alone do not specify alignment. */
    uint32_t arg_offsets[G6D_MAX_KERNEL_ARGS];
    int packed_layout_ready;
    char name[128];
} corexRemoteKernelHandle;

typedef enum {
    G7C_REG_EMPTY = 0,
    G7C_REG_REGISTERING,
    G7C_REG_REMOTE_READY,
    G7C_REG_LIVE,
    G7C_REG_FAILED,
    G7C_REG_UNLOAD_FAILED,
    G7C_REG_DEAD,
} G7CRegistrationState;

typedef struct {
    uint64_t cookie;
    uint64_t generation;
    uint64_t session_generation;
    G7CRegistrationState state;

    const void *compiler_wrapper;
    const unsigned char *fatbin_ptr;
    size_t fatbin_size;
    const unsigned char *image_ptr;
    size_t image_size;
    size_t image_offset;

    corexRemoteModule_t remote_module;
    uint64_t module_id_snapshot;

    cudaError_t registration_error;
    int extraction_error;
    unsigned function_registration_calls;
} G7CFatbinRegistration;

typedef enum {
    HIDDEN_TRANSFER_H2D = 1,
    HIDDEN_TRANSFER_D2H = 2,
    HIDDEN_TRANSFER_H2D_2D = 3,
    HIDDEN_TRANSFER_D2H_2D = 4,
    HIDDEN_TRANSFER_H2D_3D = 5,
    HIDDEN_TRANSFER_D2H_3D = 6,
} HiddenTransferKind;

typedef struct {
    int live;
    uint64_t session_generation;
    uint64_t transfer_id;
    HiddenTransferKind kind;
    uint64_t allocation_id;
    size_t origin_stream_slot;
    uint64_t origin_stream_seq;
    uint64_t submit_order;
    void *host_dst;
    size_t bytes;
    size_t host_pitch;
    size_t width;
    size_t height;
    size_t depth;
    size_t host_slice_pitch;
} HiddenTransfer;

typedef enum {
    COREX_RUNTIME_UNINITIALIZED = 0,
    COREX_RUNTIME_ACTIVE,
    COREX_RUNTIME_SHUTTING_DOWN,
    COREX_RUNTIME_DISCONNECTED,
    COREX_RUNTIME_FAILED,
} CorexRuntimeLifecycle;

typedef enum {
    COREX_HELLO_UNDETERMINED = 0,
    COREX_HELLO_NEGOTIATED,
    COREX_HELLO_LEGACY_V3,
} CorexHelloState;

/*
 * One process owns one client RuntimeContext in M1-S1.  The fields below are
 * the former process-global mutable Runtime/RPC state.  TLS error/device and
 * compiler launch configuration state intentionally remain outside this object.
 */
typedef struct CorexRuntimeContext {
    pthread_mutex_t mutex;
    pthread_cond_t callback_condition;
    int callback_worker_started;
    int callback_pending;
    cudaStream_t callback_stream;
    void (*host_function)(void *);
    void (*stream_callback)(cudaStream_t, cudaError_t, void *);
    void *callback_data;
    uint64_t callback_stream_id;
    uint64_t callback_frontier[G6E_FRONTIER_SLOTS];

    int fd;
    uint32_t next_req_id;
    CorexRuntimeLifecycle lifecycle;
    uint64_t active_session_generation;
    uint64_t next_session_generation;
    CorexHelloState hello_state;
    CorexHello hello;

    unsigned char *va_arena;
    size_t va_next;
    VirtualAllocation allocs[G6A_MAX_ALLOCS];
    HostAllocation host_allocs[G6A_MAX_ALLOCS];

    struct corexCudaStreamHandle stream_handles[G6C_MAX_STREAM_HANDLES];
    struct corexCudaEventHandle event_handles[G6C_MAX_EVENT_HANDLES];
    struct corexCudaPoolHandle pool_handles[COREX_MAX_POOL_HANDLES];
    size_t pool_handle_next;
    CorexClientGraphs graphs;
    HiddenTransfer hidden_transfers[G6C_MAX_HIDDEN_TRANSFERS];
    struct corexRemoteModuleHandle module_handles[G6D_MAX_MODULE_HANDLES];
    corexRemoteKernelHandle kernel_handles[G6D_MAX_KERNEL_HANDLES];
    G7CFatbinRegistration registrations[G7C_MAX_FATBIN_REGISTRATIONS];

    size_t stream_handle_next;
    size_t event_handle_next;
    size_t module_handle_next;
    size_t kernel_handle_next;
    size_t registration_next;
    uint64_t registration_generation_next;
    uint64_t transfer_submit_order;

    uint64_t *default_frontier;
    uint64_t default_next_transfer_seq;
    int shutdown_registered;
} CorexRuntimeContext;

CorexRuntimeContext *corex_runtime_context_get(void);
void corex_runtime_context_lock(CorexRuntimeContext *context);
void corex_runtime_context_unlock(CorexRuntimeContext *context);

#ifdef __cplusplus
}
#endif

#endif
