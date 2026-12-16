#include <stdio.h>
#ifdef __EMSCRIPTEN__
#include "emcc_file.h"
#include <webgpu/webgpu.h>
#else
#include <webgpu.h>
#endif

#define IMPORT(f) extern __typeof__(f) f __attribute__((import_module("env"), import_name(#f)))
IMPORT(wgpuCreateInstance);
IMPORT(wgpuInstanceRequestAdapter);
IMPORT(wgpuAdapterRequestDevice);
IMPORT(wgpuDeviceGetQueue);
IMPORT(wgpuDeviceCreateTexture);
IMPORT(wgpuTextureCreateView);
IMPORT(wgpuDeviceCreateShaderModule);
IMPORT(wgpuDeviceCreateRenderPipeline);
IMPORT(wgpuDeviceCreateBuffer);
IMPORT(wgpuDeviceCreateCommandEncoder);
IMPORT(wgpuCommandEncoderBeginRenderPass);
IMPORT(wgpuRenderPassEncoderSetPipeline);
IMPORT(wgpuRenderPassEncoderDraw);
IMPORT(wgpuRenderPassEncoderEnd);
IMPORT(wgpuCommandEncoderCopyTextureToBuffer);
IMPORT(wgpuCommandEncoderFinish);
IMPORT(wgpuQueueSubmit);
IMPORT(wgpuBufferMapAsync);
IMPORT(wgpuBufferGetConstMappedRange);
IMPORT(wgpuBufferUnmap);

static WGPUAdapter adapter;
static WGPUDevice device;
static int ready;
static void got_adapter(WGPURequestAdapterStatus s, WGPUAdapter a, WGPUStringView msg, void *x, void *y)
{
    if (s == WGPURequestAdapterStatus_Success)
        adapter = a;
}
static void got_device(WGPURequestDeviceStatus s, WGPUDevice d, WGPUStringView msg, void *x, void *y)
{
    if (s == WGPURequestDeviceStatus_Success)
        device = d;
}
static void mapped(WGPUMapAsyncStatus s, WGPUStringView msg, void *x, void *y)
{
    ready = s == WGPUMapAsyncStatus_Success;
}
int main(void)
{
    WGPUInstance i = wgpuCreateInstance(NULL);
    wgpuInstanceRequestAdapter(
        i, NULL,
        (WGPURequestAdapterCallbackInfo){.mode = WGPUCallbackMode_AllowSpontaneous, .callback = got_adapter});
    if (!adapter)
        return 1;
    wgpuAdapterRequestDevice(
        adapter, NULL,
        (WGPURequestDeviceCallbackInfo){.mode = WGPUCallbackMode_AllowSpontaneous, .callback = got_device});
    if (!device)
        return 2;
    WGPUQueue q = wgpuDeviceGetQueue(device);
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.size = (WGPUExtent3D){64, 64, 1};
    td.format = WGPUTextureFormat_RGBA8Unorm;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
    WGPUTexture t = wgpuDeviceCreateTexture(device, &td);
    WGPUTextureView view = wgpuTextureCreateView(t, NULL);
    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code =
        (WGPUStringView){"@vertex fn vs(@builtin(vertex_index) n:u32)->@builtin(position) vec4f {let "
                         "p=array(vec2f(0,.8),vec2f(-.8,-.8),vec2f(.8,-.8));return "
                         "vec4f(p[n],0,1);}\n@fragment fn fs()->@location(0) vec4f{return vec4f(1,.5,0,1);}",
                         WGPU_STRLEN};
    WGPUShaderModuleDescriptor sd = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    sd.nextInChain = &wgsl.chain;
    WGPUShaderModule shader = wgpuDeviceCreateShaderModule(device, &sd);
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = td.format;
    WGPUFragmentState fs = WGPU_FRAGMENT_STATE_INIT;
    fs.module = shader;
    fs.targetCount = 1;
    fs.targets = &target;
    WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    pd.vertex.module = shader;
    pd.fragment = &fs;
    WGPURenderPipeline pipeline = wgpuDeviceCreateRenderPipeline(device, &pd);
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
    bd.size = 16384;
    WGPUBuffer b = wgpuDeviceCreateBuffer(device, &bd);
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(device, NULL);
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = view;
    ca.loadOp = WGPULoadOp_Clear;
    ca.storeOp = WGPUStoreOp_Store;
    ca.clearValue = (WGPUColor){0, 0, .25, 1};
    WGPURenderPassDescriptor rd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rd.colorAttachmentCount = 1;
    rd.colorAttachments = &ca;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rd);
    wgpuRenderPassEncoderSetPipeline(pass, pipeline);
    wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(pass);
    WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    src.texture = t;
    WGPUTexelCopyBufferInfo dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    dst.buffer = b;
    dst.layout.bytesPerRow = 256;
    dst.layout.rowsPerImage = 64;
    wgpuCommandEncoderCopyTextureToBuffer(enc, &src, &dst, &td.size);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, NULL);
    wgpuQueueSubmit(q, 1, &cmd);
    wgpuBufferMapAsync(
        b, WGPUMapMode_Read, 0, 16384,
        (WGPUBufferMapCallbackInfo){.mode = WGPUCallbackMode_AllowSpontaneous, .callback = mapped});
    if (!ready)
        return 3;
    const unsigned char *p = wgpuBufferGetConstMappedRange(b, 0, 16384);
    if (!p || p[0] != 0 || p[2] != 64 || p[4 * (32 * 64 + 32)] != 255)
        return 4;
#ifdef __EMSCRIPTEN__
    FILE *f = open_preopened("triangle.rgba", 1);
#else
    FILE *f = fopen("/out/triangle.rgba", "wb");
#endif
    if (!f || fwrite(p, 1, 16384, f) != 16384 || fclose(f))
        return 5;
    wgpuBufferUnmap(b);
    return 0;
}
