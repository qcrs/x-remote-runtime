extern "C" __global__ void rmsnorm(const float *x, float *y, int n, float scale)
{
    unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < (unsigned)n) y[i] = x[i] * scale;
}

extern "C" __global__ void layernorm(const float *x, float *y, int n, float mean)
{
    unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < (unsigned)n) y[i] = x[i] - mean;
}

extern "C" __global__ void rope(const float *q, const float *k, float *out, int n, float phase)
{
    unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < (unsigned)n) out[i] = q[i] + k[i] * phase;
}

extern "C" __global__ void softmax(const float *x, float *y, int n, float denom)
{
    unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < (unsigned)n) y[i] = x[i] / denom;
}

extern "C" __global__ void silu(const float *x, float *y, int n)
{
    unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < (unsigned)n) y[i] = x[i] * (0.5f + 0.5f * x[i]);
}

extern "C" __global__ void swiglu(const float *a, const float *b, float *y, int n)
{
    unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < (unsigned)n) y[i] = a[i] * (0.5f + 0.5f * b[i]);
}

extern "C" __global__ void residual(const float *a, const float *b, float *y, int n)
{
    unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < (unsigned)n) y[i] = a[i] + b[i];
}

extern "C" __global__ void reduce_sum(const float *x, float *out, int n)
{
    if (blockIdx.x == 0 && threadIdx.x == 0) {
        float sum = 0.0f;
        for (int i = 0; i < n; ++i) sum += x[i];
        out[0] = sum;
    }
}

extern "C" __global__ void gemv(const float *matrix, const float *x, float *y, int n)
{
    unsigned row = blockIdx.x * blockDim.x + threadIdx.x;
    if (row < (unsigned)n) {
        float sum = 0.0f;
        for (int col = 0; col < n; ++col) sum += matrix[row * n + col] * x[col];
        y[row] = sum;
    }
}

extern "C" __global__ void tiled_gemm(const float *a, const float *b, float *c, int n)
{
    unsigned row = blockIdx.x * blockDim.x + threadIdx.x;
    if (row < (unsigned)n) {
        for (int col = 0; col < n; ++col) {
            float sum = 0.0f;
            for (int k = 0; k < n; ++k) sum += a[row * n + k] * b[k * n + col];
            c[row * n + col] = sum;
        }
    }
}

extern "C" __global__ void kv_append(const float *value, float *cache, int n, int offset)
{
    unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < (unsigned)n) cache[offset + i] = value[i];
}

extern "C" __global__ void attention(const float *q, const float *v, float *out, int n, float scale)
{
    unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < (unsigned)n) out[i] = (q[i] + v[i]) * scale;
}

extern "C" __global__ void decode_step(const float *state, const float *residual_input,
                                        float *next, int n, float gain)
{
    unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < (unsigned)n) next[i] = state[i] * gain + residual_input[i];
}
