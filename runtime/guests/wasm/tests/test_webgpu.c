#include "webgpu.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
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
    rlw_val format = call(r,gpu,"getPreferredCanvasFormat",NULL,0);
    assert(!strcmp(rlw_str(r,format,NULL),"rgba8unorm"));
    rlw_val canvas=rlw_instance(r,"HTMLCanvasElement");
    rlw_set(r,canvas,"width",rlw_number(r,3));
    rlw_set(r,canvas,"height",rlw_number(r,2));
    rlw_val off=rlw_instance(r,"OffscreenCanvas");
    rlw_val detached=call(r,gpu,"\001canvas",&off,1);
    assert(rlw_instanceof(r,detached,"GPUCanvasContext"));
    rlw_release(r,detached); rlw_release(r,off);
    rlw_val context=call(r,gpu,"\001canvas",&canvas,1);
    assert(rlw_instanceof(r,context,"GPUCanvasContext"));
    assert(call(r,context,"getCurrentTexture",NULL,0)==RLW_UNDEFINED);
    rlw_val p = call(r,gpu,"requestAdapter",NULL,0);
    assert(rlw_promise_state(r,p)==RLW_FULFILLED);
    rlw_val adapter = rlw_promise_value(r,p);
    rlw_val info = rlw_get(r,adapter,"info");
    assert(rlw_instanceof(r,info,"GPUAdapterInfo"));
    rlw_val fallback = rlw_get(r,info,"isFallbackAdapter");
    assert(fallback==RLW_TRUE || fallback==RLW_FALSE);
    if (getenv("WGPU_EXPECT_CPU"))
        assert(fallback==RLW_TRUE);
    rlw_release(r,info);
    rlw_val features=rlw_get(r,adapter,"features"), limits=rlw_get(r,adapter,"limits");
    assert(rlw_instanceof(r,features,"GPUSupportedFeatures"));
    assert(rlw_instanceof(r,limits,"GPUSupportedLimits"));
    rlw_val cap=rlw_get(r,limits,"maxTextureDimension2D");
    assert(rlw_num(r,cap)>=8192 && rlw_num(r,cap)<UINT32_MAX);
    rlw_val invalid=rlw_string(r,"not-a-feature",13);
    assert(call(r,features,"has",&invalid,1)==RLW_FALSE);
    rlw_val timestamp=rlw_string(r,"timestamp-query",15);
    rlw_val supported=call(r,features,"has",&timestamp,1);
    assert(supported==RLW_TRUE || supported==RLW_FALSE);
    rlw_val request=rlw_object(r), required=rlw_array(r), requested=rlw_object(r);
    if (supported==RLW_TRUE)
        rlw_push(r,required,rlw_retain(r,timestamp));
    rlw_set(r,request,"requiredFeatures",required);
    rlw_set(r,requested,"maxTextureDimension2D",rlw_retain(r,cap));
    rlw_set(r,request,"requiredLimits",requested);
    rlw_val q = call(r,adapter,"requestDevice",&request,1);
    rlw_val device = rlw_promise_value(r,q);
    assert(rlw_instanceof(r,device,"GPUDevice"));
    rlw_val lost=rlw_get(r,device,"lost");
    assert(rlw_kind(r,lost)==RLW_K_PROMISE && rlw_promise_state(r,lost)==RLW_PENDING);
    rlw_val enabled=rlw_get(r,device,"features"), actual=rlw_get(r,device,"limits");
    rlw_val dim=rlw_get(r,actual,"maxTextureDimension2D");
    assert(rlw_num(r,dim)==rlw_num(r,cap));
    assert(call(r,enabled,"has",&timestamp,1)==supported);
    printf("adapter and device: maxTextureDimension2D=%.0f timestamp-query=%d\n",rlw_num(r,dim),supported==RLW_TRUE);
    rlw_release(r,actual); rlw_release(r,dim); rlw_release(r,enabled); rlw_release(r,cap);
    rlw_release(r,features); rlw_release(r,limits); rlw_release(r,request);
    rlw_release(r,invalid); rlw_release(r,timestamp);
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
    rlw_val sub=rlw_u8_view(r,bytes,5,23);
    size_t span;
    uint8_t *offset=rlw_bytes(r,sub,&span);
    assert(offset==ptr+5 && span==23);
    memset(offset,0x55,span);
    assert(ptr[5]==0x55 && ptr[27]==0x55);
    call(r,buffer,"unmap",NULL,0);
    assert(!rlw_gpu_bytes(r,bytes,&length));
    assert(!rlw_bytes(r,sub,&span));
    rlw_release(r,sub);
    rlw_release(r,bytes); rlw_release(r,buffer); rlw_release(r,desc);
    rlw_val queue = rlw_get(r,device,"queue");
    assert(rlw_instanceof(r,queue,"GPUQueue"));
    rlw_val encoder = call(r,device,"createCommandEncoder",NULL,0);
    rlw_val td = rlw_object(r), dims = rlw_object(r);
    rlw_set(r,dims,"width",rlw_number(r,1));
    rlw_set(r,dims,"height",rlw_number(r,1));
    rlw_set(r,td,"size",dims);
    rlw_set(r,td,"format",rlw_string(r,"rgba8unorm",10));
    rlw_set(r,td,"usage",rlw_number(r,21));
    rlw_val offscreen = call(r,device,"createTexture",&td,1);
    assert(rlw_instanceof(r,offscreen,"GPUTexture"));
    rlw_val layout_desc=rlw_object(r), entries=rlw_array(r), bindings=rlw_array(r);
    rlw_val bind_desc=rlw_object(r), pipeline_layout_desc=rlw_object(r), layouts=rlw_array(r);
    rlw_val uniform_desc=rlw_object(r);
    rlw_set(r,uniform_desc,"usage",rlw_number(r,72));
    rlw_set(r,uniform_desc,"size",rlw_number(r,16));
    rlw_val uniform=call(r,device,"createBuffer",&uniform_desc,1);
    rlw_release(r,uniform_desc);
    const char *types[]={"buffer","texture","sampler"};
    for (unsigned i=0;i<3;i++) {
        rlw_val entry=rlw_object(r), res=rlw_object(r);
        rlw_set(r,entry,"binding",rlw_number(r,i));
        rlw_set(r,entry,"visibility",rlw_number(r,2));
        rlw_set(r,entry,types[i],rlw_object(r));
        rlw_push(r,entries,entry);
        rlw_set(r,res,"binding",rlw_number(r,i));
        if (!i) {
            rlw_val buf=rlw_object(r);
            rlw_set(r,buf,"buffer",uniform);
            rlw_set(r,res,"resource",buf);
        } else if (i==1) {
            rlw_set(r,res,"resource",call(r,offscreen,"createView",NULL,0));
        } else {
            rlw_set(r,res,"resource",call(r,device,"createSampler",NULL,0));
        }
        rlw_push(r,bindings,res);
    }
    rlw_release(r,offscreen);
    rlw_set(r,layout_desc,"entries",entries);
    rlw_val layout=call(r,device,"createBindGroupLayout",&layout_desc,1);
    assert(rlw_instanceof(r,layout,"GPUBindGroupLayout"));
    rlw_set(r,bind_desc,"layout",rlw_retain(r,layout));
    rlw_set(r,bind_desc,"entries",bindings);
    rlw_val group=call(r,device,"createBindGroup",&bind_desc,1);
    assert(rlw_instanceof(r,group,"GPUBindGroup"));
    rlw_push(r,layouts,layout);
    rlw_set(r,pipeline_layout_desc,"bindGroupLayouts",layouts);
    rlw_val pipe_layout=call(r,device,"createPipelineLayout",&pipeline_layout_desc,1);
    assert(rlw_instanceof(r,pipe_layout,"GPUPipelineLayout"));
    float red[]={1,0,0,1};
    rlw_val zero=rlw_number(r,0), bytes_red=rlw_u8_copy(r,(const uint8_t *)red,sizeof red);
    rlw_val upload[]={uniform,zero,bytes_red};
    call(r,queue,"writeBuffer",upload,3);
    rlw_release(r,bytes_red); rlw_release(r,bind_desc); rlw_release(r,pipeline_layout_desc); rlw_release(r,layout_desc);

    rlw_val config=rlw_object(r);
    rlw_set(r,config,"device",rlw_retain(r,device));
    rlw_set(r,config,"format",format);
    call(r,context,"configure",&config,1);
    rlw_release(r,config);
    rlw_val tex=call(r,context,"getCurrentTexture",NULL,0);
    rlw_val again=call(r,context,"getCurrentTexture",NULL,0);
    assert(tex==again && rlw_instanceof(r,tex,"GPUTexture"));
    rlw_release(r,again);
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
    rlw_release(r,list); rlw_release(r,pass); rlw_release(r,encoder);
    const char *wgsl = "@vertex fn vs(@location(0) p:vec2f) -> @builtin(position) vec4f {"
        "return vec4f(p,0,1); }"
        "@group(0) @binding(0) var<uniform> tint: vec4f;"
        "@group(0) @binding(1) var image: texture_2d<f32>;"
        "@group(0) @binding(2) var samp: sampler;"
        "@fragment fn fs() -> @location(0) vec4f { return tint+textureSample(image,samp,vec2f(0)); }";
    rlw_val sd = rlw_object(r);
    rlw_set(r,sd,"code",rlw_string(r,wgsl,strlen(wgsl)));
    rlw_val shader = call(r,device,"createShaderModule",&sd,1);
    assert(rlw_instanceof(r,shader,"GPUShaderModule"));
    rlw_val pipeline_desc = rlw_object(r), vertex = rlw_object(r), fragment = rlw_object(r);
    rlw_val targets = rlw_array(r), target = rlw_object(r);
    rlw_set(r,target,"format",rlw_string(r,"rgba8unorm",10));
    rlw_val blend=rlw_object(r), rgb=rlw_object(r);
    rlw_set(r,rgb,"srcFactor",rlw_string(r,"one",3));
    rlw_set(r,rgb,"dstFactor",rlw_string(r,"one",3));
    rlw_set(r,blend,"color",rgb);
    rlw_set(r,blend,"alpha",rlw_object(r));
    rlw_set(r,target,"blend",blend);
    rlw_push(r,targets,target);
    rlw_val buffers=rlw_array(r), layout0=rlw_object(r), attributes=rlw_array(r), pos=rlw_object(r);
    rlw_set(r,pos,"format",rlw_string(r,"float32x2",9));
    rlw_set(r,pos,"offset",rlw_number(r,4));
    rlw_set(r,pos,"shaderLocation",rlw_number(r,0));
    rlw_push(r,attributes,pos);
    rlw_set(r,layout0,"attributes",attributes);
    rlw_set(r,layout0,"arrayStride",rlw_number(r,12));
    rlw_push(r,buffers,layout0);
    rlw_set(r,vertex,"buffers",buffers);
    rlw_set(r,vertex,"module",rlw_retain(r,shader));
    rlw_set(r,vertex,"entryPoint",rlw_string(r,"vs",2));
    rlw_set(r,fragment,"module",shader);
    rlw_set(r,fragment,"entryPoint",rlw_string(r,"fs",2));
    rlw_set(r,fragment,"targets",targets);
    rlw_set(r,pipeline_desc,"vertex",vertex);
    rlw_set(r,pipeline_desc,"fragment",fragment);
    rlw_set(r,pipeline_desc,"layout",pipe_layout);
    rlw_val pipeline = call(r,device,"createRenderPipeline",&pipeline_desc,1);
    assert(rlw_instanceof(r,pipeline,"GPURenderPipeline"));
    encoder = call(r,device,"createCommandEncoder",NULL,0);
    pass = call(r,encoder,"beginRenderPass",&pass_desc,1);
    call(r,pass,"setPipeline",&pipeline,1);
    rlw_val bind_args[]={zero,group};
    call(r,pass,"setBindGroup",bind_args,2);
    rlw_release(r,zero); rlw_release(r,group);
    rlw_val count = rlw_number(r,3);
    const float verts[]={99,-1,-1,99,3,-1,99,-1,3};
    const uint16_t indices[]={0,1,2,0};
    rlw_val geometry_desc=rlw_object(r);
    rlw_set(r,geometry_desc,"size",rlw_number(r,sizeof verts+sizeof indices));
    rlw_set(r,geometry_desc,"usage",rlw_number(r,8|16|32));
    rlw_val geometry=call(r,device,"createBuffer",&geometry_desc,1);
    rlw_val start=rlw_number(r,0), split=rlw_number(r,sizeof verts);
    rlw_val vdata=rlw_u8_copy(r,(const uint8_t *)verts,sizeof verts);
    rlw_val idata=rlw_u8_copy(r,(const uint8_t *)indices,sizeof indices);
    call(r,queue,"writeBuffer",(rlw_val[]){geometry,start,vdata},3);
    call(r,queue,"writeBuffer",(rlw_val[]){geometry,split,idata},3);
    call(r,pass,"setVertexBuffer",(rlw_val[]){start,geometry,start,split},4);
    rlw_val index_format=rlw_string(r,"uint16",6);
    call(r,pass,"setIndexBuffer",(rlw_val[]){geometry,index_format,split},3);
    call(r,pass,"drawIndexed",&count,1);
    rlw_release(r,geometry_desc); rlw_release(r,geometry); rlw_release(r,start); rlw_release(r,split);
    rlw_release(r,index_format); rlw_release(r,vdata); rlw_release(r,idata);
    call(r,pass,"end",NULL,0);
    list = rlw_array(r);
    rlw_push(r,list,call(r,encoder,"finish",NULL,0));
    call(r,queue,"submit",&list,1);
    assert(rlw_gpu_read_pixel(r,device,tex,pixel));
    assert(!memcmp(pixel,(uint8_t[]){255,255,0,255},4));
    uint8_t image[24];
    assert(rlw_gpu_present(r,context,image,sizeof image));
    for (size_t i=0;i<sizeof image;i+=4)
        assert(!memcmp(image+i,(uint8_t[]){255,255,0,255},4));
    assert(!rlw_gpu_present(r,context,image,sizeof image));
    rlw_val next=call(r,context,"getCurrentTexture",NULL,0);
    assert(next!=tex && rlw_instanceof(r,next,"GPUTexture"));
    rlw_release(r,next);
    call(r,context,"unconfigure",NULL,0);
    assert(call(r,context,"getCurrentTexture",NULL,0)==RLW_UNDEFINED);
    rlw_release(r,context); rlw_release(r,canvas);
    rlw_release(r,count); rlw_release(r,pipeline); rlw_release(r,pipeline_desc); rlw_release(r,sd);
    rlw_release(r,list); rlw_release(r,pass); rlw_release(r,pass_desc);
    rlw_release(r,tex); rlw_release(r,td); rlw_release(r,encoder); rlw_release(r,queue);
    call(r,device,"destroy",NULL,0);
    rlw_poll(r);
    assert(rlw_promise_state(r,lost)==RLW_FULFILLED);
    rlw_val loss=rlw_promise_value(r,lost), reason=rlw_get(r,loss,"reason");
    assert(rlw_instanceof(r,loss,"GPUDeviceLostInfo") && !strcmp(rlw_str(r,reason,NULL),"destroyed"));
    rlw_release(r,reason); rlw_release(r,loss); rlw_release(r,lost);
    rlw_release(r,device); rlw_release(r,q); rlw_release(r,adapter);
    rlw_release(r,p); rlw_release(r,gpu);
    assert(!rlw_live(r));
    rlw_realm_free(r);
    puts("webgpu: ok");
}