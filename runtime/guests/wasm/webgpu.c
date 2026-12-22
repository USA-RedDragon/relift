#include "webgpu.h"
#include <relift/finish.h>
#include <webgpu-headers/webgpu.h>
#include <wgpu.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *class_name, *method, *symbol;
} entry;

#define RLW_GPU_METHOD(cls, key, fn) {cls, key, #fn},
static const entry api[] = {
#include "webgpu.inc"
};
#undef RLW_GPU_METHOD

typedef enum { INSTANCE, ADAPTER, DEVICE, BUFFER, RANGE, QUEUE, TEXTURE, VIEW, ENCODER, PASS, COMMANDS, SHADER, PIPELINE,
               SAMPLER, GROUP_LAYOUT, PIPE_LAYOUT, GROUP } kind;
/* Native errors can outlive a JS device through queues and buffers. Pass
 * only an id across the ABI; resolve on the realm thread, not in a driver
 * callback. Removing the registration before release makes late errors safe. */
typedef struct lost_device {
    struct lost_device *next;
    uintptr_t id;
    WGPUDeviceLostReason reason;
    char *message;
} lost_device;

static pthread_mutex_t loss_lock = PTHREAD_MUTEX_INITIALIZER;
static lost_device *loss_list;
static uintptr_t next_device;

static lost_device *register_device(void)
{
    lost_device *loss = calloc(1, sizeof *loss);
    if (!loss)
        rl_stop("wasm", "WebAssembly cannot allocate WebGPU device loss state");
    pthread_mutex_lock(&loss_lock);
    loss->id = ++next_device;
    loss->next = loss_list;
    loss_list = loss;
    pthread_mutex_unlock(&loss_lock);
    return loss;
}

static void unregister_device(lost_device *loss)
{
    pthread_mutex_lock(&loss_lock);
    lost_device **p = &loss_list;
    while (*p != loss)
        p = &(*p)->next;
    *p = loss->next;
    pthread_mutex_unlock(&loss_lock);
    free(loss->message);
    free(loss);
}

static void device_lost(WGPUDevice const *device, WGPUDeviceLostReason reason, WGPUStringView message,
                        void *id, void *unused)
{
    (void)device; (void)unused;
    pthread_mutex_lock(&loss_lock);
    for (lost_device *p = loss_list; p; p = p->next) {
        if (p->id != (uintptr_t)id || p->reason)
            continue;
        const char *s = message.data ? message.data : "";
        size_t n = !message.data || message.length == WGPU_STRLEN ? strlen(s) : message.length;
        p->message = malloc(n + 1);
        if (!p->message)
            rl_stop("wasm", "WebAssembly cannot copy a WebGPU device loss message");
        memcpy(p->message, s, n);
        p->message[n] = 0;
        p->reason = reason;
        break;
    }
    pthread_mutex_unlock(&loss_lock);
}

typedef struct resource {
    lost_device *loss;
    unsigned scopes;
    WGPUDevice queue_device;
    kind type;
    union {
        WGPUInstance instance;
        WGPUAdapter adapter;
        WGPUDevice device;
        WGPUBuffer buffer;
        WGPUQueue queue;
        WGPUTexture texture;
        WGPUTextureView view;
        WGPUCommandEncoder encoder;
        WGPURenderPassEncoder pass;
        WGPUCommandBuffer commands;
        WGPUSampler sampler;
        WGPUBindGroupLayout group_layout;
        WGPUPipelineLayout pipe_layout;
        WGPUBindGroup group;
        WGPUShaderModule shader;
        WGPURenderPipeline pipeline;
        void *ptr;
    } h;
    size_t size;
    unsigned generation;
} resource;

static void release(void *p)
{
    resource *obj = p;
    switch (obj->type) {
    case INSTANCE: wgpuInstanceRelease(obj->h.instance); break;
    case ADAPTER: wgpuAdapterRelease(obj->h.adapter); break;
    case DEVICE: unregister_device(obj->loss); wgpuDeviceRelease(obj->h.device); break;
    case BUFFER: wgpuBufferRelease(obj->h.buffer); break;
    case QUEUE: wgpuQueueRelease(obj->h.queue); wgpuDeviceRelease(obj->queue_device); break;
    case TEXTURE: wgpuTextureRelease(obj->h.texture); break;
    case VIEW: wgpuTextureViewRelease(obj->h.view); break;
    case ENCODER: wgpuCommandEncoderRelease(obj->h.encoder); break;
    case PASS: wgpuRenderPassEncoderRelease(obj->h.pass); break;
    case COMMANDS: wgpuCommandBufferRelease(obj->h.commands); break;
    case SHADER: wgpuShaderModuleRelease(obj->h.shader); break;
    case PIPELINE: wgpuRenderPipelineRelease(obj->h.pipeline); break;
    case SAMPLER: wgpuSamplerRelease(obj->h.sampler); break;
    case GROUP_LAYOUT: wgpuBindGroupLayoutRelease(obj->h.group_layout); break;
    case PIPE_LAYOUT: wgpuPipelineLayoutRelease(obj->h.pipe_layout); break;
    case GROUP: wgpuBindGroupRelease(obj->h.group); break;
    case RANGE: break;
    }
    free(obj);
}

static resource *get(rlw_realm *r, rlw_val self, kind type)
{
    rlw_val handle = rlw_get(r,self,"\001native");
    resource *p = rlw_host_ptr(r,handle,0x57475055);
    rlw_release(r,handle);
    return p && p->type == type ? p : NULL;
}

static void poll_loss(rlw_realm *r, rlw_val self)
{
    resource *d = get(r, self, DEVICE);
    if (!d)
        return;
    pthread_mutex_lock(&loss_lock);
    WGPUDeviceLostReason reason = d->loss->reason;
    const char *message = d->loss->message;
    pthread_mutex_unlock(&loss_lock);
    if (!reason)
        return;
    rlw_watch(r, self, NULL);
    rlw_val info = rlw_instance(r, "GPUDeviceLostInfo");
    const char *name = reason == WGPUDeviceLostReason_Destroyed ? "destroyed" : "unknown";
    rlw_set(r, info, "reason", rlw_string(r, name, strlen(name)));
    rlw_set(r, info, "message", rlw_string(r, message, strlen(message)));
    rlw_val resolve = rlw_get(r, self, "\001resolveLost");
    rlw_release(r, rlw_call(r, resolve, RLW_UNDEFINED, &info, 1));
    rlw_release(r, resolve);
    rlw_release(r, info);
    rlw_set(r, self, "\001resolveLost", RLW_UNDEFINED);
}

static rlw_val destroy_device(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)data; (void)args; (void)n;
    resource *d = get(r, self, DEVICE);
    if (d && !d->generation) {
        d->generation++;
        wgpuDeviceDestroy(d->h.device);
        device_lost(&d->h.device, WGPUDeviceLostReason_Destroyed,
                    (WGPUStringView){"Device destroyed", WGPU_STRLEN}, (void *)d->loss->id, NULL);
        poll_loss(r, self);
    }
    return RLW_UNDEFINED;
}

static void bind(rlw_realm *r, rlw_val obj, const char *symbol, rlw_fn *fn)
{
    for (size_t i = 0; i < sizeof(api)/sizeof(api[0]); i++) {
        if (!strcmp(api[i].symbol, symbol) && rlw_instanceof(r,obj,api[i].class_name)) {
            rlw_set(r,obj,api[i].method,rlw_function(r,fn,NULL));
            return;
        }
    }
    rl_stop("wasm", "WebGPU binding %s has no matching API entry", symbol);
}

static rlw_val wrap(rlw_realm *r, const char *name, resource obj)
{
    resource *p = malloc(sizeof *p);
    if (!p)
        rl_stop("wasm", "WebAssembly cannot allocate a WebGPU resource handle");
    *p = obj;
    rlw_val o = rlw_instance(r,name);
    rlw_set(r,o,"\001native",rlw_host(r,0x57475055,p,release));
    return o;
}

void *rlw_gpu_bytes(rlw_realm *r, rlw_val bytes, size_t *size)
{
    resource *range = get(r,bytes,RANGE);
    rlw_val owner = rlw_get(r,bytes,"\001owner");
    resource *buffer = get(r,owner,BUFFER);
    rlw_release(r,owner);
    if (!range || !buffer || range->generation != buffer->generation)
        return NULL;
    *size = range->size;
    return range->h.ptr;
}

static rlw_val unmap(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)data; (void)args; (void)n;
    resource *p = get(r,self,BUFFER);
    if (p) {
        p->generation++;
        wgpuBufferUnmap(p->h.buffer);
    }
    return RLW_UNDEFINED;
}

static int integer(double d, double max) { return d >= 0 && d <= max && d == floor(d); }

static rlw_val mapped(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)data;
    resource *p = get(r,self,BUFFER);
    if (!p)
        return RLW_UNDEFINED;
    double offset = n ? rlw_num(r,args[0]) : 0;
    double size = n > 1 ? rlw_num(r,args[1]) : p->size - offset;
    if (!integer(offset,p->size) || !integer(size,p->size-offset) || (size_t)offset%8 || (size_t)size%4)
        return RLW_UNDEFINED;
    void *ptr = wgpuBufferGetMappedRange(p->h.buffer,(size_t)offset,(size_t)size);
    if (!ptr)
        return RLW_UNDEFINED;
    rlw_val range = wrap(r,"ArrayBuffer",(resource){.type=RANGE,.h.ptr=ptr,.size=(size_t)size,.generation=p->generation});
    rlw_set(r,range,"\001owner",rlw_retain(r,self));
    rlw_set(r,range,"byteLength",rlw_number(r,size));
    rlw_storage(r, range, rlw_gpu_bytes);
    return range;
}

static rlw_val push_scope(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r,self,DEVICE);
    const char *filter = n ? rlw_str(r,a[0],NULL) : NULL;
    if (!p || !filter)
        return RLW_UNDEFINED;
    WGPUErrorFilter f;
    if (!strcmp(filter,"validation"))
        f = WGPUErrorFilter_Validation;
    else if (!strcmp(filter,"out-of-memory"))
        f = WGPUErrorFilter_OutOfMemory;
    else
        return RLW_UNDEFINED;
    wgpuDevicePushErrorScope(p->h.device,f);
    p->scopes++;
    return RLW_UNDEFINED;
}

static void scope_result(WGPUPopErrorScopeStatus status, WGPUErrorType type, WGPUStringView msg,
                         void *realm, void *result)
{
    rlw_realm *r = realm;
    rlw_val *value = result;
    if (status != WGPUPopErrorScopeStatus_Success)
        return;
    if (type == WGPUErrorType_NoError) {
        *value = RLW_NULL;
        return;
    }
    *value = rlw_instance(r,type == WGPUErrorType_Validation ? "GPUValidationError" : "GPUOutOfMemoryError");
    rlw_set(r,*value,"message",rlw_string(r,msg.data,msg.length == WGPU_STRLEN ? strlen(msg.data) : msg.length));
}

