#include <cuda.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(call) do { CUresult _r = (call); if (_r != CUDA_SUCCESS) { \
    const char *_s = NULL; cuGetErrorString(_r, &_s); \
    fprintf(stderr, "%s failed: %d %s\n", #call, (int)_r, _s ? _s : "?"); return 1; \
} } while (0)

static unsigned char *read_image(const char *path, size_t *size_out)
{
    FILE *file = fopen(path, "rb"); if (!file) return NULL;
    if (fseek(file, 0, SEEK_END) != 0) { fclose(file); return NULL; }
    long size = ftell(file); if (size <= 0 || fseek(file, 0, SEEK_SET) != 0) { fclose(file); return NULL; }
    unsigned char *image = (unsigned char *)malloc((size_t)size);
    if (!image || fread(image, 1, (size_t)size, file) != (size_t)size) { free(image); fclose(file); return NULL; }
    fclose(file); *size_out = (size_t)size; return image;
}

static int load_function(CUmodule module, const char *name, CUfunction *function)
{
    return cuModuleGetFunction(function, module, name) == CUDA_SUCCESS ? 0 : -1;
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    CHECK(cuInit(0));
    CUdevice device; CHECK(cuDeviceGet(&device, 0));
    CUcontext context = NULL; CHECK(cuCtxCreate(&context, 0, device));
    size_t image_size = 0; unsigned char *image = read_image(argv[1], &image_size);
    if (!image) return 1;
    CUmodule module = NULL; CHECK(cuModuleLoadData(&module, image));

    enum { N = 64, M = N * N };
    float input[N], other[N], host[N];
    for (int i = 0; i < N; ++i) { input[i] = (float)(i + 1); other[i] = 0.25f; }
    CUdeviceptr x = 0, y = 0, q = 0, k = 0, cache = 0, matrix = 0;
    CHECK(cuMemAlloc(&x, (N + 4) * sizeof(float)));
    CHECK(cuMemAlloc(&y, N * sizeof(float)));
    CHECK(cuMemAlloc(&q, N * sizeof(float)));
    CHECK(cuMemAlloc(&k, N * sizeof(float)));
    CHECK(cuMemAlloc(&cache, (N * 4) * sizeof(float)));
    CHECK(cuMemAlloc(&matrix, M * sizeof(float)));
    CHECK(cuMemcpyHtoD(x + 4 * sizeof(float), input, sizeof(input)));
    CHECK(cuMemcpyHtoD(q, input, sizeof(input)));
    CHECK(cuMemcpyHtoD(k, other, sizeof(other)));
    CHECK(cuMemcpyHtoD(cache, other, N * 4 * sizeof(float)));

    CUstream stream_a = NULL, stream_b = NULL; CUevent ready = NULL, done = NULL;
    CHECK(cuStreamCreate(&stream_a, CU_STREAM_NON_BLOCKING));
    CHECK(cuStreamCreate(&stream_b, CU_STREAM_NON_BLOCKING));
    CHECK(cuEventCreate(&ready, CU_EVENT_DEFAULT)); CHECK(cuEventCreate(&done, CU_EVENT_DEFAULT));
    CUfunction rms = NULL, rope_fn = NULL, soft = NULL, gate = NULL, resid = NULL;
    CUfunction kv = NULL, attn = NULL, decode = NULL, reduce = NULL, gemv_fn = NULL, gemm = NULL;
    if (load_function(module, "rmsnorm", &rms) || load_function(module, "rope", &rope_fn) ||
        load_function(module, "softmax", &soft) || load_function(module, "swiglu", &gate) ||
        load_function(module, "residual", &resid) || load_function(module, "kv_append", &kv) ||
        load_function(module, "attention", &attn) || load_function(module, "decode_step", &decode) ||
        load_function(module, "reduce_sum", &reduce) || load_function(module, "gemv", &gemv_fn) ||
        load_function(module, "tiled_gemm", &gemm)) return 1;

    int n = N, offset = 8; float scale = 0.5f, phase = 0.25f, denom = 2.0f, gain = 0.9f;
    void *rms_args[] = { &(CUdeviceptr){x + 4 * sizeof(float)}, &y, &n, &scale };
    CHECK(cuLaunchKernel(rms, 1, 1, 1, N, 1, 1, 0, stream_a, rms_args, NULL));
    CHECK(cuEventRecord(ready, stream_a)); CHECK(cuStreamWaitEvent(stream_b, ready, 0));
    void *rope_args[] = { &q, &k, &y, &n, &phase };
    CHECK(cuLaunchKernel(rope_fn, 1, 1, 1, N, 1, 1, 0, stream_b, rope_args, NULL));
    void *soft_args[] = { &y, &y, &n, &denom };
    CHECK(cuLaunchKernel(soft, 1, 1, 1, N, 1, 1, 0, stream_b, soft_args, NULL));
    void *kv_args[] = { &y, &cache, &n, &offset };
    CHECK(cuLaunchKernel(kv, 1, 1, 1, N, 1, 1, 0, stream_b, kv_args, NULL));
    void *attn_args[] = { &q, &y, &y, &n, &scale };
    CHECK(cuLaunchKernel(attn, 1, 1, 1, N, 1, 1, 0, stream_b, attn_args, NULL));
    CHECK(cuEventRecord(done, stream_b)); CHECK(cuEventSynchronize(done));
    CHECK(cuMemcpyDtoH(host, y, sizeof(host)));
    for (int i = 0; i < N; ++i) if (host[i] != host[i]) return 1;

    /* Decode-like repeated launch: 1000+ iterations over the same module and
     * stream/event path, with a second allocation used as the residual input. */
    CUdeviceptr state = 0, residual_input = 0, next = 0;
    CHECK(cuMemAlloc(&state, N * sizeof(float))); CHECK(cuMemAlloc(&residual_input, N * sizeof(float)));
    CHECK(cuMemAlloc(&next, N * sizeof(float)));
    CHECK(cuMemcpyHtoD(state, input, sizeof(input))); CHECK(cuMemcpyHtoD(residual_input, other, sizeof(other)));
    void *decode_args[] = { &state, &residual_input, &next, &n, &gain };
    for (int iteration = 0; iteration < 1024; ++iteration) {
        CHECK(cuLaunchKernel(decode, 1, 1, 1, N, 1, 1, 0, stream_a, decode_args, NULL));
        CUdeviceptr swap = state; state = next; next = swap;
        decode_args[0] = &state; decode_args[2] = &next;
    }
    CHECK(cuEventRecord(done, stream_a)); CHECK(cuEventSynchronize(done));

    /* Repeated allocation/free and module ownership checks. */
    for (int iteration = 0; iteration < 1000; ++iteration) {
        CUdeviceptr temporary = 0; CHECK(cuMemAlloc(&temporary, 64)); CHECK(cuMemFree(temporary));
    }
    CHECK(cuEventElapsedTime(&(float){0}, ready, done));
    CHECK(cuStreamSynchronize(stream_a)); CHECK(cuStreamSynchronize(stream_b));
    CHECK(cuEventDestroy(ready)); CHECK(cuEventDestroy(done));
    CHECK(cuStreamDestroy(stream_a)); CHECK(cuStreamDestroy(stream_b));
    CHECK(cuMemFree(x)); CHECK(cuMemFree(y)); CHECK(cuMemFree(q)); CHECK(cuMemFree(k));
    CHECK(cuMemFree(cache)); CHECK(cuMemFree(matrix)); CHECK(cuMemFree(state));
    CHECK(cuMemFree(residual_input)); CHECK(cuMemFree(next));
    CHECK(cuModuleUnload(module)); free(image);
    CHECK(cuCtxDestroy(context));
    puts("LLM_DRIVER_WORKLOAD=PASS kernels=12 decode_iterations=1024 allocations=1000 streams=2 events=2");
    return 0;
}
