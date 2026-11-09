#include "corex_protocol.h"
#include "corex_graph_protocol.h"

#include <stdio.h>
#include <string.h>

_Static_assert(CRX_REQUEST_HEADER_BYTES == 20, "V3 request header changed");
_Static_assert(CRX_RESPONSE_HEADER_BYTES == 24, "V3 response header changed");
_Static_assert(CRX_MEMCPY3D_HEADER_BYTES == 92 && CRX_MEMCPY3D_ASYNC_HEADER_BYTES == 100 &&
               CRX_MEMCPY3D_H2D_SUBMIT == 4 && CRX_MEMCPY3D_D2H_SUBMIT == 5,
               "3D DTO header or submit mode changed");
_Static_assert(OP_ALLOC == 1 && OP_H2D == 2 && OP_LAUNCH == 3 &&
               OP_SYNC == 4 && OP_D2H == 5 && OP_FREE == 6 &&
               OP_CLOSE == 7 && OP_UPLOAD_MODULE == 8 &&
               OP_GET_KERNEL == 9 && OP_UNLOAD_MODULE == 10 &&
               OP_LAUNCH_GENERIC == 11 && OP_CREATE_STREAM == 12 &&
               OP_DESTROY_STREAM == 13 && OP_STREAM_QUERY == 14 &&
               OP_STREAM_SYNC == 15 && OP_CREATE_EVENT == 16 &&
               OP_DESTROY_EVENT == 17 && OP_EVENT_RECORD == 18 &&
               OP_EVENT_QUERY == 19 && OP_EVENT_SYNC == 20 &&
               OP_STREAM_WAIT_EVENT == 21 && OP_H2D_ASYNC_SUBMIT == 22 &&
               OP_D2H_ASYNC_SUBMIT == 23 && OP_TRANSFER_QUERY == 24 &&
               OP_TRANSFER_WAIT == 25 && OP_GET_DEVICE_INFO == 26,
               "V3 opcode assignment changed");
_Static_assert(OP_HELLO == 27 && OP_D2D == 28 && OP_MEMSET == 29 &&
               OP_MEMSET_ASYNC == 30 && OP_STREAM_GET_FLAGS == 31 &&
               OP_CREATE_STREAM_PRIORITY == 32 && OP_STREAM_GET_PRIORITY == 33 &&
               OP_EVENT_ELAPSED_TIME == 34 && OP_GET_DRIVER_VERSION == 35 &&
               OP_GET_RUNTIME_VERSION == 36,
               "M2/M3 opcode assignment changed");
_Static_assert(OP_FUNCTION_ATTRIBUTES == 37 && OP_OCCUPANCY == 38 &&
               OP_DEVICE_GET_ATTRIBUTE == 39 && OP_GET_DEVICE_FLAGS == 40 &&
               OP_GET_PRIORITY_RANGE == 41 && OP_GET_LIMIT == 42 &&
               OP_GET_CACHE_CONFIG == 43 && OP_GET_SHARED_MEM_CONFIG == 44 &&
               OP_FUNCTION_SET_ATTRIBUTE == 45 &&
               OP_FUNCTION_SET_CACHE_CONFIG == 46 &&
               OP_DEVICE_GET_PCI_BUS_ID == 47 &&
               OP_DEVICE_GET_BY_PCI_BUS_ID == 48 && OP_ALLOC_PITCHED == 49 &&
               OP_MEMCPY_2D == 50 && OP_MEMCPY_2D_ASYNC == 51 &&
               OP_MEMSET_2D == 52 && OP_MEMSET_2D_ASYNC == 53 && OP_D2D_ASYNC == 54 &&
               OP_MEMCPY_3D == 55 && OP_MEMCPY_3D_ASYNC == 56 &&
               OP_MEMCPY_2D_H2D_ASYNC == 57 && OP_MEMCPY_2D_D2H_ASYNC == 58,
               "M3/M3-S7/layout opcode assignment changed");