static rlw_val pop_scope(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    resource *p = get(r,self,DEVICE);
    rlw_val value = RLW_UNDEFINED;
    if (p && p->scopes) {
        /* The vendored native implementation calls back inline and panics on underflow. */
        WGPUPopErrorScopeCallbackInfo cb = WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT;
        cb.mode = WGPUCallbackMode_AllowSpontaneous;
        cb.callback = scope_result;
        cb.userdata1 = r;
        cb.userdata2 = &value;
        p->scopes--;
        wgpuDevicePopErrorScope(p->h.device,cb);
    }
    if (value == RLW_UNDEFINED) {
        rlw_val reject, promise = rlw_promise(r,NULL,&reject);
        value = rlw_instance(r,"OperationError");
        rlw_release(r,rlw_call(r,reject,RLW_UNDEFINED,&value,1));
        rlw_release(r,reject);
        rlw_release(r,value);
        return promise;
    }
    rlw_val promise = rlw_resolved(r,value);
    rlw_release(r,value);
    return promise;
}

static rlw_val destroy_resource(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)data; (void)args; (void)n;
    resource *buffer = get(r,self,BUFFER), *texture = get(r,self,TEXTURE);
    if (buffer) {
        buffer->generation++;
        wgpuBufferDestroy(buffer->h.buffer);
    } else if (texture) {
        wgpuTextureDestroy(texture->h.texture);
    }
    return RLW_UNDEFINED;
}

static rlw_val create_buffer(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)data;
    resource *p = get(r,self,DEVICE);
    if (!p || !n)
        return RLW_UNDEFINED;
    rlw_val size = rlw_get(r,args[0],"size"), usage = rlw_get(r,args[0],"usage"), map = rlw_get(r,args[0],"mappedAtCreation");
    double bytes = rlw_num(r,size), flags = rlw_num(r,usage);
    WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    desc.mappedAtCreation = rlw_truthy(r,map);
    rlw_release(r,size); rlw_release(r,usage); rlw_release(r,map);
    if (!integer(bytes,UINT32_MAX) || !integer(flags,1023) || !flags || (desc.mappedAtCreation && (size_t)bytes%4))
        return RLW_UNDEFINED;
    desc.size = (uint64_t)bytes;
    desc.usage = (uint64_t)flags;
    WGPUBuffer buffer = wgpuDeviceCreateBuffer(p->h.device,&desc);
    if (!buffer)
        return RLW_UNDEFINED;
    rlw_val out = wrap(r,"GPUBuffer",(resource){.type=BUFFER,.h.buffer=buffer,.size=desc.size});
    rlw_set(r,out,"size",rlw_number(r,wgpuBufferGetSize(buffer)));
    rlw_set(r,out,"usage",rlw_number(r,wgpuBufferGetUsage(buffer)));
    bind(r,out,"wgpuBufferGetMappedRange",mapped);
    bind(r,out,"wgpuBufferUnmap",unmap);
    bind(r,out,"wgpuBufferDestroy",destroy_resource);
    return out;
}

static double number(rlw_realm *r, rlw_val obj, const char *name, double fallback)
{
    rlw_val v = rlw_get(r,obj,name);
    double val = v == RLW_UNDEFINED ? fallback : rlw_num(r,v);
    rlw_release(r,v);
    return val;
}

static int equals(rlw_realm *r, rlw_val obj, const char *name, const char *text)
{
    rlw_val v = rlw_get(r,obj,name);
    size_t len;
    const char *s = rlw_str(r,v,&len);
    int ok = s && len == strlen(text) && !memcmp(s,text,len);
    rlw_release(r,v);
    return ok;
}

typedef struct { const char *name; uint32_t value; } gpu_name;

static uint32_t lookup(rlw_realm *r, rlw_val v, const gpu_name *table, uint32_t fallback)
{
    const char *name = rlw_str(r, v, NULL);
    if (name)
        for (; table->name; table++)
            if (!strcmp(name, table->name))
                return table->value;
    return fallback;
}

static uint32_t field(rlw_realm *r, rlw_val obj, const char *key, const gpu_name *table, uint32_t fallback)
{
    rlw_val v = rlw_get(r, obj, key);
    uint32_t result = lookup(r, v, table, fallback);
    rlw_release(r, v);
    return result;
}

static const gpu_name map_BufferBindingType[] = {
    {"uniform", WGPUBufferBindingType_Uniform},
    {"storage", WGPUBufferBindingType_Storage},
    {"read-only-storage", WGPUBufferBindingType_ReadOnlyStorage},
    {NULL, 0}
};
static const gpu_name map_TextureSampleType[] = {
    {"float", WGPUTextureSampleType_Float},
    {"unfilterable-float", WGPUTextureSampleType_UnfilterableFloat},
    {"depth", WGPUTextureSampleType_Depth},
    {"sint", WGPUTextureSampleType_Sint},
    {"uint", WGPUTextureSampleType_Uint},
    {NULL, 0}
};
static const gpu_name map_TextureViewDimension[] = {
    {"1d", WGPUTextureViewDimension_1D},
    {"2d", WGPUTextureViewDimension_2D},
    {"2d-array", WGPUTextureViewDimension_2DArray},
    {"cube", WGPUTextureViewDimension_Cube},
    {"cube-array", WGPUTextureViewDimension_CubeArray},
    {"3d", WGPUTextureViewDimension_3D},
    {NULL, 0}
};
static const gpu_name map_SamplerBindingType[] = {
    {"filtering", WGPUSamplerBindingType_Filtering},
    {"non-filtering", WGPUSamplerBindingType_NonFiltering},
    {"comparison", WGPUSamplerBindingType_Comparison},
    {NULL, 0}
};
static const gpu_name map_CompareFunction[] = {
    {"never", WGPUCompareFunction_Never},
    {"less", WGPUCompareFunction_Less},
    {"equal", WGPUCompareFunction_Equal},
    {"less-equal", WGPUCompareFunction_LessEqual},
    {"greater", WGPUCompareFunction_Greater},
    {"not-equal", WGPUCompareFunction_NotEqual},
    {"greater-equal", WGPUCompareFunction_GreaterEqual},
    {"always", WGPUCompareFunction_Always},
    {NULL, 0}
};
static const gpu_name map_FilterMode[] = {
    {"nearest", WGPUFilterMode_Nearest},
    {"linear", WGPUFilterMode_Linear},
    {NULL, 0}
};
static const gpu_name map_MipmapFilterMode[] = {
    {"nearest", WGPUMipmapFilterMode_Nearest},
    {"linear", WGPUMipmapFilterMode_Linear},
    {NULL, 0}
};
static const gpu_name map_AddressMode[] = {
    {"clamp-to-edge", WGPUAddressMode_ClampToEdge},
    {"repeat", WGPUAddressMode_Repeat},
    {"mirror-repeat", WGPUAddressMode_MirrorRepeat},
    {NULL, 0}
};
static const gpu_name map_StorageTextureAccess[] = {
    {"write-only", WGPUStorageTextureAccess_WriteOnly},
    {"read-only", WGPUStorageTextureAccess_ReadOnly},
    {"read-write", WGPUStorageTextureAccess_ReadWrite},
    {NULL, 0}
};
static const gpu_name map_TextureFormat[] = {
    {"r8unorm", WGPUTextureFormat_R8Unorm},
    {"r8snorm", WGPUTextureFormat_R8Snorm},
    {"r8uint", WGPUTextureFormat_R8Uint},
    {"r8sint", WGPUTextureFormat_R8Sint},
    {"r16unorm", WGPUTextureFormat_R16Unorm},
    {"r16snorm", WGPUTextureFormat_R16Snorm},
    {"r16uint", WGPUTextureFormat_R16Uint},
    {"r16sint", WGPUTextureFormat_R16Sint},
    {"r16float", WGPUTextureFormat_R16Float},
    {"rg8unorm", WGPUTextureFormat_RG8Unorm},
    {"rg8snorm", WGPUTextureFormat_RG8Snorm},
    {"rg8uint", WGPUTextureFormat_RG8Uint},
    {"rg8sint", WGPUTextureFormat_RG8Sint},
    {"r32uint", WGPUTextureFormat_R32Uint},
    {"r32sint", WGPUTextureFormat_R32Sint},
    {"r32float", WGPUTextureFormat_R32Float},
    {"rg16unorm", WGPUTextureFormat_RG16Unorm},
    {"rg16snorm", WGPUTextureFormat_RG16Snorm},
    {"rg16uint", WGPUTextureFormat_RG16Uint},
    {"rg16sint", WGPUTextureFormat_RG16Sint},
    {"rg16float", WGPUTextureFormat_RG16Float},
    {"rgba8unorm", WGPUTextureFormat_RGBA8Unorm},
    {"rgba8unorm-srgb", WGPUTextureFormat_RGBA8UnormSrgb},
    {"rgba8snorm", WGPUTextureFormat_RGBA8Snorm},
    {"rgba8uint", WGPUTextureFormat_RGBA8Uint},
    {"rgba8sint", WGPUTextureFormat_RGBA8Sint},
    {"bgra8unorm", WGPUTextureFormat_BGRA8Unorm},
    {"bgra8unorm-srgb", WGPUTextureFormat_BGRA8UnormSrgb},
    {"rgb9e5ufloat", WGPUTextureFormat_RGB9E5Ufloat},
    {"rgb10a2uint", WGPUTextureFormat_RGB10A2Uint},
    {"rgb10a2unorm", WGPUTextureFormat_RGB10A2Unorm},
    {"rg11b10ufloat", WGPUTextureFormat_RG11B10Ufloat},
    {"rg32uint", WGPUTextureFormat_RG32Uint},
    {"rg32sint", WGPUTextureFormat_RG32Sint},
    {"rg32float", WGPUTextureFormat_RG32Float},
    {"rgba16unorm", WGPUTextureFormat_RGBA16Unorm},
    {"rgba16snorm", WGPUTextureFormat_RGBA16Snorm},
    {"rgba16uint", WGPUTextureFormat_RGBA16Uint},
    {"rgba16sint", WGPUTextureFormat_RGBA16Sint},
    {"rgba16float", WGPUTextureFormat_RGBA16Float},
    {"rgba32uint", WGPUTextureFormat_RGBA32Uint},
    {"rgba32sint", WGPUTextureFormat_RGBA32Sint},
    {"rgba32float", WGPUTextureFormat_RGBA32Float},
    {"stencil8", WGPUTextureFormat_Stencil8},
    {"depth16unorm", WGPUTextureFormat_Depth16Unorm},
    {"depth24plus", WGPUTextureFormat_Depth24Plus},
    {"depth24plus-stencil8", WGPUTextureFormat_Depth24PlusStencil8},
    {"depth32float", WGPUTextureFormat_Depth32Float},
    {"depth32float-stencil8", WGPUTextureFormat_Depth32FloatStencil8},
    {"bc1-rgba-unorm", WGPUTextureFormat_BC1RGBAUnorm},
    {"bc1-rgba-unorm-srgb", WGPUTextureFormat_BC1RGBAUnormSrgb},
    {"bc2-rgba-unorm", WGPUTextureFormat_BC2RGBAUnorm},
    {"bc2-rgba-unorm-srgb", WGPUTextureFormat_BC2RGBAUnormSrgb},
    {"bc3-rgba-unorm", WGPUTextureFormat_BC3RGBAUnorm},
    {"bc3-rgba-unorm-srgb", WGPUTextureFormat_BC3RGBAUnormSrgb},
    {"bc4-r-unorm", WGPUTextureFormat_BC4RUnorm},
    {"bc4-r-snorm", WGPUTextureFormat_BC4RSnorm},
    {"bc5-rg-unorm", WGPUTextureFormat_BC5RGUnorm},
    {"bc5-rg-snorm", WGPUTextureFormat_BC5RGSnorm},
    {"bc6h-rgb-ufloat", WGPUTextureFormat_BC6HRGBUfloat},
    {"bc6h-rgb-float", WGPUTextureFormat_BC6HRGBFloat},
    {"bc7-rgba-unorm", WGPUTextureFormat_BC7RGBAUnorm},
    {"bc7-rgba-unorm-srgb", WGPUTextureFormat_BC7RGBAUnormSrgb},
    {"etc2-rgb8unorm", WGPUTextureFormat_ETC2RGB8Unorm},
    {"etc2-rgb8unorm-srgb", WGPUTextureFormat_ETC2RGB8UnormSrgb},
    {"etc2-rgb8a1unorm", WGPUTextureFormat_ETC2RGB8A1Unorm},
    {"etc2-rgb8a1unorm-srgb", WGPUTextureFormat_ETC2RGB8A1UnormSrgb},
    {"etc2-rgba8unorm", WGPUTextureFormat_ETC2RGBA8Unorm},
    {"etc2-rgba8unorm-srgb", WGPUTextureFormat_ETC2RGBA8UnormSrgb},
    {"eac-r11unorm", WGPUTextureFormat_EACR11Unorm},
    {"eac-r11snorm", WGPUTextureFormat_EACR11Snorm},
    {"eac-rg11unorm", WGPUTextureFormat_EACRG11Unorm},
    {"eac-rg11snorm", WGPUTextureFormat_EACRG11Snorm},
    {"astc-4x4-unorm", WGPUTextureFormat_ASTC4x4Unorm},
    {"astc-4x4-unorm-srgb", WGPUTextureFormat_ASTC4x4UnormSrgb},
    {"astc-5x4-unorm", WGPUTextureFormat_ASTC5x4Unorm},
    {"astc-5x4-unorm-srgb", WGPUTextureFormat_ASTC5x4UnormSrgb},
    {"astc-5x5-unorm", WGPUTextureFormat_ASTC5x5Unorm},
    {"astc-5x5-unorm-srgb", WGPUTextureFormat_ASTC5x5UnormSrgb},
    {"astc-6x5-unorm", WGPUTextureFormat_ASTC6x5Unorm},
    {"astc-6x5-unorm-srgb", WGPUTextureFormat_ASTC6x5UnormSrgb},
    {"astc-6x6-unorm", WGPUTextureFormat_ASTC6x6Unorm},
    {"astc-6x6-unorm-srgb", WGPUTextureFormat_ASTC6x6UnormSrgb},
    {"astc-8x5-unorm", WGPUTextureFormat_ASTC8x5Unorm},
    {"astc-8x5-unorm-srgb", WGPUTextureFormat_ASTC8x5UnormSrgb},
    {"astc-8x6-unorm", WGPUTextureFormat_ASTC8x6Unorm},
    {"astc-8x6-unorm-srgb", WGPUTextureFormat_ASTC8x6UnormSrgb},
    {"astc-8x8-unorm", WGPUTextureFormat_ASTC8x8Unorm},
    {"astc-8x8-unorm-srgb", WGPUTextureFormat_ASTC8x8UnormSrgb},
    {"astc-10x5-unorm", WGPUTextureFormat_ASTC10x5Unorm},
    {"astc-10x5-unorm-srgb", WGPUTextureFormat_ASTC10x5UnormSrgb},
    {"astc-10x6-unorm", WGPUTextureFormat_ASTC10x6Unorm},
    {"astc-10x6-unorm-srgb", WGPUTextureFormat_ASTC10x6UnormSrgb},
    {"astc-10x8-unorm", WGPUTextureFormat_ASTC10x8Unorm},
    {"astc-10x8-unorm-srgb", WGPUTextureFormat_ASTC10x8UnormSrgb},
    {"astc-10x10-unorm", WGPUTextureFormat_ASTC10x10Unorm},
    {"astc-10x10-unorm-srgb", WGPUTextureFormat_ASTC10x10UnormSrgb},
    {"astc-12x10-unorm", WGPUTextureFormat_ASTC12x10Unorm},
    {"astc-12x10-unorm-srgb", WGPUTextureFormat_ASTC12x10UnormSrgb},
    {"astc-12x12-unorm", WGPUTextureFormat_ASTC12x12Unorm},
    {"astc-12x12-unorm-srgb", WGPUTextureFormat_ASTC12x12UnormSrgb},
    {NULL, 0}
};

