#include <cuda.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(call) do { \
    CUresult result_ = (call); \
    if (result_ != CUDA_SUCCESS) { \
        fprintf(stderr, "%s result=%d expected=%d\n", #call, (int)result_, \
                (int)CUDA_SUCCESS); \
        return 1; \
    } \
} while (0)

static unsigned char *read_image(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }
    long length = ftell(file);
    if (length <= 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    unsigned char *image = (unsigned char *)malloc((size_t)length);
    if (!image || fread(image, 1, (size_t)length, file) != (size_t)length) {
        free(image);
        fclose(file);
        return NULL;
    }
    fclose(file);
    return image;
}

static int check_values(const float *actual, const float *expected, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        if (actual[i] != expected[i]) {
            fprintf(stderr, "value[%zu]=%g expected=%g\n", i,
                    actual[i], expected[i]);
            return 0;
        }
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

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <driver-cubin>\n", argv[0]);
        return 2;
    }
    CHECK(cuInit(0));
    CUdevice device;
    CUcontext context = NULL;
    CHECK(cuDeviceGet(&device, 0));
    CHECK(cuCtxCreate(&context, 0, device));

    unsigned char *image = read_image(argv[1]);
    if (!image) {
        fprintf(stderr, "could not read driver image: %s\n", argv[1]);
        return 1;
    }
    CUmodule module = NULL;
    CHECK(cuModuleLoadData(&module, image));
    free(image);
    CUfunction function = NULL;
    CHECK(cuModuleGetFunction(&function, module, "driver_legacy_scale"));

    CUdeviceptr device_data = 0;
    CHECK(cuMemAlloc(&device_data, 8 * sizeof(float)));
    CHECK(cuFuncSetBlockShape(function, 4, 1, 1));
    CHECK(cuFuncSetSharedSize(function, 0));
    CHECK(cuParamSetSize(function,
        (unsigned int)(sizeof(device_data) + sizeof(unsigned int) + sizeof(float))));
    CHECK(cuParamSetv(function, 0, &device_data, sizeof(device_data)));
    CHECK(cuParamSeti(function, (int)sizeof(device_data), 4));
    CHECK(cuParamSetf(function,
        (int)(sizeof(device_data) + sizeof(unsigned int)), 2.0f));

    float input[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    float output[8] = {0};
    const float first_expected[4] = {2, 4, 6, 8};
    CHECK(cuMemcpyHtoD(device_data, input, 4 * sizeof(float)));
    CHECK(cuLaunch(function));
    CHECK(cuMemcpyDtoH(output, device_data, 4 * sizeof(float)));
    if (!check_values(output, first_expected, 4))
        return 1;

    CHECK(cuParamSeti(function, (int)sizeof(device_data), 8));
    CHECK(cuMemcpyHtoD(device_data, input, sizeof(input)));
    CHECK(cuLaunchGrid(function, 2, 1));
    CHECK(cuMemcpyDtoH(output, device_data, sizeof(output)));
    const float all_expected[8] = {2, 4, 6, 8, 10, 12, 14, 16};
    if (!check_values(output, all_expected, 8))
        return 1;

    CUstream stream = NULL;
    CHECK(cuStreamCreate(&stream, CU_STREAM_DEFAULT));
    CHECK(cuMemcpyHtoD(device_data, input, sizeof(input)));
    CHECK(cuLaunchGridAsync(function, 2, 1, stream));
    CHECK(cuStreamSynchronize(stream));
    CHECK(cuMemcpyDtoH(output, device_data, sizeof(output)));
    if (!check_values(output, all_expected, 8))
        return 1;

    if (cuParamSeti(function, -1, 0) != CUDA_ERROR_INVALID_VALUE ||
        cuParamSetv(function, 16, NULL, 1) != CUDA_ERROR_INVALID_VALUE ||
        cuLaunchGrid(function, 0, 1) != CUDA_ERROR_INVALID_VALUE) {
        fprintf(stderr, "legacy launch invalid-argument checks failed\n");
        return 1;
    }
#ifndef COREX_ENTRY_NATIVE_PROBE
    if (!check_proc("cuFuncSetBlockShape", (void *)cuFuncSetBlockShape) ||
        !check_proc("cuFuncSetSharedSize", (void *)cuFuncSetSharedSize) ||
        !check_proc("cuParamSetSize", (void *)cuParamSetSize) ||
        !check_proc("cuParamSetf", (void *)cuParamSetf) ||
        !check_proc("cuParamSeti", (void *)cuParamSeti) ||
        !check_proc("cuParamSetv", (void *)cuParamSetv) ||
        !check_proc("cuLaunch", (void *)cuLaunch) ||
        !check_proc("cuLaunchGrid", (void *)cuLaunchGrid) ||
        !check_proc("cuLaunchGridAsync", (void *)cuLaunchGridAsync))
        return 1;
#endif

    puts("DRIVER_LEGACY_LAUNCH_PASS block=1 shared=1 param_size=1 param_v=1 param_i=1 param_f=1 launch=1 grid=1 grid_async=1 invalid=1 proc=1");
    fflush(stdout);
    fflush(stderr);
    _Exit(0);
}
