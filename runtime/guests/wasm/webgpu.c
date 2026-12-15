#include "webgpu.h"
#include <webgpu-headers/webgpu.h>
#include <math.h>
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

typedef enum { INSTANCE, ADAPTER, DEVICE, BUFFER, RANGE } kind;
typedef struct resource {
    kind type;
    union {
        WGPUInstance instance;
        WGPUAdapter adapter;
        WGPUDevice device;
        WGPUBuffer buffer;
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
    case DEVICE: wgpuDeviceRelease(obj->h.device); break;
    case BUFFER: wgpuBufferRelease(obj->h.buffer); break;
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

static void device_done(WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView msg, void *user, void *unused)
{
    (void)unused;
    if (status == WGPURequestDeviceStatus_Success)
        *(WGPUDevice *)user = device;
    else
        fprintf(stderr,"WebGPU device: %.*s\n",(int)msg.length,msg.data);
}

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
    wgpuAdapterRequestDevice(p->h.adapter,&desc,cb);
    if (!device)
        return rlw_resolved(r,RLW_NULL);
    rlw_val object = wrap(r,"GPUDevice",(resource){.type=DEVICE,.h.device=device});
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
    return gpu;
}
