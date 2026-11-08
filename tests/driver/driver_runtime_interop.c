#include <cuda.h>
#include <cuda_runtime_api.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#define RC(call) do { cudaError_t _r = (call); if (_r != cudaSuccess) { \
    fprintf(stderr, "%s failed: %d\n", #call, (int)_r); return 1; } } while (0)
#define DC(call) do { CUresult _r = (call); if (_r != CUDA_SUCCESS) { \
    fprintf(stderr, "%s failed: %d\n", #call, (int)_r); return 1; } } while (0)

static unsigned char *read_image(const char *path, size_t *size_out)
{
    FILE *file = fopen(path, "rb"); if (!file) return NULL;
    fseek(file, 0, SEEK_END); long size = ftell(file); fseek(file, 0, SEEK_SET);
    if (size <= 0) { fclose(file); return NULL; }
    unsigned char *image = (unsigned char *)malloc((size_t)size);
    if (!image || fread(image, 1, (size_t)size, file) != (size_t)size) {
        free(image); fclose(file); return NULL;
    }
    fclose(file); *size_out = (size_t)size; return image;
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    DC(cuInit(0));
    size_t image_size = 0; unsigned char *image = read_image(argv[1], &image_size);
    if (!image) return 1;

    unsigned char host[256], out[256];
    for (unsigned i = 0; i < sizeof(host); ++i) host[i] = (unsigned char)i;
    memset(out, 0, sizeof(out));
    void *runtime_ptr = NULL;
    RC(cudaMalloc(&runtime_ptr, sizeof(host)));
    RC(cudaMemcpy(runtime_ptr, host, sizeof(host), cudaMemcpyHostToDevice));

    CUmodule module = NULL; CUfunction function = NULL;
    DC(cuModuleLoadData(&module, image));
    DC(cuModuleGetFunction(&function, module, "driver_add"));
    unsigned int n = sizeof(host); void *args[] = { &runtime_ptr, &n };
    DC(cuLaunchKernel(function, 1, 1, 1, 256, 1, 1, 0, NULL, args, NULL));
    RC(cudaDeviceSynchronize());
    RC(cudaMemcpy(out, runtime_ptr, sizeof(out), cudaMemcpyDeviceToHost));
    for (unsigned i = 0; i < sizeof(out); ++i)
        if (out[i] != (unsigned char)(host[i] + 1u)) return 1;
    DC(cuModuleUnload(module));
    RC(cudaFree(runtime_ptr));

    CUdeviceptr driver_ptr = 0;
    DC(cuMemAlloc(&driver_ptr, sizeof(host)));
    DC(cuMemcpyHtoD(driver_ptr, host, sizeof(host)));
    RC(cudaMemcpy(out, (const void *)(uintptr_t)driver_ptr, sizeof(out), cudaMemcpyDeviceToHost));
    if (memcmp(out, host, sizeof(out)) != 0) return 1;
    DC(cuMemFree(driver_ptr));
    free(image);
    RC(cudaDeviceReset());
    puts("DRIVER_RUNTIME_INTEROP=PASS");
    return 0;
}
