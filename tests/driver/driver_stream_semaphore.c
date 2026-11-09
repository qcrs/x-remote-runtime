#include <cuda.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif

#define CHECK(call) do { \
    CUresult _result = (call); \
    if (_result != CUDA_SUCCESS) { \
        const char *_message = NULL; \
        cuGetErrorString(_result, &_message); \
        fprintf(stderr, "%s failed: %d %s\n", #call, (int)_result, \
                _message ? _message : "?"); \
        return 1; \
    } \
} while (0)

#define STAGE(name) do { \
    fprintf(stderr, "DRIVER_STREAM_MEM_OPS_STAGE=%s\n", name); \
    fflush(stderr); \
} while (0)

static int expect_capability_result(const char *name, CUresult result,
                                    int supported)
{
    CUresult expected = supported ? CUDA_SUCCESS : CUDA_ERROR_NOT_SUPPORTED;
    if (result == expected)
        return 1;
    fprintf(stderr, "%s returned %d, expected %d (capability=%d)\n",
            name, (int)result, (int)expected, supported);
    return 0;
}

static int check_value32(CUdeviceptr pointer, uint32_t expected)
{
    uint32_t actual = 0;
    CUresult result = cuMemcpyDtoH(&actual, pointer, sizeof(actual));
    if (result != CUDA_SUCCESS || actual != expected) {
        fprintf(stderr, "32-bit result=%d value=0x%08x expected=0x%08x\n",
                (int)result, actual, expected);
        return 0;
    }
    return 1;
}

static int check_value64(CUdeviceptr pointer, uint64_t expected)
{
    uint64_t actual = 0;
    CUresult result = cuMemcpyDtoH(&actual, pointer, sizeof(actual));
    if (result != CUDA_SUCCESS || actual != expected) {
        fprintf(stderr, "64-bit result=%d value=0x%016llx expected=0x%016llx\n",
                (int)result, (unsigned long long)actual,
                (unsigned long long)expected);
        return 0;
    }
    return 1;
}

#ifndef COREX_ENTRY_NATIVE_PROBE
static int check_proc(const char *name, void *expected)
{
    void *actual = NULL;
    CUresult result = cuGetProcAddress(name, &actual, 12000, 0);
    if (result != CUDA_SUCCESS || actual != expected) {
        fprintf(stderr, "cuGetProcAddress(%s) result=%d match=%d\n",
                name, (int)result, actual == expected);
        return 0;
    }
    return 1;
}
#endif

