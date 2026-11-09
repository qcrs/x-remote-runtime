#include <cuda.h>

#include <stdio.h>
#include <string.h>

#define CHECK(call) do { \
    CUresult result_ = (call); \
    if (result_ != CUDA_SUCCESS) { \
        fprintf(stderr, "%s:%d: %s returned %d\n", __FILE__, __LINE__, #call, \
                (int)result_); \
        return 1; \
    } \
} while (0)

static int check_proc(const char *name, void *expected)
{
    void *function = NULL;
    CUresult result = cuGetProcAddress(name, &function, 12000, 0);
    if (result != CUDA_SUCCESS || function != expected) {
        fprintf(stderr, "cuGetProcAddress(%s) result=%d function=%p expected=%p\n",
                name, (int)result, function, expected);
        return 0;
    }
    return 1;
}

static int check_proc_available(const char *name)
{
    void *function = NULL;
    CUresult result = cuGetProcAddress(name, &function, 12000, 0);
    if (result != CUDA_SUCCESS || function == NULL) {
        fprintf(stderr, "cuGetProcAddress(%s) result=%d function=%p\n",
                name, (int)result, function);
        return 0;
    }
    return 1;
}

static int check_linear(const unsigned char *bytes, size_t size,
                        size_t fill_bytes, unsigned int value,
                        unsigned int element_size)
{
    const unsigned char *pattern = (const unsigned char *)&value;
    for (size_t i = 0; i < size; ++i) {
        unsigned char expected = i < fill_bytes ? pattern[i % element_size] : 0xa5;
        if (bytes[i] != expected) {
            fprintf(stderr, "linear mismatch byte=%zu got=%02x expected=%02x\n",
                    i, bytes[i], expected);
            return 0;
        }
    }
    return 1;
}

static int check_2d(const unsigned char *bytes, size_t pitch, size_t width_bytes,
                    size_t height, unsigned int value, unsigned int element_size)
{
    const unsigned char *pattern = (const unsigned char *)&value;
    for (size_t y = 0; y < height; ++y) {
        for (size_t x = 0; x < pitch; ++x) {
            unsigned char expected = x < width_bytes
                ? pattern[x % element_size] : 0xa5;
            if (bytes[y * pitch + x] != expected) {
                fprintf(stderr,
                        "2d mismatch row=%zu byte=%zu got=%02x expected=%02x\n",
                        y, x, bytes[y * pitch + x], expected);
                return 0;
            }
        }
    }
    return 1;
}

static int reset_buffer(CUdeviceptr device, unsigned char *host, size_t size)
{
    memset(host, 0xa5, size);
    CUresult result = cuMemcpyHtoD(device, host, size);
    if (result != CUDA_SUCCESS) {
        fprintf(stderr, "cuMemcpyHtoD reset returned %d\n", (int)result);
        return 0;
    }
    return 1;
}

static int read_and_check_linear(CUdeviceptr device, unsigned char *host,
                                 size_t size, size_t fill_bytes,
                                 unsigned int value, unsigned int element_size)
{
    if (cuMemcpyDtoH(host, device, size) != CUDA_SUCCESS)
        return 0;
    return check_linear(host, size, fill_bytes, value, element_size);
}

static int read_and_check_2d(CUdeviceptr device, unsigned char *host,
                             size_t size, size_t pitch, size_t width_bytes,
                             size_t height, unsigned int value,
                             unsigned int element_size)
{
    if (cuMemcpyDtoH(host, device, size) != CUDA_SUCCESS)
        return 0;
    return check_2d(host, pitch, width_bytes, height, value, element_size);
}

