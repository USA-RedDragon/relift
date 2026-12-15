// Regenerate the test oracle on an SM86 GPU with a little-endian host:
// nvcc -arch=sm_86 mufu_tanh_f16.cu -o measure && ./measure > mufu_tanh_f16.bin
// Each input is one half's bit pattern; no shader or guest data is needed.
#include <cstdint>
#include <cstdio>

__global__ void measure(uint16_t *results)
{
    unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    uint16_t h = static_cast<uint16_t>(i), r;
    asm("tanh.approx.f16 %0, %1;" : "=h"(r) : "h"(h));
    results[i] = r;
}

int main()
{
    static uint16_t host[65536];
    uint16_t *device;
    if (cudaMalloc(&device, sizeof host) != cudaSuccess)
        return 1;
    measure<<<256, 256>>>(device);
    cudaError_t status = cudaMemcpy(host, device, sizeof host, cudaMemcpyDeviceToHost);
    if (cudaFree(device) != cudaSuccess || status != cudaSuccess)
        return 1;
    return std::fwrite(host, 1, sizeof host, stdout) != sizeof host || std::fflush(stdout) != 0;
}