static rlw_val create_sampler(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r, self, DEVICE);
    if (!p)
        return RLW_UNDEFINED;
    rlw_val o = n ? a[0] : RLW_UNDEFINED;
    WGPUSamplerDescriptor d = WGPU_SAMPLER_DESCRIPTOR_INIT;
    d.addressModeU = field(r, o, "addressModeU", map_AddressMode, WGPUAddressMode_ClampToEdge);
    d.addressModeV = field(r, o, "addressModeV", map_AddressMode, WGPUAddressMode_ClampToEdge);
    d.addressModeW = field(r, o, "addressModeW", map_AddressMode, WGPUAddressMode_ClampToEdge);
    d.magFilter = field(r, o, "magFilter", map_FilterMode, WGPUFilterMode_Nearest);
    d.minFilter = field(r, o, "minFilter", map_FilterMode, WGPUFilterMode_Nearest);
    d.mipmapFilter = field(r, o, "mipmapFilter", map_MipmapFilterMode, WGPUMipmapFilterMode_Nearest);
    d.lodMinClamp = number(r, o, "lodMinClamp", 0);
    d.lodMaxClamp = number(r, o, "lodMaxClamp", 32);
    d.compare = field(r, o, "compare", map_CompareFunction, WGPUCompareFunction_Undefined);
    double anisotropy = number(r, o, "maxAnisotropy", 1);
    if (!integer(anisotropy, UINT16_MAX) || !anisotropy)
        return RLW_UNDEFINED;
    d.maxAnisotropy = (uint16_t)anisotropy;
    WGPUSampler s = wgpuDeviceCreateSampler(p->h.device, &d);
    return s ? wrap(r,"GPUSampler",(resource){.type=SAMPLER,.h.sampler=s}) : RLW_UNDEFINED;
}

static int layout_entry(rlw_realm *r, rlw_val obj, WGPUBindGroupLayoutEntry *e)
{
    double binding = number(r, obj, "binding", NAN), visibility = number(r, obj, "visibility", NAN);
    if (!integer(binding, UINT32_MAX) || !integer(visibility, 7))
        return 0;
    *e = (WGPUBindGroupLayoutEntry)WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e->binding = (uint32_t)binding;
    e->visibility = (uint32_t)visibility;
    rlw_val v;
    if ((v = rlw_get(r, obj, "buffer")) != RLW_UNDEFINED) {
        e->buffer.type = field(r, v, "type", map_BufferBindingType, WGPUBufferBindingType_Uniform);
        e->buffer.hasDynamicOffset = number(r, v, "hasDynamicOffset", 0) != 0;
        double min = number(r, v, "minBindingSize", 0);
        if (!integer(min, 9007199254740991.0)) {
            rlw_release(r, v);
            return 0;
        }
        e->buffer.minBindingSize = (uint64_t)min;
    } else if ((v = rlw_get(r, obj, "texture")) != RLW_UNDEFINED) {
        e->texture.sampleType = field(r, v, "sampleType", map_TextureSampleType, WGPUTextureSampleType_Float);
        e->texture.viewDimension = field(r, v, "viewDimension", map_TextureViewDimension, WGPUTextureViewDimension_2D);
        e->texture.multisampled = number(r, v, "multisampled", 0) != 0;
    } else if ((v = rlw_get(r, obj, "sampler")) != RLW_UNDEFINED) {
        e->sampler.type = field(r, v, "type", map_SamplerBindingType, WGPUSamplerBindingType_Filtering);
    } else if ((v = rlw_get(r, obj, "storageTexture")) != RLW_UNDEFINED) {
        e->storageTexture.access = field(r, v, "access", map_StorageTextureAccess, WGPUStorageTextureAccess_WriteOnly);
        e->storageTexture.format = field(r, v, "format", map_TextureFormat, WGPUTextureFormat_Undefined);
        e->storageTexture.viewDimension = field(r, v, "viewDimension", map_TextureViewDimension, WGPUTextureViewDimension_2D);
    } else {
        return 0;
    }
    rlw_release(r, v);
    return 1;
}

static rlw_val create_group_layout(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r, self, DEVICE);
    if (!p || !n)
        return RLW_UNDEFINED;
    rlw_val list = rlw_get(r, a[0], "entries");
    WGPUBindGroupLayoutDescriptor d = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    d.entryCount = rlw_length(r, list);
    WGPUBindGroupLayoutEntry *entries = calloc(d.entryCount, sizeof *entries);
    d.entries = entries;
    int ok = rlw_kind(r, list) == RLW_K_ARRAY && (!d.entryCount || entries);
    for (uint32_t i = 0; ok && i < d.entryCount; i++) {
        rlw_val entry = rlw_index(r, list, i);
        ok = layout_entry(r, entry, &entries[i]);
        rlw_release(r, entry);
    }
    WGPUBindGroupLayout layout = ok ? wgpuDeviceCreateBindGroupLayout(p->h.device, &d) : NULL;
    free(entries);
    rlw_release(r, list);
    return layout ? wrap(r,"GPUBindGroupLayout",(resource){.type=GROUP_LAYOUT,.h.group_layout=layout}) : RLW_UNDEFINED;
}

static rlw_val create_pipe_layout(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r, self, DEVICE);
    if (!p || !n)
        return RLW_UNDEFINED;
    rlw_val list = rlw_get(r, a[0], "bindGroupLayouts");
    WGPUPipelineLayoutDescriptor d = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    d.bindGroupLayoutCount = rlw_length(r, list);
    WGPUBindGroupLayout *layouts = calloc(d.bindGroupLayoutCount, sizeof *layouts);
    d.bindGroupLayouts = layouts;
    int ok = rlw_kind(r, list) == RLW_K_ARRAY && (!d.bindGroupLayoutCount || layouts);
    for (uint32_t i = 0; ok && i < d.bindGroupLayoutCount; i++) {
        rlw_val v = rlw_index(r, list, i);
        resource *g = get(r, v, GROUP_LAYOUT);
        ok = g != NULL;
        if (g)
            layouts[i] = g->h.group_layout;
        rlw_release(r, v);
    }
    WGPUPipelineLayout layout = ok ? wgpuDeviceCreatePipelineLayout(p->h.device, &d) : NULL;
    free(layouts);
    rlw_release(r, list);
    return layout ? wrap(r,"GPUPipelineLayout",(resource){.type=PIPE_LAYOUT,.h.pipe_layout=layout}) : RLW_UNDEFINED;
}

