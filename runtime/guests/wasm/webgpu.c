#include "webgpu.h"
#include <webgpu-headers/webgpu.h>
#include <wgpu.h>
#include <math.h>
#include <pthread.h>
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

typedef enum { INSTANCE, ADAPTER, DEVICE, BUFFER, RANGE, QUEUE, TEXTURE, VIEW, ENCODER, PASS, COMMANDS, SHADER, PIPELINE } kind;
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
        abort();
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
            abort();
        memcpy(p->message, s, n);
        p->message[n] = 0;
        p->reason = reason;
        break;
    }
    pthread_mutex_unlock(&loss_lock);
}

typedef struct resource {
    lost_device *loss;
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
    case QUEUE: wgpuQueueRelease(obj->h.queue); break;
    case TEXTURE: wgpuTextureRelease(obj->h.texture); break;
    case VIEW: wgpuTextureViewRelease(obj->h.view); break;
    case ENCODER: wgpuCommandEncoderRelease(obj->h.encoder); break;
    case PASS: wgpuRenderPassEncoderRelease(obj->h.pass); break;
    case COMMANDS: wgpuCommandBufferRelease(obj->h.commands); break;
    case SHADER: wgpuShaderModuleRelease(obj->h.shader); break;
    case PIPELINE: wgpuRenderPipelineRelease(obj->h.pipeline); break;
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
    abort();
}

static rlw_val wrap(rlw_realm *r, const char *name, resource obj)
{
    resource *p = malloc(sizeof *p);
    if (!p)
        abort();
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

static rlw_val create_view(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    resource *p = get(r,self,TEXTURE);
    if (!p)
        return RLW_UNDEFINED;
    WGPUTextureView view = wgpuTextureCreateView(p->h.texture,NULL);
    return view ? wrap(r,"GPUTextureView",(resource){.type=VIEW,.h.view=view}) : RLW_UNDEFINED;
}

static rlw_val create_texture(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r,self,DEVICE);
    if (!p || !n)
        return RLW_UNDEFINED;
    rlw_val size = rlw_get(r,a[0],"size");
    double width = number(r,size,"width",0), height = number(r,size,"height",1);
    double layers = number(r,size,"depthOrArrayLayers",1), usage = number(r,a[0],"usage",0);
    rlw_release(r,size);
    if (!integer(width,UINT32_MAX) || !integer(height,UINT32_MAX) || !integer(layers,UINT32_MAX) ||
        !integer(usage,31) || !width || !height || !layers || !usage)
        return RLW_UNDEFINED;
    WGPUTextureDescriptor desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
    if (equals(r,a[0],"format","rgba8unorm")) desc.format = WGPUTextureFormat_RGBA8Unorm;
    else if (equals(r,a[0],"format","bgra8unorm")) desc.format = WGPUTextureFormat_BGRA8Unorm;
    else return RLW_UNDEFINED;
    desc.usage = (uint64_t)usage;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size = (WGPUExtent3D){(uint32_t)width,(uint32_t)height,(uint32_t)layers};
    WGPUTexture texture = wgpuDeviceCreateTexture(p->h.device,&desc);
    if (!texture)
        return RLW_UNDEFINED;
    rlw_val obj = wrap(r,"GPUTexture",(resource){.type=TEXTURE,.h.texture=texture});
    bind(r,obj,"wgpuTextureCreateView",create_view);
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

static rlw_val create_pipeline(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r,self,DEVICE);
    if (!p || !n || !equals(r,a[0],"layout","auto"))
        return RLW_UNDEFINED;
    rlw_val vertex = rlw_get(r,a[0],"vertex"), fragment = rlw_get(r,a[0],"fragment");
    rlw_val vm = rlw_get(r,vertex,"module"), fm = rlw_get(r,fragment,"module");
    rlw_val vs = rlw_get(r,vertex,"entryPoint"), fs = rlw_get(r,fragment,"entryPoint");
    rlw_val targets = rlw_get(r,fragment,"targets"), target = rlw_index(r,targets,0);
    resource *v = get(r,vm,SHADER), *f = get(r,fm,SHADER);
    WGPUColorTargetState color = WGPU_COLOR_TARGET_STATE_INIT;
    if (equals(r,target,"format","rgba8unorm")) color.format = WGPUTextureFormat_RGBA8Unorm;
    if (equals(r,target,"format","bgra8unorm")) color.format = WGPUTextureFormat_BGRA8Unorm;
    WGPURenderPipeline pipeline = NULL;
    if (v && f && rlw_length(r,targets)==1 && color.format != WGPUTextureFormat_Undefined) {
        WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
        frag.module = f->h.shader;
        frag.entryPoint = string_view(r,fs);
        frag.targetCount = 1;
        frag.targets = &color;
        WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        desc.vertex.module = v->h.shader;
        desc.vertex.entryPoint = string_view(r,vs);
        desc.fragment = &frag;
        pipeline = wgpuDeviceCreateRenderPipeline(p->h.device,&desc);
    }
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

static rlw_val submit(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    resource *p = get(r,self,QUEUE);
    if (!p || !n)
        return RLW_UNDEFINED;
    unsigned count = rlw_length(r,a[0]);
    WGPUCommandBuffer *cmd = calloc(count,sizeof *cmd);
    if (count && !cmd)
        abort();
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
    rlw_val queue = wrap(r,"GPUQueue",(resource){.type=QUEUE,.h.queue=wgpuDeviceGetQueue(device)});
    bind(r,queue,"wgpuQueueSubmit",submit);
    rlw_set(r,object,"queue",queue);
    bind(r,object,"wgpuDeviceCreateCommandEncoder",create_encoder);
    bind(r,object,"wgpuDeviceCreateTexture",create_texture);
    bind(r,object,"wgpuDeviceCreateShaderModule",create_shader);
    bind(r,object,"wgpuDeviceCreateRenderPipeline",create_pipeline);
    bind(r,object,"wgpuDeviceCreateBuffer",create_buffer);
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