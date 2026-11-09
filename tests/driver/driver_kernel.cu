extern "C" __global__ void driver_add(unsigned char *data, unsigned int n)
{
    unsigned int index = blockIdx.x * blockDim.x + threadIdx.x;
    if (index < n) data[index] = (unsigned char)(data[index] + 1u);
}

extern "C" __global__ void driver_legacy_scale(float *data, unsigned int n,
                                                  float scale)
{
    unsigned int index = blockIdx.x * blockDim.x + threadIdx.x;
    if (index < n) data[index] *= scale;
}

extern "C" __global__ void m1s2_lifecycle_kernel(int *data)
{
    if (threadIdx.x == 0) data[0] += 1;
}
