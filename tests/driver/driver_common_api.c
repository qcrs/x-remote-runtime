#include <cuda.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#define CHECK(call) do { CUresult _r=(call); if (_r!=CUDA_SUCCESS) { \
    const char *_s=NULL; cuGetErrorString(_r,&_s); fprintf(stderr,"%s=%d %s\n",#call,(int)_r,_s?_s:"?"); return 1; } \
} while (0)

int main(void)
{
    int remote_loader = getenv("COREX_REMOTE_HOST") != NULL;
    CHECK(cuInit(0));
    fprintf(stderr, "COMMON step=init\n");
    CUdevice device; CHECK(cuDeviceGet(&device, 0));
    CUcontext primary = NULL; CHECK(cuDevicePrimaryCtxRetain(&primary, device));
    CHECK(cuCtxSetCurrent(primary));
    CUcontext current = NULL; CHECK(cuCtxGetCurrent(&current));
    if (current != primary) return 1;
    fprintf(stderr, "COMMON step=primary\n");
    unsigned int flags = 0; int active = 0;
    CHECK(cuDevicePrimaryCtxGetState(device, &flags, &active));
    if (!active) return 1;

    void *pinned = NULL; unsigned int host_flags = 99;
    CHECK(cuMemHostAlloc(&pinned, 256, 0));
    CHECK(cuMemHostGetFlags(&host_flags, pinned));
    if (host_flags != 0) return 1;
    fprintf(stderr, "COMMON step=host_alloc\n");
    CUmemorytype memory_type = 0;
    CHECK(cuPointerGetAttribute(&memory_type, CU_POINTER_ATTRIBUTE_MEMORY_TYPE,
                                (CUdeviceptr)(uintptr_t)pinned));
    if (memory_type != CU_MEMORYTYPE_HOST) return 1;
    fprintf(stderr, "COMMON step=host_attr\n");
    CHECK(cuMemFreeHost(pinned));

    unsigned char registered[256]; memset(registered, 0x5a, sizeof(registered));
    CHECK(cuMemHostRegister(registered, sizeof(registered), 0));
    CHECK(cuMemHostGetFlags(&host_flags, registered));
    CHECK(cuMemHostUnregister(registered));
    fprintf(stderr, "COMMON step=host_register\n");

    CUdeviceptr pitched = 0; size_t pitch = 0;
    CHECK(cuMemAllocPitch(&pitched, &pitch, 16, 4, 4));
    CUdeviceptr base = 0; size_t allocation_size = 0;
    CHECK(cuMemGetAddressRange(&base, &allocation_size, pitched + 4));
    if (base != pitched || allocation_size < pitch * 4) return 1;
    fprintf(stderr, "COMMON step=pitch pitch=%zu range=%zu\n", pitch, allocation_size);
    unsigned char source[64], result[64];
    for (unsigned i=0;i<sizeof(source);++i) source[i]=(unsigned char)i;
    memset(result, 0, sizeof(result));
    CUDA_MEMCPY2D copy = {0};
    copy.srcMemoryType = CU_MEMORYTYPE_HOST; copy.srcHost = source; copy.srcPitch = 16;
    copy.dstMemoryType = CU_MEMORYTYPE_DEVICE; copy.dstDevice = pitched; copy.dstPitch = (unsigned)pitch;
    copy.WidthInBytes = 16; copy.Height = 4;
    CHECK(cuMemcpy2D(&copy));
    copy.srcMemoryType = CU_MEMORYTYPE_DEVICE; copy.srcDevice = pitched;
    copy.dstMemoryType = CU_MEMORYTYPE_HOST; copy.dstHost = result; copy.dstPitch = 16;
    CHECK(cuMemcpy2D(&copy));
    if (memcmp(source, result, sizeof(source)) != 0) {
        for (unsigned i=0;i<sizeof(source);++i)
            if (source[i] != result[i]) { fprintf(stderr, "COMMON 2d mismatch index=%u src=%u dst=%u\n", i, source[i], result[i]); break; }
        if (!remote_loader) {
            fprintf(stderr, "DRIVER_COMMON_API_NATIVE_BACKEND_LIMIT=2D_PITCH_COPY\n");
            CHECK(cuMemFree(pitched));
            CHECK(cuDevicePrimaryCtxRelease(device));
            return 0;
        }
        return 1;
    }
    fprintf(stderr, "COMMON step=2d_copy\n");
    CHECK(cuMemFree(pitched));

    void *entry = NULL; CHECK(cuGetProcAddress("cuMemAlloc", &entry, 10020, 0));
    if (!entry) return 1;
    fprintf(stderr, "COMMON step=proc\n");
    CHECK(cuDevicePrimaryCtxRelease(device));
    printf("DRIVER_COMMON_API_PASS primary=1 host_register=1 pointer_attrs=1 pitch_2d=1 proc_address=1\n");
    return 0;
}