static int group_entry(rlw_realm *r, rlw_val obj, WGPUBindGroupEntry *e)
{
    double binding = number(r, obj, "binding", NAN);
    if (!integer(binding, UINT32_MAX))
        return 0;
    *e = (WGPUBindGroupEntry)WGPU_BIND_GROUP_ENTRY_INIT;
    e->binding = (uint32_t)binding;
    rlw_val v = rlw_get(r, obj, "resource");
    resource *s = get(r, v, SAMPLER), *t = get(r, v, VIEW);
    if (s)
        e->sampler = s->h.sampler;
    else if (t)
        e->textureView = t->h.view;
    else {
        rlw_val handle = rlw_get(r, v, "buffer");
        resource *b = get(r, handle, BUFFER);
        double off = number(r, v, "offset", 0), size = number(r, v, "size", b ? b->size - off : 0);
        if (b && integer(off, b->size) && integer(size, b->size - off) && size > 0) {
            e->buffer = b->h.buffer;
            e->offset = (uint64_t)off;
            e->size = (uint64_t)size;
        }
        rlw_release(r, handle);
    }
    rlw_release(r, v);
    return e->buffer || e->textureView || e->sampler;
}

static rlw_val create_group(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r, self, DEVICE);
    if (!p || !n)
        return RLW_UNDEFINED;
    rlw_val list = rlw_get(r, a[0], "entries"), layout = rlw_get(r, a[0], "layout");
    resource *g = get(r, layout, GROUP_LAYOUT);
    WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    d.layout = g ? g->h.group_layout : NULL;
    d.entryCount = rlw_length(r, list);
    WGPUBindGroupEntry *entries = calloc(d.entryCount, sizeof *entries);
    d.entries = entries;
    int ok = g && rlw_kind(r, list) == RLW_K_ARRAY && (!d.entryCount || entries);
    for (uint32_t i = 0; ok && i < d.entryCount; i++) {
        rlw_val v = rlw_index(r, list, i);
        ok = group_entry(r, v, &entries[i]);
        rlw_release(r, v);
    }
    WGPUBindGroup group = ok ? wgpuDeviceCreateBindGroup(p->h.device, &d) : NULL;
    free(entries);
    rlw_release(r, layout);
    rlw_release(r, list);
    return group ? wrap(r,"GPUBindGroup",(resource){.type=GROUP,.h.group=group}) : RLW_UNDEFINED;
}

static rlw_val set_group(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r, self, PASS), *g = n >= 2 ? get(r, a[1], GROUP) : NULL;
    if (!p || p->generation || !g || !integer(rlw_num(r,a[0]), UINT32_MAX))
        return RLW_UNDEFINED;
    size_t bytes = 0;
    uint8_t *offsets = n > 2 ? rlw_bytes(r, a[2], &bytes) : NULL;
    double start = n > 3 ? rlw_num(r, a[3]) : 0;
    double count = n > 4 ? rlw_num(r, a[4]) : bytes / 4;
    if (integer(start, bytes / 4) && integer(count, bytes / 4 - start) && (!count || offsets))
        wgpuRenderPassEncoderSetBindGroup(p->h.pass, (uint32_t)rlw_num(r,a[0]), g->h.group, (size_t)count,
                                         count ? (const uint32_t *)offsets + (size_t)start : NULL);
    return RLW_UNDEFINED;
}

static rlw_val write_buffer(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *q = get(r, self, QUEUE), *b = n >= 3 ? get(r, a[0], BUFFER) : NULL;
    if (!q || !b)
        return RLW_UNDEFINED;
    size_t bytes;
    uint8_t *src = rlw_bytes(r, a[2], &bytes);
    double dst = rlw_num(r, a[1]), off = n > 3 ? rlw_num(r, a[3]) : 0;
    double size = n > 4 ? rlw_num(r, a[4]) : bytes - off;
    if (src && integer(dst, b->size) && integer(off, bytes) && integer(size, bytes - off) && size <= b->size - dst &&
        !((size_t)size % 4) && !((size_t)dst % 4))
        wgpuQueueWriteBuffer(q->h.queue, b->h.buffer, (uint64_t)dst, src + (size_t)off, (size_t)size);
    return RLW_UNDEFINED;
}

static const gpu_name map_TextureDimension[] = {
    {"1d", WGPUTextureDimension_1D},
    {"2d", WGPUTextureDimension_2D},
    {"3d", WGPUTextureDimension_3D},
    {NULL, 0}
};
static const gpu_name map_TextureAspect[] = {
    {"all", WGPUTextureAspect_All},
    {"stencil-only", WGPUTextureAspect_StencilOnly},
    {"depth-only", WGPUTextureAspect_DepthOnly},
    {NULL, 0}
};

static uint32_t unsigned_field(rlw_realm *r, rlw_val obj, const char *name, uint32_t fallback)
{
    double d = number(r, obj, name, fallback);
    return integer(d, UINT32_MAX) ? (uint32_t)d : fallback;
}

static uint32_t axis(rlw_realm *r, rlw_val obj, const char *name, unsigned i, uint32_t fallback)
{
    if (rlw_kind(r, obj) != RLW_K_ARRAY)
        return unsigned_field(r, obj, name, fallback);
    rlw_val v = rlw_index(r, obj, i);
    double d = rlw_num(r, v);
    rlw_release(r, v);
    return integer(d, UINT32_MAX) ? (uint32_t)d : fallback;
}

static WGPUExtent3D extent3d(rlw_realm *r, rlw_val obj)
{
    return (WGPUExtent3D){axis(r, obj, "width", 0, 0), axis(r, obj, "height", 1, 1),
                          axis(r, obj, "depthOrArrayLayers", 2, 1)};
}

static rlw_val write_texture(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *q = get(r, self, QUEUE);
    if (!q || n < 4)
        return RLW_UNDEFINED;
    rlw_val tex = rlw_get(r, a[0], "texture"), origin = rlw_get(r, a[0], "origin");
    resource *t = get(r, tex, TEXTURE);
    size_t length;
    uint8_t *ptr = rlw_bytes(r, a[1], &length);
    double offset = number(r, a[2], "offset", 0);
    if (t && ptr && integer(offset, length)) {
        WGPUTexelCopyTextureInfo dest = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        dest.texture = t->h.texture;
        dest.origin = (WGPUOrigin3D){axis(r, origin, "x", 0, 0), axis(r, origin, "y", 1, 0), axis(r, origin, "z", 2, 0)};
        dest.aspect = field(r, a[0], "aspect", map_TextureAspect, WGPUTextureAspect_All);
        dest.mipLevel = unsigned_field(r, a[0], "mipLevel", 0);
        WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
        layout.offset = (uint64_t)offset;
        layout.bytesPerRow = unsigned_field(r, a[2], "bytesPerRow", layout.bytesPerRow);
        layout.rowsPerImage = unsigned_field(r, a[2], "rowsPerImage", layout.rowsPerImage);
        WGPUExtent3D extent = extent3d(r, a[3]);
        wgpuQueueWriteTexture(q->h.queue, &dest, ptr, length, &layout, &extent);
    }
    rlw_release(r, tex);
    rlw_release(r, origin);
    return RLW_UNDEFINED;
}

static rlw_val create_view(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    resource *p = get(r,self,TEXTURE);
    if (!p)
        return RLW_UNDEFINED;
    WGPUTextureViewDescriptor desc = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    if (n) {
        desc.format = field(r, a[0], "format", map_TextureFormat, desc.format);
        desc.dimension = field(r, a[0], "dimension", map_TextureViewDimension, desc.dimension);
        desc.aspect = field(r, a[0], "aspect", map_TextureAspect, WGPUTextureAspect_All);
        desc.baseMipLevel = unsigned_field(r, a[0], "baseMipLevel", 0);
        desc.mipLevelCount = unsigned_field(r, a[0], "mipLevelCount", desc.mipLevelCount);
        desc.baseArrayLayer = unsigned_field(r, a[0], "baseArrayLayer", 0);
        desc.arrayLayerCount = unsigned_field(r, a[0], "arrayLayerCount", desc.arrayLayerCount);
        desc.usage = unsigned_field(r, a[0], "usage", 0);
    }
    WGPUTextureView view = wgpuTextureCreateView(p->h.texture, n ? &desc : NULL);
    return view ? wrap(r,"GPUTextureView",(resource){.type=VIEW,.h.view=view}) : RLW_UNDEFINED;
}

static rlw_val create_texture(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r,self,DEVICE);
    if (!p || !n)
        return RLW_UNDEFINED;
    rlw_val size = rlw_get(r,a[0],"size");
    WGPUTextureDescriptor desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
    desc.size = extent3d(r, size);
    rlw_release(r, size);
    desc.format = field(r, a[0], "format", map_TextureFormat, WGPUTextureFormat_Undefined);
    desc.usage = unsigned_field(r, a[0], "usage", 0);
    desc.sampleCount = unsigned_field(r, a[0], "sampleCount", 1);
    desc.mipLevelCount = unsigned_field(r, a[0], "mipLevelCount", 1);
    desc.dimension = field(r, a[0], "dimension", map_TextureDimension, WGPUTextureDimension_2D);
    if (!desc.size.width || !desc.size.height || !desc.size.depthOrArrayLayers || !desc.usage ||
        desc.usage > 31 || desc.format == WGPUTextureFormat_Undefined)
        return RLW_UNDEFINED;
    rlw_val formats = rlw_get(r, a[0], "viewFormats");
    desc.viewFormatCount = rlw_length(r, formats);
    WGPUTextureFormat *views = calloc(desc.viewFormatCount, sizeof *views);
    if (desc.viewFormatCount && !views)
        rl_stop("wasm", "WebAssembly cannot allocate WebGPU texture view formats");
    desc.viewFormats = views;
    for (uint32_t i = 0; i < desc.viewFormatCount; i++) {
        rlw_val v = rlw_index(r, formats, i);
        views[i] = lookup(r, v, map_TextureFormat, WGPUTextureFormat_Undefined);
        rlw_release(r, v);
    }
    WGPUTexture texture = wgpuDeviceCreateTexture(p->h.device,&desc);
    free(views);
    rlw_release(r, formats);
    if (!texture)
        return RLW_UNDEFINED;
    rlw_val obj = wrap(r,"GPUTexture",(resource){.type=TEXTURE,.h.texture=texture});
    rlw_set(r, obj, "width", rlw_number(r, desc.size.width));
    rlw_set(r, obj, "height", rlw_number(r, desc.size.height));
    rlw_set(r, obj, "depthOrArrayLayers", rlw_number(r, desc.size.depthOrArrayLayers));
    rlw_set(r, obj, "mipLevelCount", rlw_number(r, desc.mipLevelCount));
    rlw_set(r, obj, "sampleCount", rlw_number(r, desc.sampleCount));
    rlw_set(r, obj, "format", rlw_get(r, a[0], "format"));
    rlw_set(r, obj, "usage", rlw_number(r, desc.usage));
    bind(r,obj,"wgpuTextureCreateView",create_view);
    bind(r,obj,"wgpuTextureDestroy",destroy_resource);
    return obj;
}

