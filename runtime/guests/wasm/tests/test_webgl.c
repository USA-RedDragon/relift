#include "webgl.h"
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static rlw_val call(rlw_realm *r, rlw_val self, const char *key, rlw_val *args, unsigned n)
{
    rlw_val fn = rlw_get(r,self,key);
    assert(rlw_kind(r,fn)==RLW_K_FUNCTION);
    rlw_val value = rlw_call(r,fn,self,args,n);
    rlw_release(r,fn);
    return value;
}

static void attach(rlw_realm *r, rlw_val gl, rlw_val program, unsigned type, const char *source)
{
    rlw_val t = rlw_number(r,type);
    rlw_val shader = call(r,gl,"createShader",&t,1);
    assert(rlw_instanceof(r,shader,"WebGLShader"));
    rlw_release(r,t);
    rlw_val a[] = {shader,rlw_string(r,source,strlen(source))};
    call(r,gl,"shaderSource",a,2);
    rlw_release(r,a[1]);
    call(r,gl,"compileShader",a,1);
    a[1] = rlw_number(r,GL_COMPILE_STATUS);
    assert(call(r,gl,"getShaderParameter",a,2)==RLW_TRUE);
    rlw_release(r,a[1]);
    a[0] = program; a[1] = shader;
    call(r,gl,"attachShader",a,2);
    call(r,gl,"deleteShader",&shader,1);
    rlw_release(r,shader);
}

int main(void)
{
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    assert(eglInitialize(display,NULL,NULL));
    const EGLint config[] = {EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_NONE};
    EGLConfig cfg;
    EGLint count;
    assert(eglChooseConfig(display,config,&cfg,1,&count) && count);
    const EGLint size[] = {EGL_WIDTH,8,EGL_HEIGHT,8,EGL_NONE};
    EGLSurface fb = eglCreatePbufferSurface(display,cfg,size);
    const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
    EGLContext ctx = eglCreateContext(display,cfg,EGL_NO_CONTEXT,version);
    assert(eglMakeCurrent(display,fb,fb,ctx));
    rlw_realm *r = rlw_realm_new();
    rlw_val canvas = rlw_instance(r,"HTMLCanvasElement");
    rlw_webgl_attach(r,canvas);
    rlw_val name = rlw_string(r,"webgl2",6);
    rlw_val gl = call(r,canvas,"getContext",&name,1);
    assert(rlw_instanceof(r,gl,"WebGL2RenderingContext"));
    rlw_val program = call(r,gl,"createProgram",NULL,0);
    attach(r,gl,program,GL_VERTEX_SHADER,"#version 300 es\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0.,1.);}");
    attach(r,gl,program,GL_FRAGMENT_SHADER,"#version 300 es\nprecision highp float;out vec4 color;void main(){color=vec4(0.,1.,0.,1.);}");
    call(r,gl,"linkProgram",&program,1);
    call(r,gl,"useProgram",&program,1);
    rlw_val draw[] = {rlw_number(r,GL_TRIANGLES),rlw_number(r,0),rlw_number(r,3)};
    call(r,gl,"drawArrays",draw,3);
    unsigned char pixel[4] = {0};
    glReadPixels(4,4,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
    assert(glGetError()==GL_NO_ERROR && !memcmp(pixel,"\0\xff\0\xff",4));
    call(r,gl,"deleteProgram",&program,1);
    for (unsigned i=0;i<3;i++) rlw_release(r,draw[i]);
    rlw_release(r,program); rlw_release(r,gl); rlw_release(r,name); rlw_release(r,canvas);
    assert(!rlw_live(r));
    rlw_realm_free(r);
    eglMakeCurrent(display,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
    eglDestroyContext(display,ctx); eglDestroySurface(display,fb); eglTerminate(display);
    puts("webgl: ok");
}
