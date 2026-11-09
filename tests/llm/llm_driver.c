#include <cuda.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(call) do { CUresult _r = (call); if (_r != CUDA_SUCCESS) { \
    const char *_s = NULL; cuGetErrorString(_r, &_s); \
    fprintf(stderr, "%s failed: %d %s\n", #call, (int)_r, _s ? _s : "?"); return 1; \
} } while (0)

typedef struct {
    CUdeviceptr state;
    CUdeviceptr residual_input;
    CUdeviceptr next;
    int n;
    float gain;
    void *kernel_params[5];
} DecodeLaunchParams;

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

static int check_values(const char *name, const float *actual,
                        const float *expected, int count)
{
    for (int i = 0; i < count; ++i) {
        float tolerance = 1.0e-4f * fmaxf(1.0f, fabsf(expected[i]));
        if (!isfinite(actual[i]) || fabsf(actual[i] - expected[i]) > tolerance) {
            fprintf(stderr, "%s[%d] got %.8g expected %.8g\n",
                    name, i, actual[i], expected[i]);
            return -1;
        }
    }
    return 0;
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

    enum { N = 64, M = N * N, CACHE_N = N * 4 };
    float input[N], other[N], cache_seed[CACHE_N];
    float matrix_a[M], matrix_b[M];
    float rms_expected[N], layer_expected[N], silu_expected[N];
    float rope_expected[N], softmax_expected[N], swiglu_expected[N];
    float residual_expected[N], gemv_expected[N], attention_expected[N];
    float gemm_expected[M], cache_actual[CACHE_N];
    float rms_actual[N], layer_actual[N], silu_actual[N];
    float rope_actual[N], softmax_actual[N], swiglu_actual[N];
    float residual_actual[N], gemv_actual[N], attention_actual[N];
    float decode_expected[N], decode_actual[N];
    float gemm_actual[M], reduction_actual = 0.0f;
    for (int i = 0; i < N; ++i) {
        input[i] = (float)(i + 1);
        other[i] = 0.25f;
        cache_seed[i] = 0.25f;
        rms_expected[i] = input[i] * 0.5f;
        layer_expected[i] = rms_expected[i] - 16.25f;
        silu_expected[i] = layer_expected[i] * (0.5f + 0.5f * layer_expected[i]);
        rope_expected[i] = input[i] + other[i] * 0.25f;
        softmax_expected[i] = rope_expected[i] / 2.0f;
        swiglu_expected[i] = input[i] * (0.5f + 0.5f * other[i]);
        residual_expected[i] = input[i] + other[i];
        attention_expected[i] = (input[i] + other[i]) * 0.5f;
    }
    for (int i = N; i < CACHE_N; ++i) cache_seed[i] = 0.25f;
    for (int row = 0; row < N; ++row) {
        float sum = 0.0f;
        for (int col = 0; col < N; ++col) {
            matrix_a[row * N + col] = (float)((row + col) % 5 + 1) * 0.01f;
            matrix_b[row * N + col] = (float)((2 * row + col) % 7 + 1) * 0.02f;
            sum += matrix_a[row * N + col] * input[col];
        }
        gemv_expected[row] = sum;
    }
    for (int row = 0; row < N; ++row) {
        for (int col = 0; col < N; ++col) {
            float sum = 0.0f;
            for (int inner = 0; inner < N; ++inner)
                sum += matrix_a[row * N + inner] * matrix_b[inner * N + col];
            gemm_expected[row * N + col] = sum;
        }
    }
    CUdeviceptr x = 0, y = 0, q = 0, k = 0, cache = 0, matrix = 0, matrix_b_dev = 0;
    CUdeviceptr layer_out = 0, silu_out = 0, rope_out = 0, softmax_out = 0;
    CUdeviceptr swiglu_out = 0, residual_out = 0, reduce_out = 0;
    CUdeviceptr gemv_out = 0, gemm_out = 0, attention_out = 0;
    CHECK(cuMemAlloc(&x, (N + 4) * sizeof(float)));
    CHECK(cuMemAlloc(&y, N * sizeof(float)));
    CHECK(cuMemAlloc(&q, N * sizeof(float)));
    CHECK(cuMemAlloc(&k, N * sizeof(float)));
    CHECK(cuMemAlloc(&cache, CACHE_N * sizeof(float)));
    CHECK(cuMemAlloc(&matrix, M * sizeof(float)));
    CHECK(cuMemAlloc(&matrix_b_dev, M * sizeof(float)));
    CHECK(cuMemAlloc(&layer_out, N * sizeof(float)));
    CHECK(cuMemAlloc(&silu_out, N * sizeof(float)));
    CHECK(cuMemAlloc(&rope_out, N * sizeof(float)));
    CHECK(cuMemAlloc(&softmax_out, N * sizeof(float)));
    CHECK(cuMemAlloc(&swiglu_out, N * sizeof(float)));
    CHECK(cuMemAlloc(&residual_out, N * sizeof(float)));
    CHECK(cuMemAlloc(&reduce_out, sizeof(float)));
    CHECK(cuMemAlloc(&gemv_out, N * sizeof(float)));
    CHECK(cuMemAlloc(&gemm_out, M * sizeof(float)));
    CHECK(cuMemAlloc(&attention_out, N * sizeof(float)));
    CHECK(cuMemcpyHtoD(x + 4 * sizeof(float), input, sizeof(input)));
    CHECK(cuMemcpyHtoD(q, input, sizeof(input)));
    CHECK(cuMemcpyHtoD(k, other, sizeof(other)));
    CHECK(cuMemcpyHtoD(cache, cache_seed, sizeof(cache_seed)));
    CHECK(cuMemcpyHtoD(matrix, matrix_a, sizeof(matrix_a)));
    CHECK(cuMemcpyHtoD(matrix_b_dev, matrix_b, sizeof(matrix_b)));

    CUstream stream_a = NULL, stream_b = NULL; CUevent ready = NULL, done = NULL;
    CHECK(cuStreamCreate(&stream_a, CU_STREAM_NON_BLOCKING));
    CHECK(cuStreamCreate(&stream_b, CU_STREAM_NON_BLOCKING));
    CHECK(cuEventCreate(&ready, CU_EVENT_DEFAULT)); CHECK(cuEventCreate(&done, CU_EVENT_DEFAULT));
    CUfunction rms = NULL, layernorm_fn = NULL, silu_fn = NULL, rope_fn = NULL;
    CUfunction soft = NULL, gate = NULL, resid = NULL, kv = NULL, attn = NULL;
    CUfunction decode = NULL, reduce = NULL, gemv_fn = NULL, gemm = NULL;
    if (load_function(module, "rmsnorm", &rms) ||
        load_function(module, "layernorm", &layernorm_fn) ||
        load_function(module, "silu", &silu_fn) ||
        load_function(module, "rope", &rope_fn) ||
        load_function(module, "softmax", &soft) ||
        load_function(module, "swiglu", &gate) ||
        load_function(module, "residual", &resid) ||
        load_function(module, "kv_append", &kv) ||
        load_function(module, "attention", &attn) ||
        load_function(module, "decode_step", &decode) ||
        load_function(module, "reduce_sum", &reduce) ||
        load_function(module, "gemv", &gemv_fn) ||
        load_function(module, "tiled_gemm", &gemm)) return 1;

    int n = N, offset = 8;
    float scale = 0.5f, phase = 0.25f, denom = 2.0f, mean = 16.25f, gain = 0.9f;
    for (int i = 0; i < N; ++i) {
        decode_expected[i] = input[i];
        for (int iteration = 0; iteration < 1024; ++iteration)
            decode_expected[i] = decode_expected[i] * gain + other[i];
    }
    CUdeviceptr x_data = x + 4 * sizeof(float);
    void *rms_args[] = { &x_data, &y, &n, &scale };
    CHECK(cuLaunchKernel(rms, 1, 1, 1, N, 1, 1, 0, stream_a, rms_args, NULL));
    CHECK(cuEventRecord(ready, stream_a)); CHECK(cuStreamWaitEvent(stream_b, ready, 0));
    void *layer_args[] = { &y, &layer_out, &n, &mean };
    CHECK(cuLaunchKernel(layernorm_fn, 1, 1, 1, N, 1, 1, 0, stream_b, layer_args, NULL));
    void *silu_args[] = { &layer_out, &silu_out, &n };
    CHECK(cuLaunchKernel(silu_fn, 1, 1, 1, N, 1, 1, 0, stream_b, silu_args, NULL));
    void *rope_args[] = { &q, &k, &rope_out, &n, &phase };
    CHECK(cuLaunchKernel(rope_fn, 1, 1, 1, N, 1, 1, 0, stream_b, rope_args, NULL));
    void *soft_args[] = { &rope_out, &softmax_out, &n, &denom };
    CHECK(cuLaunchKernel(soft, 1, 1, 1, N, 1, 1, 0, stream_b, soft_args, NULL));
    void *gate_args[] = { &q, &k, &swiglu_out, &n };
    CHECK(cuLaunchKernel(gate, 1, 1, 1, N, 1, 1, 0, stream_b, gate_args, NULL));
    void *resid_args[] = { &q, &k, &residual_out, &n };
    CHECK(cuLaunchKernel(resid, 1, 1, 1, N, 1, 1, 0, stream_b, resid_args, NULL));
    void *reduce_args[] = { &residual_out, &reduce_out, &n };
    CHECK(cuLaunchKernel(reduce, 1, 1, 1, 1, 1, 1, 0, stream_b, reduce_args, NULL));
    void *gemv_args[] = { &matrix, &q, &gemv_out, &n };
    CHECK(cuLaunchKernel(gemv_fn, 1, 1, 1, N, 1, 1, 0, stream_b, gemv_args, NULL));
    void *gemm_args[] = { &matrix, &matrix_b_dev, &gemm_out, &n };
    CHECK(cuLaunchKernel(gemm, 1, 1, 1, N, 1, 1, 0, stream_b, gemm_args, NULL));
    void *kv_args[] = { &gemv_out, &cache, &n, &offset };
    CHECK(cuLaunchKernel(kv, 1, 1, 1, N, 1, 1, 0, stream_b, kv_args, NULL));
    void *attn_args[] = { &q, &k, &attention_out, &n, &scale };
    CHECK(cuLaunchKernel(attn, 1, 1, 1, N, 1, 1, 0, stream_b, attn_args, NULL));
    CHECK(cuEventRecord(done, stream_b)); CHECK(cuEventSynchronize(done));
    CHECK(cuMemcpyDtoH(rms_actual, y, sizeof(rms_actual)));
    CHECK(cuMemcpyDtoH(layer_actual, layer_out, sizeof(layer_actual)));
    CHECK(cuMemcpyDtoH(silu_actual, silu_out, sizeof(silu_actual)));
    CHECK(cuMemcpyDtoH(rope_actual, rope_out, sizeof(rope_actual)));
    CHECK(cuMemcpyDtoH(softmax_actual, softmax_out, sizeof(softmax_actual)));
    CHECK(cuMemcpyDtoH(swiglu_actual, swiglu_out, sizeof(swiglu_actual)));
    CHECK(cuMemcpyDtoH(residual_actual, residual_out, sizeof(residual_actual)));
    CHECK(cuMemcpyDtoH(&reduction_actual, reduce_out, sizeof(reduction_actual)));
    CHECK(cuMemcpyDtoH(gemv_actual, gemv_out, sizeof(gemv_actual)));
    CHECK(cuMemcpyDtoH(gemm_actual, gemm_out, sizeof(gemm_actual)));
    CHECK(cuMemcpyDtoH(attention_actual, attention_out, sizeof(attention_actual)));
    CHECK(cuMemcpyDtoH(cache_actual, cache, sizeof(cache_actual)));
    if (check_values("rmsnorm", rms_actual, rms_expected, N) ||
        check_values("layernorm", layer_actual, layer_expected, N) ||
        check_values("silu", silu_actual, silu_expected, N) ||
        check_values("rope", rope_actual, rope_expected, N) ||
        check_values("softmax", softmax_actual, softmax_expected, N) ||
        check_values("swiglu", swiglu_actual, swiglu_expected, N) ||
        check_values("residual", residual_actual, residual_expected, N) ||
        check_values("gemv", gemv_actual, gemv_expected, N) ||
        check_values("tiled_gemm", gemm_actual, gemm_expected, M) ||
        check_values("attention", attention_actual, attention_expected, N)) return 1;
    float reduction_expected = 0.0f;
    for (int i = 0; i < N; ++i) reduction_expected += residual_expected[i];
    if (fabsf(reduction_actual - reduction_expected) >
        1.0e-4f * fmaxf(1.0f, fabsf(reduction_expected))) {
        fprintf(stderr, "reduce_sum got %.8g expected %.8g\n",
                reduction_actual, reduction_expected);
        return 1;
    }
    for (int i = 0; i < CACHE_N; ++i) {
        float expected = (i >= offset && i < offset + N)
            ? gemv_expected[i - offset] : cache_seed[i];
        if (!isfinite(cache_actual[i]) || fabsf(cache_actual[i] - expected) >
            1.0e-4f * fmaxf(1.0f, fabsf(expected))) {
            fprintf(stderr, "kv_append cache[%d] got %.8g expected %.8g\n",
                    i, cache_actual[i], expected);
            return 1;
        }
    }

    /* Decode-like repeated launch, with a second allocation used as the residual input. */
    CUdeviceptr state = 0, residual_input = 0, next = 0;
    DecodeLaunchParams decode_launches[1024];
    CHECK(cuMemAlloc(&state, N * sizeof(float))); CHECK(cuMemAlloc(&residual_input, N * sizeof(float)));
    CHECK(cuMemAlloc(&next, N * sizeof(float)));
    CHECK(cuMemcpyHtoD(state, input, sizeof(input))); CHECK(cuMemcpyHtoD(residual_input, other, sizeof(other)));
    for (int iteration = 0; iteration < 1024; ++iteration) {
        DecodeLaunchParams *launch = &decode_launches[iteration];
        launch->state = state;
        launch->residual_input = residual_input;
        launch->next = next;
        launch->n = n;
        launch->gain = gain;
        launch->kernel_params[0] = &launch->state;
        launch->kernel_params[1] = &launch->residual_input;
        launch->kernel_params[2] = &launch->next;
        launch->kernel_params[3] = &launch->n;
        launch->kernel_params[4] = &launch->gain;
        CHECK(cuLaunchKernel(decode, 1, 1, 1, N, 1, 1, 0, stream_a,
                             launch->kernel_params, NULL));
        CUdeviceptr swap = state; state = next; next = swap;
        if ((iteration + 1) % 16 == 0)
            CHECK(cuStreamSynchronize(stream_a));
    }
    CHECK(cuStreamSynchronize(stream_a));
    CHECK(cuMemcpyDtoH(decode_actual, state, sizeof(decode_actual)));
    if (check_values("decode_step", decode_actual, decode_expected, N)) return 1;

    /* Repeated allocation/free and module ownership checks. */
    for (int iteration = 0; iteration < 1000; ++iteration) {
        CUdeviceptr temporary = 0; CHECK(cuMemAlloc(&temporary, 64)); CHECK(cuMemFree(temporary));
    }
    CHECK(cuEventElapsedTime(&(float){0}, ready, done));
    CHECK(cuStreamSynchronize(stream_a)); CHECK(cuStreamSynchronize(stream_b));
    CHECK(cuEventDestroy(ready)); CHECK(cuEventDestroy(done));
    CHECK(cuStreamDestroy(stream_a)); CHECK(cuStreamDestroy(stream_b));
    CHECK(cuMemFree(x)); CHECK(cuMemFree(y)); CHECK(cuMemFree(q)); CHECK(cuMemFree(k));
    CHECK(cuMemFree(cache)); CHECK(cuMemFree(matrix)); CHECK(cuMemFree(matrix_b_dev));
    CHECK(cuMemFree(layer_out)); CHECK(cuMemFree(silu_out)); CHECK(cuMemFree(rope_out));
    CHECK(cuMemFree(softmax_out)); CHECK(cuMemFree(swiglu_out)); CHECK(cuMemFree(residual_out));
    CHECK(cuMemFree(reduce_out)); CHECK(cuMemFree(gemv_out)); CHECK(cuMemFree(gemm_out));
    CHECK(cuMemFree(attention_out)); CHECK(cuMemFree(state));
    CHECK(cuMemFree(residual_input)); CHECK(cuMemFree(next));
    CHECK(cuModuleUnload(module)); free(image);
    CHECK(cuCtxDestroy(context));
    puts("LLM_DRIVER_WORKLOAD=PASS kernels=13 numeric_checks=13 decode_iterations=1024 allocations=1000 streams=2 events=2");
    return 0;
}