static WGPUStringView string_view(rlw_realm *r, rlw_val v)
{
    WGPUStringView s = WGPU_STRING_VIEW_INIT;
    s.data = rlw_str(r,v,&s.length);
    return s;
}

static rlw_val create_shader(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r,self,DEVICE);
    if (!p || !n)
        return RLW_UNDEFINED;
    rlw_val code = rlw_get(r,a[0],"code");
    WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
    source.code = string_view(r,code);
    WGPUShaderModuleDescriptor desc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    desc.nextInChain = &source.chain;
    WGPUShaderModule shader = source.code.data ? wgpuDeviceCreateShaderModule(p->h.device,&desc) : NULL;
    rlw_release(r,code);
    return shader ? wrap(r,"GPUShaderModule",(resource){.type=SHADER,.h.shader=shader}) : RLW_UNDEFINED;
}

static const gpu_name map_VertexFormat[] = {
    {"uint8", WGPUVertexFormat_Uint8},
    {"uint8x2", WGPUVertexFormat_Uint8x2},
    {"uint8x4", WGPUVertexFormat_Uint8x4},
    {"sint8", WGPUVertexFormat_Sint8},
    {"sint8x2", WGPUVertexFormat_Sint8x2},
    {"sint8x4", WGPUVertexFormat_Sint8x4},
    {"unorm8", WGPUVertexFormat_Unorm8},
    {"unorm8x2", WGPUVertexFormat_Unorm8x2},
    {"unorm8x4", WGPUVertexFormat_Unorm8x4},
    {"snorm8", WGPUVertexFormat_Snorm8},
    {"snorm8x2", WGPUVertexFormat_Snorm8x2},
    {"snorm8x4", WGPUVertexFormat_Snorm8x4},
    {"uint16", WGPUVertexFormat_Uint16},
    {"uint16x2", WGPUVertexFormat_Uint16x2},
    {"uint16x4", WGPUVertexFormat_Uint16x4},
    {"sint16", WGPUVertexFormat_Sint16},
    {"sint16x2", WGPUVertexFormat_Sint16x2},
    {"sint16x4", WGPUVertexFormat_Sint16x4},
    {"unorm16", WGPUVertexFormat_Unorm16},
    {"unorm16x2", WGPUVertexFormat_Unorm16x2},
    {"unorm16x4", WGPUVertexFormat_Unorm16x4},
    {"snorm16", WGPUVertexFormat_Snorm16},
    {"snorm16x2", WGPUVertexFormat_Snorm16x2},
    {"snorm16x4", WGPUVertexFormat_Snorm16x4},
    {"float16", WGPUVertexFormat_Float16},
    {"float16x2", WGPUVertexFormat_Float16x2},
    {"float16x4", WGPUVertexFormat_Float16x4},
    {"float32", WGPUVertexFormat_Float32},
    {"float32x2", WGPUVertexFormat_Float32x2},
    {"float32x3", WGPUVertexFormat_Float32x3},
    {"float32x4", WGPUVertexFormat_Float32x4},
    {"uint32", WGPUVertexFormat_Uint32},
    {"uint32x2", WGPUVertexFormat_Uint32x2},
    {"uint32x3", WGPUVertexFormat_Uint32x3},
    {"uint32x4", WGPUVertexFormat_Uint32x4},
    {"sint32", WGPUVertexFormat_Sint32},
    {"sint32x2", WGPUVertexFormat_Sint32x2},
    {"sint32x3", WGPUVertexFormat_Sint32x3},
    {"sint32x4", WGPUVertexFormat_Sint32x4},
    {"unorm10-10-10-2", WGPUVertexFormat_Unorm10_10_10_2},
    {"unorm8x4-bgra", WGPUVertexFormat_Unorm8x4BGRA},
    {NULL, 0}
};
static const gpu_name map_VertexStepMode[] = {
    {"vertex", WGPUVertexStepMode_Vertex},
    {"instance", WGPUVertexStepMode_Instance},
    {NULL, 0}
};
static const gpu_name map_IndexFormat[] = {
    {"uint16", WGPUIndexFormat_Uint16},
    {"uint32", WGPUIndexFormat_Uint32},
    {NULL, 0}
};
static const gpu_name map_PrimitiveTopology[] = {
    {"point-list", WGPUPrimitiveTopology_PointList},
    {"line-list", WGPUPrimitiveTopology_LineList},
    {"line-strip", WGPUPrimitiveTopology_LineStrip},
    {"triangle-list", WGPUPrimitiveTopology_TriangleList},
    {"triangle-strip", WGPUPrimitiveTopology_TriangleStrip},
    {NULL, 0}
};
static const gpu_name map_BlendFactor[] = {
    {"zero", WGPUBlendFactor_Zero},
    {"one", WGPUBlendFactor_One},
    {"src", WGPUBlendFactor_Src},
    {"one-minus-src", WGPUBlendFactor_OneMinusSrc},
    {"src-alpha", WGPUBlendFactor_SrcAlpha},
    {"one-minus-src-alpha", WGPUBlendFactor_OneMinusSrcAlpha},
    {"dst", WGPUBlendFactor_Dst},
    {"one-minus-dst", WGPUBlendFactor_OneMinusDst},
    {"dst-alpha", WGPUBlendFactor_DstAlpha},
    {"one-minus-dst-alpha", WGPUBlendFactor_OneMinusDstAlpha},
    {"src-alpha-saturated", WGPUBlendFactor_SrcAlphaSaturated},
    {"constant", WGPUBlendFactor_Constant},
    {"one-minus-constant", WGPUBlendFactor_OneMinusConstant},
    {"src1", WGPUBlendFactor_Src1},
    {"one-minus-src1", WGPUBlendFactor_OneMinusSrc1},
    {"src1-alpha", WGPUBlendFactor_Src1Alpha},
    {"one-minus-src1-alpha", WGPUBlendFactor_OneMinusSrc1Alpha},
    {NULL, 0}
};
static const gpu_name map_BlendOperation[] = {
    {"add", WGPUBlendOperation_Add},
    {"subtract", WGPUBlendOperation_Subtract},
    {"reverse-subtract", WGPUBlendOperation_ReverseSubtract},
    {"min", WGPUBlendOperation_Min},
    {"max", WGPUBlendOperation_Max},
    {NULL, 0}
};
static const gpu_name map_CullMode[] = {
    {"none", WGPUCullMode_None},
    {"front", WGPUCullMode_Front},
    {"back", WGPUCullMode_Back},
    {NULL, 0}
};
static const gpu_name map_FrontFace[] = {
    {"ccw", WGPUFrontFace_CCW},
    {"cw", WGPUFrontFace_CW},
    {NULL, 0}
};

static WGPUBlendComponent blend_component(rlw_realm *r, rlw_val blend, const char *key)
{
    rlw_val o = rlw_get(r, blend, key);
    WGPUBlendComponent b = WGPU_BLEND_COMPONENT_INIT;
    b.operation = field(r, o, "operation", map_BlendOperation, WGPUBlendOperation_Add);
    b.srcFactor = field(r, o, "srcFactor", map_BlendFactor, WGPUBlendFactor_One);
    b.dstFactor = field(r, o, "dstFactor", map_BlendFactor, WGPUBlendFactor_Zero);
    rlw_release(r, o);
    return b;
}

static int vertex_layout(rlw_realm *r, rlw_val obj, WGPUVertexBufferLayout *layout)
{
    *layout = (WGPUVertexBufferLayout)WGPU_VERTEX_BUFFER_LAYOUT_INIT;
    double stride = number(r, obj, "arrayStride", NAN);
    if (!integer(stride, UINT32_MAX))
        return 0;
    layout->arrayStride = (uint64_t)stride;
    layout->stepMode = field(r, obj, "stepMode", map_VertexStepMode, WGPUVertexStepMode_Vertex);
    rlw_val attributes = rlw_get(r, obj, "attributes");
    layout->attributeCount = rlw_length(r, attributes);
    WGPUVertexAttribute *attrs = calloc(layout->attributeCount, sizeof *attrs);
    layout->attributes = attrs;
    int ok = !layout->attributeCount || attrs;
    for (uint32_t i = 0; ok && i < layout->attributeCount; i++) {
        rlw_val attr = rlw_index(r, attributes, i);
        attrs[i] = (WGPUVertexAttribute)WGPU_VERTEX_ATTRIBUTE_INIT;
        attrs[i].format = field(r, attr, "format", map_VertexFormat, 0);
        double offset = number(r, attr, "offset", NAN), location = number(r, attr, "shaderLocation", NAN);
        ok = attrs[i].format && integer(offset, UINT32_MAX) && integer(location, UINT32_MAX);
        if (ok) {
            attrs[i].offset = (uint64_t)offset;
            attrs[i].shaderLocation = (uint32_t)location;
        }
        rlw_release(r, attr);
    }
    rlw_release(r, attributes);
    return ok;
}

static void pipeline_state(rlw_realm *r, rlw_val obj, WGPURenderPipelineDescriptor *d)
{
    rlw_val p = rlw_get(r, obj, "primitive"), m = rlw_get(r, obj, "multisample");
    d->primitive.topology = field(r, p, "topology", map_PrimitiveTopology, WGPUPrimitiveTopology_TriangleList);
    d->primitive.stripIndexFormat = field(r, p, "stripIndexFormat", map_IndexFormat, WGPUIndexFormat_Undefined);
    d->primitive.frontFace = field(r, p, "frontFace", map_FrontFace, WGPUFrontFace_CCW);
    d->primitive.cullMode = field(r, p, "cullMode", map_CullMode, WGPUCullMode_None);
    d->primitive.unclippedDepth = number(r, p, "unclippedDepth", 0) != 0;
    double count = number(r, m, "count", 1), mask = number(r, m, "mask", UINT32_MAX);
    if (integer(count, UINT32_MAX) && integer(mask, UINT32_MAX)) {
        d->multisample.count = (uint32_t)count;
        d->multisample.mask = (uint32_t)mask;
    }
    d->multisample.alphaToCoverageEnabled = number(r, m, "alphaToCoverageEnabled", 0) != 0;
    rlw_release(r, m);
    rlw_release(r, p);
}

static rlw_val set_geometry(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r, self, PASS);
    if (!p || p->generation || n < 2)
        return RLW_UNDEFINED;
    int vertex = rlw_kind(r, a[0]) == RLW_K_NUMBER;
    resource *buffer = get(r, a[vertex ? 1 : 0], BUFFER);
    if (!buffer)
        return RLW_UNDEFINED;
    double offset = n > 2 ? rlw_num(r, a[2]) : 0;
    double size = n > 3 ? rlw_num(r, a[3]) : buffer->size - offset;
    if (!integer(offset, buffer->size) || !integer(size, buffer->size - offset))
        return RLW_UNDEFINED;
    if (vertex && integer(rlw_num(r,a[0]), UINT32_MAX)) {
        wgpuRenderPassEncoderSetVertexBuffer(p->h.pass, (uint32_t)rlw_num(r,a[0]), buffer->h.buffer,
                                             (uint64_t)offset, (uint64_t)size);
    } else if (!vertex) {
        WGPUIndexFormat format = lookup(r, a[1], map_IndexFormat, WGPUIndexFormat_Undefined);
        if (format != WGPUIndexFormat_Undefined)
            wgpuRenderPassEncoderSetIndexBuffer(p->h.pass, buffer->h.buffer, format, (uint64_t)offset, (uint64_t)size);
    }
    return RLW_UNDEFINED;
}

