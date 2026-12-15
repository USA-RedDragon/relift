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
    rlw_release(r,device); rlw_release(r,q); rlw_release(r,adapter);
    rlw_release(r,p); rlw_release(r,gpu);
    assert(!rlw_live(r));
    rlw_realm_free(r);
    puts("webgpu: ok");
}
