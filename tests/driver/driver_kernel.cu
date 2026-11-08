extern "C" __global__ void driver_add(unsigned char *data, unsigned int n)
{
    unsigned int index = blockIdx.x * blockDim.x + threadIdx.x;
    if (index < n) data[index] = (unsigned char)(data[index] + 1u);
}