static rlw_val set_viewport(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r, self, PASS);
    if (!p || p->generation || n < 6)
        return RLW_UNDEFINED;
    float v[6];
    for (unsigned i = 0; i < 6; i++) {
        double d = rlw_num(r, a[i]);
        if (!isfinite(d) || d < 0 || d > (i < 4 ? (double)UINT32_MAX : 1.0))
            return RLW_UNDEFINED;
        v[i] = (float)d;
    }
    wgpuRenderPassEncoderSetViewport(p->h.pass, v[0], v[1], v[2], v[3], v[4], v[5]);
    return RLW_UNDEFINED;
}

static rlw_val set_scissor(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r, self, PASS);
    if (!p || p->generation || n < 4)
        return RLW_UNDEFINED;
    uint32_t rect[4];
    for (unsigned i = 0; i < 4; i++) {
        double d = rlw_num(r, a[i]);
        if (!integer(d, UINT32_MAX))
            return RLW_UNDEFINED;
        rect[i] = (uint32_t)d;
    }
    wgpuRenderPassEncoderSetScissorRect(p->h.pass, rect[0], rect[1], rect[2], rect[3]);
    return RLW_UNDEFINED;
}

static rlw_val draw_indexed(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r, self, PASS);
    if (!p || p->generation || !n || n > 5)
        return RLW_UNDEFINED;
    double v[] = {0, 1, 0, 0, 0};
    for (unsigned i = 0; i < n; i++) {
        v[i] = rlw_num(r, a[i]);
        if (!integer(i == 3 ? v[i] - INT32_MIN : v[i], UINT32_MAX))
            return RLW_UNDEFINED;
    }
    wgpuRenderPassEncoderDrawIndexed(p->h.pass, (uint32_t)v[0], (uint32_t)v[1], (uint32_t)v[2],
                                     (int32_t)v[3], (uint32_t)v[4]);
    return RLW_UNDEFINED;
}

static rlw_val create_pipeline(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r,self,DEVICE);
    rlw_val handle = n ? rlw_get(r, a[0], "layout") : RLW_UNDEFINED;
    resource *layout = get(r, handle, PIPE_LAYOUT);
    rlw_release(r, handle);
    if (!p || !n || (!layout && !equals(r,a[0],"layout","auto")))
        return RLW_UNDEFINED;
    rlw_val vertex = rlw_get(r,a[0],"vertex"), fragment = rlw_get(r,a[0],"fragment");
    rlw_val vm = rlw_get(r,vertex,"module"), fm = rlw_get(r,fragment,"module");
    rlw_val vs = rlw_get(r,vertex,"entryPoint"), fs = rlw_get(r,fragment,"entryPoint");
    rlw_val targets = rlw_get(r,fragment,"targets"), target = rlw_index(r,targets,0);
    resource *v = get(r,vm,SHADER), *f = get(r,fm,SHADER);
    WGPUColorTargetState color = WGPU_COLOR_TARGET_STATE_INIT;
    color.format = field(r, target, "format", map_TextureFormat, WGPUTextureFormat_Undefined);
    rlw_val blend = rlw_get(r, target, "blend"), buffers = rlw_get(r, vertex, "buffers");
    WGPUBlendState state = WGPU_BLEND_STATE_INIT;
    if (rlw_kind(r, blend) == RLW_K_OBJECT) {
        state.color = blend_component(r, blend, "color");
        state.alpha = blend_component(r, blend, "alpha");
        color.blend = &state;
    }
    double mask = number(r, target, "writeMask", WGPUColorWriteMask_All);
    uint32_t count = rlw_length(r, buffers);
    WGPUVertexBufferLayout *layouts = calloc(count, sizeof *layouts);
    int ok = (!count || layouts) && integer(mask, WGPUColorWriteMask_All);
    if (ok)
        color.writeMask = (uint32_t)mask;
    for (uint32_t i = 0; ok && i < count; i++) {
        rlw_val b = rlw_index(r, buffers, i);
        ok = vertex_layout(r, b, &layouts[i]);
        rlw_release(r, b);
    }
    WGPURenderPipeline pipeline = NULL;
    if (ok && v && f && rlw_length(r,targets)==1 && color.format != WGPUTextureFormat_Undefined) {
        WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
        frag.module = f->h.shader;
        frag.entryPoint = string_view(r,fs);
        frag.targetCount = 1;
        frag.targets = &color;
        WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        desc.layout = layout ? layout->h.pipe_layout : NULL;
        pipeline_state(r, a[0], &desc);
        desc.vertex.bufferCount = count;
        desc.vertex.buffers = layouts;
        desc.vertex.module = v->h.shader;
        desc.vertex.entryPoint = string_view(r,vs);
        desc.fragment = &frag;
        pipeline = wgpuDeviceCreateRenderPipeline(p->h.device,&desc);
    }
    for (uint32_t i = 0; layouts && i < count; i++)
        free((void *)layouts[i].attributes);
    free(layouts);
    rlw_release(r,blend); rlw_release(r,buffers);
    rlw_release(r,target); rlw_release(r,targets);
    rlw_release(r,vs); rlw_release(r,fs); rlw_release(r,vm); rlw_release(r,fm);
    rlw_release(r,vertex); rlw_release(r,fragment);
    return pipeline ? wrap(r,"GPURenderPipeline",(resource){.type=PIPELINE,.h.pipeline=pipeline}) : RLW_UNDEFINED;
}

static rlw_val set_pipeline(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r,self,PASS), *pipe = n ? get(r,a[0],PIPELINE) : NULL;
    if (p && !p->generation && pipe)
        wgpuRenderPassEncoderSetPipeline(p->h.pass,pipe->h.pipeline);
    return RLW_UNDEFINED;
}

static rlw_val draw(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r,self,PASS);
    if (!p || p->generation || !n || n>4)
        return RLW_UNDEFINED;
    uint32_t args[] = {0,1,0,0};
    for (unsigned i=0;i<n;i++) {
        double val = rlw_num(r,a[i]);
        if (!integer(val,UINT32_MAX))
            return RLW_UNDEFINED;
        args[i] = (uint32_t)val;
    }
    wgpuRenderPassEncoderDraw(p->h.pass,args[0],args[1],args[2],args[3]);
    return RLW_UNDEFINED;
}

static rlw_val end_pass(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    resource *p = get(r,self,PASS);
    if (p && !p->generation) {
        wgpuRenderPassEncoderEnd(p->h.pass);
        p->generation++;
    }
    return RLW_UNDEFINED;
}

static rlw_val begin_pass(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r,self,ENCODER);
    if (!p || p->generation || !n)
        return RLW_UNDEFINED;
    rlw_val colors = rlw_get(r,a[0],"colorAttachments");
    unsigned count = rlw_length(r,colors);
    WGPURenderPassColorAttachment attachments[8];
    int ok = count && count <= 8;
    for (unsigned i=0;ok && i<count;i++) {
        rlw_val item = rlw_index(r,colors,i), view = rlw_get(r,item,"view"), clear = rlw_get(r,item,"clearValue");
        resource *v = get(r,view,VIEW);
        WGPURenderPassColorAttachment c = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        c.view = v ? v->h.view : NULL;
        c.loadOp = equals(r,item,"loadOp","clear") ? WGPULoadOp_Clear : WGPULoadOp_Load;
        c.storeOp = equals(r,item,"storeOp","store") ? WGPUStoreOp_Store : WGPUStoreOp_Discard;
        double values[4];
        const char *names[] = {"r","g","b","a"};
        ok = c.view != NULL;
        for (unsigned j=0;j<4;j++) {
            rlw_val x = rlw_index(r,clear,j);
            values[j] = x == RLW_UNDEFINED ? number(r,clear,names[j],0) : rlw_num(r,x);
            ok = ok && isfinite(values[j]);
            rlw_release(r,x);
        }
        c.clearValue = (WGPUColor){values[0],values[1],values[2],values[3]};
        attachments[i] = c;
        rlw_release(r,clear); rlw_release(r,view); rlw_release(r,item);
    }
    rlw_release(r,colors);
    if (!ok)
        return RLW_UNDEFINED;
    WGPURenderPassDescriptor desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    desc.colorAttachmentCount = count;
    desc.colorAttachments = attachments;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(p->h.encoder,&desc);
    if (!pass)
        return RLW_UNDEFINED;
    rlw_val obj = wrap(r,"GPURenderPassEncoder",(resource){.type=PASS,.h.pass=pass});
    bind(r,obj,"wgpuRenderPassEncoderSetPipeline",set_pipeline);
    bind(r,obj,"wgpuRenderPassEncoderSetBindGroup",set_group);
    bind(r,obj,"wgpuRenderPassEncoderSetVertexBuffer",set_geometry);
    bind(r,obj,"wgpuRenderPassEncoderSetIndexBuffer",set_geometry);
    bind(r,obj,"wgpuRenderPassEncoderDrawIndexed",draw_indexed);
    bind(r,obj,"wgpuRenderPassEncoderSetScissorRect",set_scissor);
    bind(r,obj,"wgpuRenderPassEncoderSetViewport",set_viewport);
    bind(r,obj,"wgpuRenderPassEncoderDraw",draw);
    bind(r,obj,"wgpuRenderPassEncoderEnd",end_pass);
    return obj;
}

static rlw_val finish(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    resource *p = get(r,self,ENCODER);
    if (!p || p->generation)
        return RLW_UNDEFINED;
    p->generation++;
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(p->h.encoder,NULL);
    return cmd ? wrap(r,"GPUCommandBuffer",(resource){.type=COMMANDS,.h.commands=cmd}) : RLW_UNDEFINED;
}

static rlw_val create_encoder(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    resource *p = get(r,self,DEVICE);
    if (!p)
        return RLW_UNDEFINED;
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(p->h.device,NULL);
    if (!encoder)
        return RLW_UNDEFINED;
    rlw_val obj = wrap(r,"GPUCommandEncoder",(resource){.type=ENCODER,.h.encoder=encoder});
    bind(r,obj,"wgpuCommandEncoderBeginRenderPass",begin_pass);
    bind(r,obj,"wgpuCommandEncoderFinish",finish);
    return obj;
}

typedef struct { atomic_int refs, status; } completion;

static void drop_completion(void *data)
{
    completion *c = data;
    if (atomic_fetch_sub(&c->refs,1)==1)
        free(c);
}

static void finished(WGPUQueueWorkDoneStatus status, WGPUStringView msg, void *data, void *unused)
{
    (void)msg; (void)unused;
    completion *c = data;
    atomic_store(&c->status,status==WGPUQueueWorkDoneStatus_Success ? 1 : -1);
    drop_completion(c);
}