_Static_assert(OP_SET_LIMIT == 59 && OP_SET_CACHE_CONFIG == 60 &&
               OP_SET_SHARED_MEM_CONFIG == 61 && OP_STREAM_COPY_ATTRIBUTES == 62 &&
               OP_STREAM_GET_ATTRIBUTE == 63 && OP_STREAM_SET_ATTRIBUTE == 64 &&
               OP_MEMSET_3D == 65 && OP_MEMSET_3D_ASYNC == 66 &&
               OP_FUNCTION_SET_SHARED_CONFIG == 67 && OP_OCCUPANCY_FLAGS == 68 &&
               OP_OCCUPANCY_POTENTIAL == 69 && OP_UPLOAD_LIBRARY == 70 &&
               OP_LIBRARY_COUNT == 71 && OP_LIBRARY_KERNEL_NAME == 72 && OP_MODULE_GET_GLOBAL == 73 && OP_SET_DEVICE_FLAGS == 74 && OP_DEVICE_DEFAULT_POOL == 75 &&
               OP_ALLOC_ASYNC == 85 && OP_ALLOC_FROM_POOL_ASYNC == 86 &&
               OP_FREE_ASYNC == 87 && OP_GRAPH == 88 && OP_GRAPH_MEM_GET == 89 &&
               OP_GRAPH_MEM_SET == 90 && OP_GRAPH_MEM_TRIM == 91 &&
               OP_FUNCTION_INFO == 92 && OP_IPC_GET_MEM_HANDLE == 93 &&
               OP_IPC_OPEN_MEM_HANDLE == 94 && OP_IPC_CLOSE_MEM_HANDLE == 95 &&
               OP_POOL_EXPORT_HANDLE == 96 && OP_POOL_IMPORT_HANDLE == 97 &&
               OP_POOL_EXPORT_POINTER == 98 && OP_POOL_IMPORT_POINTER == 99 &&
               OP_MEMSET_TYPED == 100 && OP_MEMSET_TYPED_ASYNC == 101 &&
               OP_MEMSET_2D_TYPED == 102 && OP_MEMSET_2D_TYPED_ASYNC == 103 &&
               OP__COUNT == 104,
               "compatibility expansion opcode assignment changed");

_Static_assert(GRAPH_CREATE==1 && GRAPH_INSTANTIATE==8 && GRAPH_LAUNCH==10 &&
               GRAPH_CLONE==21 && GRAPH_EXEC_UPDATE==23 && GRAPH_CAPTURE_BEGIN==24 &&
               GRAPH_CAPTURE_ADD==25 && GRAPH_CAPTURE_END==26 && GRAPH_CAPTURE_ABORT==27 &&
               GRAPH_CAPTURE_BEGIN_TO_GRAPH==28 && GRAPH_CAPTURE_DEPENDENCIES==29 &&
               GRAPH_ADD_CHILD==30 && GRAPH_EXEC_SET_CHILD==31 &&
               GRAPH_ADD_MEM_ALLOC==32 && GRAPH_ADD_MEM_FREE==33 && GRAPH_UPLOAD==34 &&
               GRAPH_CAPTURE_ALLOW_ALLOC==35,
               "graph command wire assignments changed");

static int test_hello(void)
{
    CorexHello original = {
        .server_major = 1,
        .server_minor = 1,
        .backend_id = CRX_BACKEND_COREX,
        .backend_version = 4400,
        .device_count = 1,
        .device_profile_id = CRX_DEVICE_PROFILE_COREX_GENERIC,
        .capability_count = 2,
        .capabilities = {CRX_CAP_DEVICE_INFO, CRX_CAP_LINEAR_MEMORY},
    };
    static const unsigned char prefix[] = {
        0x43, 0x52, 0x58, 0x39, 0, 0, 0, 3,
        0, 0, 0, 1, 0, 0, 0, 1,
    };
    unsigned char wire[CRX_HELLO_MAX_BYTES];
    uint32_t length = 0;
    CorexHello decoded;
    if (corex_protocol_encode_hello(wire, &original, &length) != 0 ||
        length != 52 || memcmp(wire, prefix, sizeof(prefix)) != 0 ||
        corex_protocol_decode_hello(wire, length, &decoded) != 0 ||
        decoded.backend_version != 4400 || decoded.capability_count != 2 ||
        decoded.capabilities[1] != CRX_CAP_LINEAR_MEMORY)
        return -1;
    if (corex_protocol_decode_hello(wire, length - 1, &decoded) == 0)
        return -1;
    wire[43] = 3; /* count now exceeds the encoded list */
    if (corex_protocol_decode_hello(wire, length, &decoded) == 0)
        return -1;
    wire[43] = 2;
    memcpy(wire + 48, wire + 44, 4); /* duplicate capability */
    if (corex_protocol_decode_hello(wire, length, &decoded) == 0)
        return -1;
    return 0;
}

