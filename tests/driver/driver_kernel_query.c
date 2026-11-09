#include <cuda.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif

#define REQUIRE(call) do { \
    CUresult result_ = (call); \
    if (result_ != CUDA_SUCCESS) { \
        fprintf(stderr, "%s result=%d expected=%d\n", #call, (int)result_, \
                (int)CUDA_SUCCESS); \
        return 1; \
    } \
} while (0)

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

static unsigned char *read_image(const char *path, size_t *size_out)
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
    unsigned char *image = malloc((size_t)length);
    if (!image || fread(image, 1, (size_t)length, file) != (size_t)length) {
        free(image);
        fclose(file);
        return NULL;
    }
    fclose(file);
    *size_out = (size_t)length;
    return image;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <driver-cubin>\n", argv[0]);
        return 2;
    }

    REQUIRE(cuInit(0));
    CUdevice device;
    CUcontext context = NULL;
    REQUIRE(cuDeviceGet(&device, 0));
    REQUIRE(cuCtxCreate(&context, 0, device));

    size_t image_size = 0;
    unsigned char *image = read_image(argv[1], &image_size);
    if (!image || !image_size)
        return 1;
    CUlibrary library = NULL;
    REQUIRE(cuLibraryLoadData(&library, image, NULL, NULL, 0,
                              NULL, NULL, 0));
    free(image);

    unsigned int count = 0;
    REQUIRE(cuLibraryGetKernelCount(&count, library));
    if (count == 0 || count > 32) {
        fprintf(stderr, "library kernel count=%u\n", count);
        return 1;
    }
    CUkernel kernels[32] = {0};
    REQUIRE(cuLibraryEnumerateKernels(kernels, count, library));

    CUkernel kernel = NULL;
    REQUIRE(cuLibraryGetKernel(&kernel, library, "driver_add"));
    CUmodule module = NULL;
    REQUIRE(cuLibraryGetModule(&module, library));
    CUfunction function_from_kernel = NULL;
    REQUIRE(cuKernelGetFunction(&function_from_kernel, kernel));
    CUfunction function_from_module = NULL;
    REQUIRE(cuModuleGetFunction(&function_from_module, module, "driver_add"));
    CUlibrary library_from_kernel = NULL;
    REQUIRE(cuKernelGetLibrary(&library_from_kernel, kernel));
    CUkernel kernel_from_library = NULL;
    REQUIRE(cuLibraryGetKernel(&kernel_from_library, library_from_kernel,
                               "driver_add"));

    const char *name = NULL;
    REQUIRE(cuKernelGetName(&name, kernel));
    if (!name || strcmp(name, "driver_add") != 0) {
        fprintf(stderr, "kernel name=%s expected=driver_add\n",
                name ? name : "NULL");
        return 1;
    }
    const char *name_from_library = NULL;
    REQUIRE(cuKernelGetName(&name_from_library, kernel_from_library));
    if (!name_from_library || strcmp(name_from_library, "driver_add") != 0) {
        fprintf(stderr, "kernel from returned library name=%s expected=driver_add\n",
                name_from_library ? name_from_library : "NULL");
        return 1;
    }

    int function_attribute = -1;
    REQUIRE(cuFuncGetAttribute(&function_attribute,
        CU_FUNC_ATTRIBUTE_MAX_THREADS_PER_BLOCK, function_from_kernel));
    REQUIRE(cuFuncGetAttribute(&function_attribute,
        CU_FUNC_ATTRIBUTE_MAX_THREADS_PER_BLOCK, function_from_module));

    size_t offset = SIZE_MAX, size = 0;
    REQUIRE(cuKernelGetParamInfo(kernel, 0, &offset, &size));
    if (offset != 0 || size != sizeof(void *)) {
        fprintf(stderr, "param[0] offset=%zu size=%zu\n", offset, size);
        return 1;
    }
    REQUIRE(cuKernelGetParamInfo(kernel, 1, &offset, &size));
    if (offset != sizeof(void *) || size != sizeof(unsigned int)) {
        fprintf(stderr, "param[1] offset=%zu size=%zu\n", offset, size);
        return 1;
    }
    CUresult out_of_range = cuKernelGetParamInfo(kernel, 2, &offset, &size);
    if (out_of_range != CUDA_SUCCESS ||
        offset != sizeof(void *) || size != sizeof(unsigned int)) {
        fprintf(stderr, "out-of-range parameter query result=%d offset=%zu "
                "size=%zu expected=%d/%zu/%zu\n", (int)out_of_range,
                offset, size, (int)CUDA_SUCCESS, sizeof(void *),
                sizeof(unsigned int));
        _Exit(1);
    }
    printf("DRIVER_KERNEL_PARAM_OOR=SUCCESS offset=%zu size=%zu\n", offset, size);
    fflush(stdout);

    int kernel_attribute = -1;
    CUresult kernel_attribute_result = cuKernelGetAttribute(&kernel_attribute,
        CU_FUNC_ATTRIBUTE_MAX_THREADS_PER_BLOCK, kernel, device);
    if (kernel_attribute_result != CUDA_ERROR_NOT_SUPPORTED) {
        fprintf(stderr, "cuKernelGetAttribute result=%d expected=%d\n",
                (int)kernel_attribute_result, (int)CUDA_ERROR_NOT_SUPPORTED);
        _Exit(1);
    }
    CUresult set_cache = cuKernelSetCacheConfig(kernel,
        CU_FUNC_CACHE_PREFER_NONE, device);
    if (set_cache != CUDA_ERROR_NOT_SUPPORTED) {
        fprintf(stderr, "cuKernelSetCacheConfig result=%d expected=%d\n",
                (int)set_cache, (int)CUDA_ERROR_NOT_SUPPORTED);
        _Exit(1);
    }
    CUresult set_attribute = cuKernelSetAttribute(
        CU_FUNC_ATTRIBUTE_MAX_DYNAMIC_SHARED_SIZE_BYTES, 0, kernel, device);
    if (set_attribute != CUDA_ERROR_NOT_SUPPORTED) {
        fprintf(stderr, "cuKernelSetAttribute result=%d expected=%d\n",
                (int)set_attribute, (int)CUDA_ERROR_NOT_SUPPORTED);
        return 1;
    }

    if (!check_proc("cuLibraryGetModule", (void *)cuLibraryGetModule) ||
        !check_proc("cuKernelGetFunction", (void *)cuKernelGetFunction) ||
        !check_proc("cuKernelGetLibrary", (void *)cuKernelGetLibrary) ||
        !check_proc("cuKernelGetAttribute", (void *)cuKernelGetAttribute) ||
        !check_proc("cuKernelSetAttribute", (void *)cuKernelSetAttribute) ||
        !check_proc("cuKernelSetCacheConfig", (void *)cuKernelSetCacheConfig) ||
        !check_proc("cuKernelGetName", (void *)cuKernelGetName) ||
        !check_proc("cuKernelGetParamInfo", (void *)cuKernelGetParamInfo))
        return 1;

    printf("DRIVER_KERNEL_QUERY_PASS count=%u identity=1 name=1 params=1 attributes=1 proc=1\n",
           count);
    puts("DRIVER_KERNEL_GET_ATTRIBUTE=BACKEND_UNSUPPORTED result=801");
    puts("DRIVER_KERNEL_SET_ATTRIBUTE=BACKEND_UNSUPPORTED result=801");
    puts("DRIVER_KERNEL_SET_CACHE_CONFIG=BACKEND_UNSUPPORTED result=801");
    fflush(stdout);
    fflush(stderr);
    /* Native CoreX CUlibrary unload can hang; process teardown owns cleanup. */
    _Exit(0);
}