int main(void)
{
    STAGE("init");
    CHECK(cuInit(0));
    CUdevice device = -1;
    CHECK(cuDeviceGet(&device, 0));

    int stream_ops = 0;
    int stream_ops_64 = 0;
    CHECK(cuDeviceGetAttribute(&stream_ops,
                               CU_DEVICE_ATTRIBUTE_CAN_USE_STREAM_MEM_OPS,
                               device));
    CHECK(cuDeviceGetAttribute(&stream_ops_64,
                               CU_DEVICE_ATTRIBUTE_CAN_USE_64_BIT_STREAM_MEM_OPS,
                               device));
    fprintf(stderr, "DRIVER_STREAM_MEM_OPS_CAPS stream_ops=%d stream_ops_64=%d\n",
            stream_ops, stream_ops_64);
    fflush(stderr);

    STAGE("context-and-allocation");
    CUcontext context = NULL;
    CHECK(cuCtxCreate(&context, 0, device));
    CUdeviceptr allocation = 0;
    CHECK(cuMemAlloc(&allocation, 128));
    CUstream wait_stream = NULL;
    CUstream signal_stream = NULL;
    CHECK(cuStreamCreate(&wait_stream, CU_STREAM_NON_BLOCKING));
    CHECK(cuStreamCreate(&signal_stream, CU_STREAM_NON_BLOCKING));

    const uint32_t value32 = UINT32_C(0x52a17c39);
    const uint64_t value64 = UINT64_C(0x91b2c3d4e5f60718);
    CHECK(cuMemsetD8(allocation, 0, 128));
    STAGE("write32-call");
    CUresult write32 = cuStreamWriteValue32(signal_stream, allocation, value32,
                                            CU_STREAM_WRITE_VALUE_DEFAULT);
    if (!expect_capability_result("cuStreamWriteValue32", write32, stream_ops))
        return 1;
    if (stream_ops) {
        STAGE("write32-sync");
        CHECK(cuStreamSynchronize(signal_stream));
    }
    STAGE("wait32-call");
    CUresult wait32 = cuStreamWaitValue32(wait_stream, allocation, value32,
                                          CU_STREAM_WAIT_VALUE_EQ);
    if (!expect_capability_result("cuStreamWaitValue32", wait32, stream_ops))
        return 1;
    if (stream_ops) {
        STAGE("wait32-sync");
        CHECK(cuStreamSynchronize(wait_stream));
        if (!check_value32(allocation, value32))
            return 1;
    }

    CUstreamBatchMemOpParams batch32[2];
    memset(batch32, 0, sizeof(batch32));
    batch32[0].writeValue.operation = CU_STREAM_MEM_OP_WRITE_VALUE_32;
    batch32[0].writeValue.address = allocation + 16;
    batch32[0].writeValue.value = value32;
    batch32[0].writeValue.flags = CU_STREAM_WRITE_VALUE_DEFAULT;
    batch32[1].waitValue.operation = CU_STREAM_MEM_OP_WAIT_VALUE_32;
    batch32[1].waitValue.address = allocation + 16;
    batch32[1].waitValue.value = value32;
    batch32[1].waitValue.flags = CU_STREAM_WAIT_VALUE_EQ;
    STAGE("batch32-call");
    CUresult batch32_result = cuStreamBatchMemOp(wait_stream, 2, batch32, 0);
    if (!expect_capability_result("cuStreamBatchMemOp(32-bit)",
                                  batch32_result, stream_ops))
        return 1;
    if (stream_ops) {
        STAGE("batch32-sync");
        CHECK(cuStreamSynchronize(wait_stream));
        if (!check_value32(allocation + 16, value32))
            return 1;
    }

    STAGE("write64-call");
    CUresult write64 = cuStreamWriteValue64(signal_stream, allocation + 32,
                                            value64,
                                            CU_STREAM_WRITE_VALUE_DEFAULT);
    if (!expect_capability_result("cuStreamWriteValue64", write64,
                                  stream_ops_64))
        return 1;
    if (stream_ops_64) {
        CHECK(cuStreamSynchronize(signal_stream));
    }
    STAGE("wait64-call");
    CUresult wait64 = cuStreamWaitValue64(wait_stream, allocation + 32,
                                          value64, CU_STREAM_WAIT_VALUE_EQ);
    if (!expect_capability_result("cuStreamWaitValue64", wait64,
                                  stream_ops_64))
        return 1;
    if (stream_ops_64) {
        STAGE("wait64-sync");
        CHECK(cuStreamSynchronize(wait_stream));
        if (!check_value64(allocation + 32, value64))
            return 1;
    }

    CUstreamBatchMemOpParams batch64[2];
    memset(batch64, 0, sizeof(batch64));
    batch64[0].writeValue.operation = CU_STREAM_MEM_OP_WRITE_VALUE_64;
    batch64[0].writeValue.address = allocation + 48;
    batch64[0].writeValue.value64 = value64;
    batch64[0].writeValue.flags = CU_STREAM_WRITE_VALUE_DEFAULT;
    batch64[1].waitValue.operation = CU_STREAM_MEM_OP_WAIT_VALUE_64;
    batch64[1].waitValue.address = allocation + 48;
    batch64[1].waitValue.value64 = value64;
    batch64[1].waitValue.flags = CU_STREAM_WAIT_VALUE_EQ;
    STAGE("batch64-call");
    CUresult batch64_result = cuStreamBatchMemOp(wait_stream, 2, batch64, 0);
    if (!expect_capability_result("cuStreamBatchMemOp(64-bit)",
                                  batch64_result, stream_ops_64))
        return 1;
    if (stream_ops_64) {
        STAGE("batch64-sync");
        CHECK(cuStreamSynchronize(wait_stream));
        if (!check_value64(allocation + 48, value64))
            return 1;
    }

    STAGE("proc-lookup");
#ifndef COREX_ENTRY_NATIVE_PROBE
    if (!check_proc("cuStreamWaitValue32", (void *)cuStreamWaitValue32) ||
        !check_proc("cuStreamWaitValue64", (void *)cuStreamWaitValue64) ||
        !check_proc("cuStreamWriteValue32", (void *)cuStreamWriteValue32) ||
        !check_proc("cuStreamWriteValue64", (void *)cuStreamWriteValue64) ||
        !check_proc("cuStreamBatchMemOp", (void *)cuStreamBatchMemOp) ||
        !check_proc("cuStreamAttachMemAsync", (void *)cuStreamAttachMemAsync))
        return 1;
#endif

    printf("DRIVER_STREAM_MEM_OPS_PASS stream_ops=%d stream_ops_64=%d "
           "wait_write32=1 batch32=1 wait_write64=%d batch64=%d "
           "attach=managed-memory-prerequisite\n",
           stream_ops, stream_ops_64, stream_ops_64, stream_ops_64);

    STAGE("cleanup");
    CHECK(cuStreamDestroy(wait_stream));
    CHECK(cuStreamDestroy(signal_stream));
    CHECK(cuMemFree(allocation));
    CHECK(cuCtxDestroy(context));
    return 0;
}