int main(void)
{
    const size_t size = 96;
    const size_t pitch = 24;
    const size_t height = 4;
    unsigned char initial[96], output[96];
    CUdevice device;
    CUcontext context;
    CUdeviceptr buffer;
    CUstream stream;

    CHECK(cuInit(0));
    CHECK(cuDeviceGet(&device, 0));
    CHECK(cuCtxCreate(&context, 0, device));
    CHECK(cuMemAlloc(&buffer, size));
    CHECK(cuStreamCreate(&stream, CU_STREAM_NON_BLOCKING));

    if (!check_proc("cuMemsetD16_v2", (void *)cuMemsetD16_v2) ||
        !check_proc_available("cuMemsetD16_v2_ptds") ||
        !check_proc_available("cuMemsetD16Async_ptsz") ||
        !check_proc("cuMemsetD32_v2", (void *)cuMemsetD32_v2) ||
        !check_proc_available("cuMemsetD32_v2_ptds") ||
        !check_proc_available("cuMemsetD32Async_ptsz") ||
        !check_proc("cuMemsetD2D8_v2", (void *)cuMemsetD2D8_v2) ||
        !check_proc_available("cuMemsetD2D8Async_ptsz") ||
        !check_proc("cuMemsetD2D16_v2", (void *)cuMemsetD2D16_v2) ||
        !check_proc_available("cuMemsetD2D16Async_ptsz") ||
        !check_proc("cuMemsetD2D32_v2", (void *)cuMemsetD2D32_v2) ||
        !check_proc_available("cuMemsetD2D32Async_ptsz"))
        return 1;

    if (!reset_buffer(buffer, initial, size))
        return 1;
    CHECK(cuMemsetD16(buffer, 0x1234, 4));
    if (!read_and_check_linear(buffer, output, size, 8, 0x1234, 2))
        return 1;
    if (!reset_buffer(buffer, initial, size))
        return 1;
    CHECK(cuMemsetD16Async(buffer, 0x5678, 5, stream));
    CHECK(cuStreamSynchronize(stream));
    if (!read_and_check_linear(buffer, output, size, 10, 0x5678, 2))
        return 1;

    if (!reset_buffer(buffer, initial, size))
        return 1;
    CHECK(cuMemsetD32(buffer, 0x89abcdefu, 3));
    if (!read_and_check_linear(buffer, output, size, 12, 0x89abcdefu, 4))
        return 1;
    if (!reset_buffer(buffer, initial, size))
        return 1;
    CHECK(cuMemsetD32Async(buffer, 0x76543210u, 4, stream));
    CHECK(cuStreamSynchronize(stream));
    if (!read_and_check_linear(buffer, output, size, 16, 0x76543210u, 4))
        return 1;

    if (!reset_buffer(buffer, initial, size))
        return 1;
    CHECK(cuMemsetD2D8(buffer, (unsigned int)pitch, 0x5a, 7, (unsigned int)height));
    if (!read_and_check_2d(buffer, output, size, pitch, 7, height, 0x5a, 1))
        return 1;
    if (!reset_buffer(buffer, initial, size))
        return 1;
    CHECK(cuMemsetD2D8Async(buffer, pitch, 0x3c, 9, height, stream));
    CHECK(cuStreamSynchronize(stream));
    if (!read_and_check_2d(buffer, output, size, pitch, 9, height, 0x3c, 1))
        return 1;

    if (!reset_buffer(buffer, initial, size))
        return 1;
    CHECK(cuMemsetD2D16(buffer, (unsigned int)pitch, 0x2468, 3, (unsigned int)height));
    if (!read_and_check_2d(buffer, output, size, pitch, 6, height, 0x2468, 2))
        return 1;
    if (!reset_buffer(buffer, initial, size))
        return 1;
    CHECK(cuMemsetD2D16Async(buffer, pitch, 0x1357, 4, height, stream));
    CHECK(cuStreamSynchronize(stream));
    if (!read_and_check_2d(buffer, output, size, pitch, 8, height, 0x1357, 2))
        return 1;

    if (!reset_buffer(buffer, initial, size))
        return 1;
    CHECK(cuMemsetD2D32(buffer, (unsigned int)pitch, 0x89abcdefu, 2, (unsigned int)height));
    if (!read_and_check_2d(buffer, output, size, pitch, 8, height, 0x89abcdefu, 4))
        return 1;
    if (!reset_buffer(buffer, initial, size))
        return 1;
    CHECK(cuMemsetD2D32Async(buffer, pitch, 0x10293847u, 3, height, stream));
    CHECK(cuStreamSynchronize(stream));
    if (!read_and_check_2d(buffer, output, size, pitch, 12, height, 0x10293847u, 4))
        return 1;

    CHECK(cuStreamDestroy(stream));
    CHECK(cuMemFree(buffer));
    CHECK(cuCtxDestroy(context));
    puts("DRIVER_MEMSET_API_PASS linear=1 layout=1 async=1 proc=1");
    return 0;
}
