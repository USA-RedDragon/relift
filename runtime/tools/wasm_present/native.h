/* Include in a single-threaded presentation driver and link with
 * -Wl,--wrap=wgpuQueueSubmit,--wrap=wgpuDeviceCreateRenderPipeline.
 * These are driver-side hooks, not part of the shipped guest runtime. */
#include <SDL3/SDL_timer.h>
#include <webgpu-headers/webgpu.h>

static _Thread_local uint64_t submitted;
static _Thread_local unsigned pipelines;

extern void __real_wgpuQueueSubmit(WGPUQueue, size_t, WGPUCommandBuffer const *);
void __wrap_wgpuQueueSubmit(WGPUQueue queue, size_t count, WGPUCommandBuffer const *commands)
{
    submitted = SDL_GetTicksNS();
    __real_wgpuQueueSubmit(queue, count, commands);
}

extern WGPURenderPipeline __real_wgpuDeviceCreateRenderPipeline(WGPUDevice, const WGPURenderPipelineDescriptor *);
WGPURenderPipeline __wrap_wgpuDeviceCreateRenderPipeline(WGPUDevice device, const WGPURenderPipelineDescriptor *desc)
{
    pipelines++;
    return __real_wgpuDeviceCreateRenderPipeline(device, desc);
}