int main(void)
{
    static const unsigned char expected_request[] = {
        0x43, 0x52, 0x58, 0x39, 0x00, 0x00, 0x00, 0x03,
        0x00, 0x00, 0x00, 0x01, 0x01, 0x02, 0x03, 0x04,
        0x00, 0x00, 0x00, 0x08,
    };
    static const unsigned char expected_response[] = {
        0x43, 0x52, 0x58, 0x39, 0x00, 0x00, 0x00, 0x03,
        0x00, 0x00, 0x00, 0x1a, 0x01, 0x02, 0x03, 0x04,
        0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x04,
    };
    static const unsigned char expected_scalars[] = {
        0x89, 0xab, 0xcd, 0xef,
        0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef,
    };

    unsigned char request[CRX_REQUEST_HEADER_BYTES];
    unsigned char response[CRX_RESPONSE_HEADER_BYTES];
    unsigned char scalars[sizeof(expected_scalars)];
    size_t position = 0;

    corex_protocol_encode_request_header(request, OP_ALLOC, 0x01020304u, 8);
    corex_protocol_encode_response_header(
        response, OP_GET_DEVICE_INFO, 0x01020304u, ST_METADATA_ERROR, 4);
    corex_protocol_write_u32(scalars, &position, 0x89abcdefu);
    corex_protocol_write_u64(scalars, &position, 0x0123456789abcdefULL);

    if (memcmp(request, expected_request, sizeof(request)) != 0 ||
        memcmp(response, expected_response, sizeof(response)) != 0 ||
        memcmp(scalars, expected_scalars, sizeof(scalars)) != 0)
        return 1;

    CorexProtocolRequestHeader request_header;
    CorexProtocolResponseHeader response_header;
    if (corex_protocol_decode_request_header(
            request, sizeof(request), &request_header) != 0 ||
        corex_protocol_decode_response_header(
            response, sizeof(response), &response_header) != 0)
        return 2;
    if (request_header.opcode != OP_ALLOC ||
        request_header.request_id != 0x01020304u ||
        request_header.payload_length != 8 ||
        response_header.opcode != OP_GET_DEVICE_INFO ||
        response_header.status != ST_METADATA_ERROR ||
        response_header.payload_length != 4)
        return 3;

    if (corex_protocol_decode_request_header(
            request, sizeof(request) - 1, &request_header) == 0)
        return 4;
    request[0] = 0;
    if (corex_protocol_decode_request_header(
            request, sizeof(request), &request_header) == 0)
        return 5;

    position = 0;
    uint32_t value32 = 0;
    uint64_t value64 = 0;
    if (corex_protocol_take_u32(
            scalars, sizeof(scalars), &position, &value32) != 0 ||
        corex_protocol_take_u64(
            scalars, sizeof(scalars), &position, &value64) != 0 ||
        value32 != 0x89abcdefu || value64 != 0x0123456789abcdefULL)
        return 6;
    if (corex_protocol_take_u32(
            scalars, sizeof(scalars), &position, &value32) == 0)
        return 7;
    if (test_hello() != 0)
        return 8;

    printf("M1_S3_PROTOCOL_GOLDEN=PASS\n");
    printf("M1_S3_PROTOCOL_BOUNDED_DECODE=PASS\n");
    printf("M1_S3_PROTOCOL_OPCODES_1_26=PASS\n");
    printf("M2_S2_HELLO_CODEC=PASS\n");
    return 0;
}