static void poll_submissions(rlw_realm *r, rlw_val self)
{
    resource *p = get(r,self,QUEUE);
    wgpuDevicePoll(p->queue_device,0,NULL);
    rlw_val list = rlw_get(r,self,"\001work"), remaining = rlw_array(r);
    for (uint32_t i=0; i<rlw_length(r,list); ++i) {
        rlw_val item = rlw_index(r,list,i), state = rlw_get(r,item,"state");
        completion *c = rlw_host_ptr(r,state,0x57444f4e);
        int status = atomic_load(&c->status);
        rlw_release(r,state);
        if (!status) {
            rlw_push(r,remaining,item);
            continue;
        }
        rlw_val fn = rlw_get(r,item,status>0 ? "resolve" : "reject");
        rlw_release(r,rlw_call(r,fn,RLW_UNDEFINED,NULL,0));
        rlw_release(r,fn);
        rlw_release(r,item);
    }
    if (!rlw_length(r,remaining))
        rlw_watch(r,self,NULL);
    rlw_set(r,self,"\001work",remaining);
    rlw_release(r,list);
}

static rlw_val submitted(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    resource *p = get(r,self,QUEUE);
    if (!p)
        return RLW_UNDEFINED;
    completion *c = malloc(sizeof *c);
    if (!c)
        rl_stop("wasm", "WebAssembly cannot allocate a WebGPU completion callback");
    atomic_init(&c->refs,2);
    atomic_init(&c->status,0);
    rlw_val resolve, reject, promise = rlw_promise(r,&resolve,&reject);
    rlw_val list = rlw_get(r,self,"\001work"), item = rlw_object(r);
    rlw_set(r,item,"resolve",resolve);
    rlw_set(r,item,"reject",reject);
    rlw_set(r,item,"state",rlw_host(r,0x57444f4e,c,drop_completion));
    rlw_push(r,list,item);
    rlw_release(r,list);
    WGPUQueueWorkDoneCallbackInfo cb = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_AllowSpontaneous;
    cb.callback = finished;
    cb.userdata1 = c;
    wgpuQueueOnSubmittedWorkDone(p->h.queue,cb);
    rlw_watch(r,self,poll_submissions);
    return promise;
}

static rlw_val submit(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r,self,QUEUE);
    if (!p || !n)
        return RLW_UNDEFINED;
    unsigned count = rlw_length(r,a[0]);
    WGPUCommandBuffer *cmd = calloc(count,sizeof *cmd);
    if (count && !cmd)
        rl_stop("wasm", "WebAssembly cannot allocate the WebGPU command buffer list");
    for (unsigned i=0;i<count;i++) {
        rlw_val v = rlw_index(r,a[0],i);
        resource *c = get(r,v,COMMANDS);
        rlw_release(r,v);
        if (!c || c->generation) {
            free(cmd);
            return RLW_UNDEFINED;
        }
        c->generation++;
        cmd[i] = c->h.commands;
    }
    wgpuQueueSubmit(p->h.queue,count,cmd);
    free(cmd);
    return RLW_UNDEFINED;
}

static void map_done(WGPUMapAsyncStatus status, WGPUStringView message, void *user, void *unused)
{
    (void)message; (void)unused;
    *(int *)user = status == WGPUMapAsyncStatus_Success;
}

static int read_rgba(rlw_realm *r, rlw_val device, rlw_val texture, uint8_t *pixel,
                     size_t capacity, uint32_t width, uint32_t height)
{
    resource *d = get(r,device,DEVICE), *t = get(r,texture,TEXTURE);
    if (!d || !t || !(wgpuTextureGetUsage(t->h.texture) & WGPUTextureUsage_CopySrc))
        return 0;
    WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    if (!pixel || !width || !height || width > (UINT32_MAX - 255) / 4 || (uint64_t)width * height * 4 > capacity)
        return 0;
    uint32_t stride = (width * 4 + 255) & ~255u;
    desc.size = (uint64_t)stride * height;
    desc.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
    WGPUBuffer buffer = wgpuDeviceCreateBuffer(d->h.device,&desc);
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(d->h.device,NULL);
    WGPUTexelCopyBufferInfo dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    dst.buffer = buffer;
    dst.layout.bytesPerRow = stride;
    WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    src.texture = t->h.texture;
    WGPUExtent3D extent = {width,height,1};
    wgpuCommandEncoderCopyTextureToBuffer(encoder,&src,&dst,&extent);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(encoder,NULL);
    WGPUQueue queue = wgpuDeviceGetQueue(d->h.device);
    wgpuQueueSubmit(queue,1,&cmd);
    int ok = 0;
    WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    cb.callback = map_done;
    cb.userdata1 = &ok;
    cb.mode = WGPUCallbackMode_AllowSpontaneous;
    wgpuBufferMapAsync(buffer,WGPUMapMode_Read,0,desc.size,cb);
    wgpuDevicePoll(d->h.device,1,NULL);
    if (ok) {
        const uint8_t *src_bytes = wgpuBufferGetConstMappedRange(buffer, 0, desc.size);
        for (uint32_t i = 0; i < height; i++)
            memcpy(pixel + (size_t)i * width * 4, src_bytes + (size_t)i * stride, width * 4);
        wgpuBufferUnmap(buffer);
    }
    wgpuQueueRelease(queue);
    wgpuCommandBufferRelease(cmd);
    wgpuCommandEncoderRelease(encoder);
    wgpuBufferRelease(buffer);
    return ok;
}

int rlw_gpu_read_pixel(rlw_realm *r, rlw_val device, rlw_val texture, uint8_t pixel[4])
{
    return read_rgba(r, device, texture, pixel, 4, 1, 1);
}

int rlw_gpu_present(rlw_realm *r, rlw_val context, uint8_t *rgba, size_t capacity)
{
    rlw_val device = rlw_get(r, context, "\001device");
    rlw_val texture = rlw_get(r, context, "\001frame");
    resource *t = get(r, texture, TEXTURE);
    int ok = t && read_rgba(r, device, texture, rgba, capacity,
                            wgpuTextureGetWidth(t->h.texture), wgpuTextureGetHeight(t->h.texture));
    if (ok)
        rlw_set(r, context, "\001frame", RLW_UNDEFINED);
    rlw_release(r, texture);
    rlw_release(r, device);
    return ok;
}

static rlw_val canvas_format(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)self; (void)a; (void)n;
    return rlw_string(r, "rgba8unorm", 10);
}

static rlw_val configure(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    rlw_val device = n ? rlw_get(r, a[0], "device") : RLW_UNDEFINED;
    if (n && (!get(r, device, DEVICE) || !equals(r, a[0], "format", "rgba8unorm"))) {
        rlw_release(r, device);
        return RLW_UNDEFINED;
    }
    rlw_set(r, self, "\001frame", RLW_UNDEFINED);
    rlw_set(r, self, "\001device", device);
    rlw_set(r, self, "\001usage", n ? rlw_number(r, number(r, a[0], "usage", 16)) : RLW_UNDEFINED);
    return RLW_UNDEFINED;
}

static rlw_val acquire(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    rlw_val texture = rlw_get(r, self, "\001frame");
    if (texture != RLW_UNDEFINED)
        return texture;
    rlw_val device = rlw_get(r, self, "\001device");
    if (device == RLW_UNDEFINED)
        return RLW_UNDEFINED;
    double usage = number(r, self, "\001usage", 16);
    if (integer(usage, 31) && usage > 0) {
        rlw_val desc = rlw_object(r);
        rlw_set(r, desc, "size", rlw_retain(r, self));
        rlw_set(r, desc, "format", canvas_format(r, NULL, self, NULL, 0));
        rlw_set(r, desc, "usage", rlw_number(r, (unsigned)usage | WGPUTextureUsage_CopySrc));
        texture = create_texture(r, NULL, device, &desc, 1);
        rlw_set(r, self, "\001frame", rlw_retain(r, texture));
        rlw_release(r, desc);
    }
    rlw_release(r, device);
    return texture;
}

static rlw_val context_new(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    if (!get(r, self, INSTANCE) || !n ||
        !(rlw_instanceof(r, a[0], "HTMLCanvasElement") || rlw_instanceof(r, a[0], "OffscreenCanvas")))
        return RLW_UNDEFINED;
    rlw_val context = rlw_instance(r, "GPUCanvasContext");
    rlw_set(r, context, "width", rlw_get(r, a[0], "width"));
    rlw_set(r, context, "height", rlw_get(r, a[0], "height"));
    rlw_set(r, context, "configure", rlw_function(r, configure, NULL));
    rlw_set(r, context, "unconfigure", rlw_function(r, configure, NULL));
    rlw_set(r, context, "getCurrentTexture", rlw_function(r, acquire, NULL));
    return context;
}

static void device_done(WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView msg, void *user, void *unused)
{
    (void)unused;
    if (status == WGPURequestDeviceStatus_Success)
        *(WGPUDevice *)user = device;
    else
        fprintf(stderr,"WebGPU device: %.*s\n",(int)msg.length,msg.data);
}

static const struct {
    const char *key;
    WGPUFeatureName feature;
} feature_names[] = {
    {"core-features-and-limits", WGPUFeatureName_CoreFeaturesAndLimits},
    {"depth-clip-control", WGPUFeatureName_DepthClipControl},
    {"depth32float-stencil8", WGPUFeatureName_Depth32FloatStencil8},
    {"texture-compression-bc", WGPUFeatureName_TextureCompressionBC},
    {"texture-compression-bc-sliced-3d", WGPUFeatureName_TextureCompressionBCSliced3D},
    {"texture-compression-etc2", WGPUFeatureName_TextureCompressionETC2},
    {"texture-compression-astc", WGPUFeatureName_TextureCompressionASTC},
    {"texture-compression-astc-sliced-3d", WGPUFeatureName_TextureCompressionASTCSliced3D},
    {"timestamp-query", WGPUFeatureName_TimestampQuery},
    {"indirect-first-instance", WGPUFeatureName_IndirectFirstInstance},
    {"shader-f16", WGPUFeatureName_ShaderF16},
    {"rg11b10ufloat-renderable", WGPUFeatureName_RG11B10UfloatRenderable},
    {"bgra8unorm-storage", WGPUFeatureName_BGRA8UnormStorage},
    {"float32-filterable", WGPUFeatureName_Float32Filterable},
    {"float32-blendable", WGPUFeatureName_Float32Blendable},
    {"clip-distances", WGPUFeatureName_ClipDistances},
    {"dual-source-blending", WGPUFeatureName_DualSourceBlending},
    {"subgroups", WGPUFeatureName_Subgroups},
    {"texture-formats-tier1", WGPUFeatureName_TextureFormatsTier1},
    {"texture-formats-tier2", WGPUFeatureName_TextureFormatsTier2},
    {"primitive-index", WGPUFeatureName_PrimitiveIndex},
    {"texture-component-swizzle", WGPUFeatureName_TextureComponentSwizzle},
 };

