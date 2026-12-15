#include "webgpu.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static rlw_val call(rlw_realm *r, rlw_val self, const char *method, rlw_val *a, unsigned n)
{
    rlw_val f = rlw_get(r,self,method);
    assert(rlw_kind(r,f)==RLW_K_FUNCTION);
    rlw_val value = rlw_call(r,f,self,a,n);
    rlw_release(r,f);
    return value;
}

int main(void)
{
    rlw_realm *r = rlw_realm_new();
    rlw_val gpu = rlw_gpu_new(r);
    assert(rlw_instanceof(r,gpu,"GPU"));
    rlw_val p = call(r,gpu,"requestAdapter",NULL,0);
    assert(rlw_promise_state(r,p)==RLW_FULFILLED);
    rlw_val adapter = rlw_promise_value(r,p);
    rlw_val q = call(r,adapter,"requestDevice",NULL,0);
    rlw_val device = rlw_promise_value(r,q);
    assert(rlw_instanceof(r,device,"GPUDevice"));
    rlw_val desc = rlw_object(r);
    rlw_set(r,desc,"size",rlw_number(r,64));
    rlw_set(r,desc,"usage",rlw_number(r,8));
    rlw_set(r,desc,"mappedAtCreation",RLW_TRUE);
    rlw_val buffer = call(r,device,"createBuffer",&desc,1);
    assert(rlw_instanceof(r,buffer,"GPUBuffer"));
    rlw_val size = rlw_get(r,buffer,"size");
    assert(rlw_num(r,size)==64);
    rlw_release(r,size);
    rlw_val bytes = call(r,buffer,"getMappedRange",NULL,0);
    size_t length;
    unsigned char *ptr = rlw_gpu_bytes(r,bytes,&length);
    assert(ptr && length==64);
    memset(ptr,0x55,length);
    call(r,buffer,"unmap",NULL,0);
    assert(!rlw_gpu_bytes(r,bytes,&length));
    rlw_release(r,bytes); rlw_release(r,buffer); rlw_release(r,desc);
    rlw_val queue = rlw_get(r,device,"queue");
    assert(rlw_instanceof(r,queue,"GPUQueue"));
    rlw_val encoder = call(r,device,"createCommandEncoder",NULL,0);
    rlw_val td = rlw_object(r), dims = rlw_object(r);
    rlw_set(r,dims,"width",rlw_number(r,1));
    rlw_set(r,dims,"height",rlw_number(r,1));
    rlw_set(r,td,"size",dims);
    rlw_set(r,td,"format",rlw_string(r,"rgba8unorm",10));
    rlw_set(r,td,"usage",rlw_number(r,17));
    rlw_val tex = call(r,device,"createTexture",&td,1);
    rlw_val view = call(r,tex,"createView",NULL,0);
    rlw_val pass_desc = rlw_object(r), colors = rlw_array(r), color = rlw_object(r), clear = rlw_array(r);
    for (int i=0;i<4;i++) rlw_push(r,clear,rlw_number(r,i%2));
    rlw_set(r,color,"view",view);
    rlw_set(r,color,"clearValue",clear);
    rlw_set(r,color,"loadOp",rlw_string(r,"clear",5));
    rlw_set(r,color,"storeOp",rlw_string(r,"store",5));
    rlw_push(r,colors,color);
    rlw_set(r,pass_desc,"colorAttachments",colors);
    rlw_val pass = call(r,encoder,"beginRenderPass",&pass_desc,1);
    call(r,pass,"end",NULL,0);
    rlw_val commands = call(r,encoder,"finish",NULL,0);
    assert(rlw_instanceof(r,commands,"GPUCommandBuffer"));
    rlw_val list = rlw_array(r);
    rlw_push(r,list,commands);
    call(r,queue,"submit",&list,1);
    uint8_t pixel[4];
    assert(rlw_gpu_read_pixel(r,device,tex,pixel));
    assert(!memcmp(pixel,(uint8_t[]){0,255,0,255},4));
    rlw_release(r,list); rlw_release(r,pass); rlw_release(r,pass_desc);
    rlw_release(r,tex); rlw_release(r,td); rlw_release(r,encoder); rlw_release(r,queue);
    rlw_release(r,device); rlw_release(r,q); rlw_release(r,adapter);
    rlw_release(r,p); rlw_release(r,gpu);
    assert(!rlw_live(r));
    rlw_realm_free(r);
    puts("webgpu: ok");
}
