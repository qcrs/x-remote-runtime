#include <cuda.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(call) do { \
    CUresult _r = (call); \
    if (_r != CUDA_SUCCESS) { \
        const char *_s = NULL; cuGetErrorString(_r, &_s); \
        fprintf(stderr, "%s failed: %d %s\n", #call, (int)_r, _s ? _s : "?"); \
        return 1; \
    } \
} while (0)

static unsigned char *read_image(const char *path, size_t *size_out)
{
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    if (fseek(file, 0, SEEK_END) != 0) { fclose(file); return NULL; }
    long size = ftell(file);
    if (size <= 0 || fseek(file, 0, SEEK_SET) != 0) { fclose(file); return NULL; }
    unsigned char *image = (unsigned char *)malloc((size_t)size);
    if (!image || fread(image, 1, (size_t)size, file) != (size_t)size) {
        free(image); fclose(file); return NULL;
    }
    fclose(file); *size_out = (size_t)size; return image;
}

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "usage: %s <cubin>\n", argv[0]); return 2; }
    int remote_loader = getenv("COREX_REMOTE_HOST") != NULL;
    CHECK(cuInit(0));
    int version = 0, count = 0;
    CHECK(cuDriverGetVersion(&version));
    CHECK(cuDeviceGetCount(&count));
    if (count < 1) return 1;
    CUdevice device = -1; char name[128]; size_t total = 0; int warp = 0;
    CHECK(cuDeviceGet(&device, 0));
    CHECK(cuDeviceGetName(name, (int)sizeof(name), device));
    CHECK(cuDeviceTotalMem(&total, device));
    CHECK(cuDeviceGetAttribute(&warp, CU_DEVICE_ATTRIBUTE_WARP_SIZE, device));

    CUcontext context = NULL;
    CHECK(cuCtxCreate(&context, 0, device));
    CUdeviceptr input = 0, output = 0;
    CHECK(cuMemAlloc(&input, 256)); CHECK(cuMemAlloc_v2(&output, 256));
    unsigned char host[256], result[256];
    for (unsigned i = 0; i < sizeof(host); ++i) host[i] = (unsigned char)i;
    memset(result, 0, sizeof(result));
    CHECK(cuMemcpyHtoD(input, host, sizeof(host)));
    CUstream stream = NULL; CUevent event = NULL;
    CHECK(cuStreamCreate(&stream, CU_STREAM_NON_BLOCKING));
    CHECK(cuEventCreate(&event, CU_EVENT_DEFAULT));
    CHECK(cuMemcpyDtoDAsync(output, input, sizeof(host), stream));

    size_t image_size = 0; unsigned char *image = read_image(argv[1], &image_size);
    if (!image || image_size == 0) return 1;
    CUmodule module = NULL; CUfunction function = NULL;
    CHECK(cuModuleLoadData(&module, image));
    CHECK(cuModuleGetFunction(&function, module, "driver_add"));
    unsigned int n = 256;
    void *args[] = { &output, &n };
    CHECK(cuLaunchKernel(function, 1, 1, 1, 256, 1, 1, 0, stream, args, NULL));
    CHECK(cuEventRecord(event, stream));
    CHECK(cuEventSynchronize(event));
    CHECK(cuMemcpyDtoH(result, output, sizeof(result)));
    for (unsigned i = 0; i < sizeof(result); ++i)
        if (result[i] != (unsigned char)(host[i] + 1u)) return 1;
    CHECK(cuEventQuery(event));
    CHECK(cuStreamSynchronize(stream));
    CHECK(cuModuleUnload(module));
    if (remote_loader && cuModuleGetFunction(&function, module, "driver_add") != CUDA_ERROR_INVALID_HANDLE)
        return 1;
    free(image);
    CHECK(cuEventDestroy(event));
    if (remote_loader && cuEventQuery(event) != CUDA_ERROR_INVALID_HANDLE) return 1;
    CHECK(cuStreamDestroy(stream));
    if (remote_loader && cuStreamQuery(stream) != CUDA_ERROR_INVALID_HANDLE) return 1;
    CHECK(cuMemFree(input)); CHECK(cuMemFree_v2(output));
    CHECK(cuCtxPopCurrent(&context));
    CHECK(cuCtxDestroy(context));
    printf("DRIVER_SHIM_PASS version=%d device=%s total=%zu warp=%d\n",
           version, name, total, warp);
    return 0;
}