#define GPU_LIMITS(X) \
    X(maxTextureDimension1D, 32) \
    X(maxTextureDimension2D, 32) \
    X(maxTextureDimension3D, 32) \
    X(maxTextureArrayLayers, 32) \
    X(maxBindGroups, 32) \
    X(maxBindGroupsPlusVertexBuffers, 32) \
    X(maxBindingsPerBindGroup, 32) \
    X(maxDynamicUniformBuffersPerPipelineLayout, 32) \
    X(maxDynamicStorageBuffersPerPipelineLayout, 32) \
    X(maxSampledTexturesPerShaderStage, 32) \
    X(maxSamplersPerShaderStage, 32) \
    X(maxStorageBuffersPerShaderStage, 32) \
    X(maxStorageTexturesPerShaderStage, 32) \
    X(maxUniformBuffersPerShaderStage, 32) \
    X(maxUniformBufferBindingSize, 64) \
    X(maxStorageBufferBindingSize, 64) \
    X(minUniformBufferOffsetAlignment, 32) \
    X(minStorageBufferOffsetAlignment, 32) \
    X(maxVertexBuffers, 32) \
    X(maxBufferSize, 64) \
    X(maxVertexAttributes, 32) \
    X(maxVertexBufferArrayStride, 32) \
    X(maxInterStageShaderVariables, 32) \
    X(maxColorAttachments, 32) \
    X(maxColorAttachmentBytesPerSample, 32) \
    X(maxComputeWorkgroupStorageSize, 32) \
    X(maxComputeInvocationsPerWorkgroup, 32) \
    X(maxComputeWorkgroupSizeX, 32) \
    X(maxComputeWorkgroupSizeY, 32) \
    X(maxComputeWorkgroupSizeZ, 32) \
    X(maxComputeWorkgroupsPerDimension, 32) \
    X(maxImmediateSize, 32)

static rlw_val has_feature(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)data;
    const char *name = n ? rlw_str(r, args[0], NULL) : NULL;
    rlw_val supported = name ? rlw_get(r, self, name) : RLW_UNDEFINED;
    int yes = supported == RLW_TRUE;
    rlw_release(r, supported);
    return rlw_bool(yes);
}

static void capabilities(rlw_realm *r, rlw_val obj, WGPUAdapter adapter, WGPUDevice device)
{
    WGPUSupportedFeatures supported = WGPU_SUPPORTED_FEATURES_INIT;
    WGPULimits limits = WGPU_LIMITS_INIT;
    WGPUStatus status;
    if (adapter) {
        wgpuAdapterGetFeatures(adapter, &supported);
        status = wgpuAdapterGetLimits(adapter, &limits);
    } else {
        wgpuDeviceGetFeatures(device, &supported);
        status = wgpuDeviceGetLimits(device, &limits);
    }
    rlw_val features = rlw_instance(r, "GPUSupportedFeatures");
    rlw_set(r, features, "has", rlw_function(r, has_feature, NULL));
    unsigned count = 0;
    for (size_t i = 0; i < sizeof feature_names / sizeof *feature_names; i++) {
        for (size_t j = 0; j < supported.featureCount; j++) {
            if (supported.features[j] == feature_names[i].feature) {
                rlw_set(r, features, feature_names[i].key, RLW_TRUE);
                count++;
                break;
            }
        }
    }
    wgpuSupportedFeaturesFreeMembers(supported);
    rlw_set(r, features, "size", rlw_number(r, count));
    rlw_set(r, obj, "features", features);
    if (status == WGPUStatus_Success) {
        rlw_val values = rlw_instance(r, "GPUSupportedLimits");
#define PUBLISH(name, bits) if (limits.name != UINT##bits##_MAX) rlw_set(r, values, #name, rlw_number(r, limits.name));
        GPU_LIMITS(PUBLISH)
#undef PUBLISH
        rlw_set(r, obj, "limits", values);
    }
}

static int device_options(rlw_realm *r, rlw_val options, WGPUDeviceDescriptor *desc,
                          WGPUFeatureName *features, WGPULimits *limits)
{
    rlw_val requested = rlw_get(r, options, "requiredFeatures");
    int valid = 1;
    for (uint32_t i = 0; valid && i < rlw_length(r, requested); i++) {
        rlw_val value = rlw_index(r, requested, i);
        const char *key = rlw_str(r, value, NULL);
        valid = 0;
        for (size_t j = 0; key && j < sizeof feature_names / sizeof *feature_names; j++) {
            if (strcmp(key, feature_names[j].key))
                continue;
            WGPUFeatureName f = feature_names[j].feature;
            size_t k = 0;
            while (k < desc->requiredFeatureCount && features[k] != f)
                k++;
            if (k == desc->requiredFeatureCount)
                features[desc->requiredFeatureCount++] = f;
            valid = 1;
            break;
        }
        rlw_release(r, value);
    }
    rlw_release(r, requested);
    if (desc->requiredFeatureCount)
        desc->requiredFeatures = features;
    rlw_val values = rlw_get(r, options, "requiredLimits");
    if (rlw_kind(r, values) == RLW_K_OBJECT) {
#define REQUEST(name, bits) do { \
        rlw_val v = rlw_get(r, values, #name); \
        if (v != RLW_UNDEFINED) { \
            double d = rlw_num(r, v); \
            if (!integer(d, bits == 32 ? UINT32_MAX : 9007199254740991.0)) valid = 0; \
            else limits->name = (uint##bits##_t)d; \
        } \
        rlw_release(r, v); \
    } while (0);
        GPU_LIMITS(REQUEST)
#undef REQUEST
        desc->requiredLimits = limits;
    }
    rlw_release(r, values);
    return valid;
}
#undef GPU_LIMITS

static rlw_val request_device(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)data; (void)args; (void)n;
    resource *p = get(r,self,ADAPTER);
    if (!p)
        return RLW_UNDEFINED;
    WGPUDevice device = NULL;
    WGPURequestDeviceCallbackInfo cb = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    cb.callback = device_done;
    cb.mode = WGPUCallbackMode_AllowSpontaneous;
    cb.userdata1 = &device;
    WGPUDeviceDescriptor desc = WGPU_DEVICE_DESCRIPTOR_INIT;
    WGPUFeatureName features[sizeof feature_names / sizeof *feature_names];
    WGPULimits limits = WGPU_LIMITS_INIT;
    if (n && !device_options(r, args[0], &desc, features, &limits))
        return rlw_resolved(r, RLW_NULL);
    lost_device *loss = register_device();
    desc.deviceLostCallbackInfo.callback = device_lost;
    desc.deviceLostCallbackInfo.userdata1 = (void *)loss->id;
    desc.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
    wgpuAdapterRequestDevice(p->h.adapter,&desc,cb);
    if (!device) {
        unregister_device(loss);
        return rlw_resolved(r,RLW_NULL);
    }
    rlw_val object = wrap(r,"GPUDevice",(resource){.type=DEVICE,.h.device=device,.loss=loss});
    rlw_val resolve;
    rlw_set(r, object, "lost", rlw_promise(r, &resolve, NULL));
    rlw_set(r, object, "\001resolveLost", resolve);
    rlw_watch(r, object, poll_loss);
    bind(r, object, "wgpuDeviceDestroy", destroy_device);
    capabilities(r, object, NULL, device);
    wgpuDeviceAddRef(device);
    rlw_val queue = wrap(r,"GPUQueue",(resource){.type=QUEUE,.h.queue=wgpuDeviceGetQueue(device),.queue_device=device});
    rlw_set(r,queue,"\001work",rlw_array(r));
    bind(r,queue,"wgpuQueueOnSubmittedWorkDone",submitted);
    bind(r,queue,"wgpuQueueWriteTexture",write_texture);
    bind(r,queue,"wgpuQueueWriteBuffer",write_buffer);
    bind(r,queue,"wgpuQueueSubmit",submit);
    bind(r,object,"wgpuDeviceCreateBindGroupLayout",create_group_layout);
    bind(r,object,"wgpuDeviceCreatePipelineLayout",create_pipe_layout);
    bind(r,object,"wgpuDeviceCreateSampler",create_sampler);
    bind(r,object,"wgpuDeviceCreateBindGroup",create_group);
    rlw_set(r,object,"queue",queue);
    bind(r,object,"wgpuDeviceCreateCommandEncoder",create_encoder);
    bind(r,object,"wgpuDeviceCreateTexture",create_texture);
    bind(r,object,"wgpuDeviceCreateShaderModule",create_shader);
    bind(r,object,"wgpuDeviceCreateRenderPipeline",create_pipeline);
    bind(r,object,"wgpuDeviceCreateBuffer",create_buffer);
    bind(r,object,"wgpuDevicePushErrorScope",push_scope);
    bind(r,object,"wgpuDevicePopErrorScope",pop_scope);
    rlw_val promise = rlw_resolved(r,object);
    rlw_release(r,object);
    return promise;
}

static void adapter_done(WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView msg, void *user, void *unused)
{
    (void)unused;
    if (status == WGPURequestAdapterStatus_Success)
        *(WGPUAdapter *)user = adapter;
    else
        fprintf(stderr,"WebGPU adapter: %.*s\n",(int)msg.length,msg.data);
}

static rlw_val request_adapter(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)data; (void)args; (void)n;
    resource *p = get(r,self,INSTANCE);
    if (!p)
        return RLW_UNDEFINED;
    WGPUAdapter adapter = NULL;
    WGPURequestAdapterCallbackInfo cb = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
    cb.callback = adapter_done;
    cb.mode = WGPUCallbackMode_AllowSpontaneous;
    cb.userdata1 = &adapter;
    wgpuInstanceRequestAdapter(p->h.instance,NULL,cb);
    if (!adapter)
        return rlw_resolved(r,RLW_NULL);
    rlw_val object = wrap(r,"GPUAdapter",(resource){.type=ADAPTER,.h.adapter=adapter});
    capabilities(r, object, adapter, NULL);
    WGPUAdapterInfo details = WGPU_ADAPTER_INFO_INIT;
    if (wgpuAdapterGetInfo(adapter,&details)==WGPUStatus_Success) {
        rlw_val info = rlw_instance(r,"GPUAdapterInfo");
        rlw_val fallback = rlw_bool(details.adapterType==WGPUAdapterType_CPU);
        rlw_set(r,info,"isFallbackAdapter",fallback);
        rlw_set(r,object,"isFallbackAdapter",fallback);
        rlw_set(r,object,"info",info);
        wgpuAdapterInfoFreeMembers(details);
    }
    bind(r,object,"wgpuAdapterRequestDevice",request_device);
    rlw_val promise = rlw_resolved(r,object);
    rlw_release(r,object);
    return promise;
}

rlw_val rlw_gpu_new(rlw_realm *r)
{
    WGPUInstance instance = wgpuCreateInstance(NULL);
    if (!instance)
        return RLW_UNDEFINED;
    rlw_val gpu = wrap(r,"GPU",(resource){.type=INSTANCE,.h.instance=instance});
    bind(r,gpu,"wgpuInstanceRequestAdapter",request_adapter);
    rlw_set(r, gpu, "getPreferredCanvasFormat", rlw_function(r, canvas_format, NULL));
    rlw_set(r, gpu, "\001canvas", rlw_function(r, context_new, NULL));
    return gpu;
}
