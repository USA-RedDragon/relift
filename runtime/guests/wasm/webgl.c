#include "webgl.h"
#include <relift/finish.h>
#include <GLES3/gl3.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *name;
    unsigned argc;
    rlw_val (*run)(rlw_realm *, const rlw_val *);
} method;

static GLuint index_of(rlw_realm *r, rlw_val v)
{
    double x = rlw_num(r,v);
    return isfinite(x) ? (GLuint)(int64_t)fmod(x,4294967296.0) : 0;
}

static GLuint object(rlw_realm *r, rlw_val v, const char *class_name)
{
    if (!rlw_instanceof(r,v,class_name))
        return 0;
    rlw_val name = rlw_get(r,v,"\001name");
    GLuint id = index_of(r,name);
    rlw_release(r,name);
    return id;
}

static rlw_val wrap(rlw_realm *r, const char *class_name, GLuint id)
{
    if (!id)
        return RLW_NULL;
    rlw_val obj = rlw_instance(r,class_name);
    rlw_set(r,obj,"\001name",rlw_number(r,id));
    return obj;
}

static rlw_val source(rlw_realm *r, const rlw_val *a)
{
    size_t length;
    const char *text = rlw_str(r,a[1],&length);
    if (text && length <= INT_MAX) {
        GLint size = (GLint)length;
        glShaderSource(object(r,a[0],"WebGLShader"),1,&text,&size);
    }
    return RLW_UNDEFINED;
}

static rlw_val parameter(rlw_realm *r, const rlw_val *a, int shader)
{
    GLint v = 0;
    GLenum key = index_of(r,a[1]);
    if (shader)
        glGetShaderiv(object(r,a[0],"WebGLShader"),key,&v);
    else
        glGetProgramiv(object(r,a[0],"WebGLProgram"),key,&v);
    if (key==GL_COMPILE_STATUS || key==GL_LINK_STATUS || key==GL_DELETE_STATUS || key==GL_VALIDATE_STATUS)
        return rlw_bool(v);
    return rlw_number(r,v);
}

static rlw_val log_text(rlw_realm *r, const rlw_val *a, int shader)
{
    GLint length = 0;
    GLuint id = object(r,a[0],shader ? "WebGLShader" : "WebGLProgram");
    if (shader)
        glGetShaderiv(id,GL_INFO_LOG_LENGTH,&length);
    else
        glGetProgramiv(id,GL_INFO_LOG_LENGTH,&length);
    if (length <= 0)
        return rlw_string(r,"",0);
    char *text = malloc((size_t)length);
    if (!text)
        rl_stop("wasm", "WebAssembly cannot allocate the WebGL info log");
    GLsizei written = 0;
    if (shader)
        glGetShaderInfoLog(id,length,&written,text);
    else
        glGetProgramInfoLog(id,length,&written,text);
    rlw_val s = rlw_string(r,text,(size_t)written);
    free(text);
    return s;
}

#define I(i) index_of(r,a[i])
#define F(i) ((GLfloat)rlw_num(r,a[i]))
#define B(i) rlw_truthy(r,a[i])
#define O(i,t) object(r,a[i],"WebGL" #t)
#define GL_VOID(key,n,expr) static rlw_val call_##key(rlw_realm *r, const rlw_val *a) { (void)r; (void)a; expr; return RLW_UNDEFINED; }
#define GL_VALUE(key,n,expr) static rlw_val call_##key(rlw_realm *r, const rlw_val *a) { (void)r; (void)a; return expr; }
#include "webgl.inc"
#undef GL_VOID
#undef GL_VALUE
#define GL_VOID(key,n,expr) {#key,n,call_##key},
#define GL_VALUE GL_VOID
static const method methods[] = {
#include "webgl.inc"
};

static rlw_val dispatch(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    const method *m = data;
    if (!rlw_instanceof(r,self,"WebGL2RenderingContext") || n < m->argc)
        return RLW_UNDEFINED;
    return m->run(r,args);
}

static rlw_val context(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)data;
    const char *name = n ? rlw_str(r,args[0],NULL) : NULL;
    if (!name || strcmp(name,"webgl2"))
        return RLW_NULL;
    rlw_val gl = rlw_get(r,self,"\001webgl2");
    if (gl != RLW_UNDEFINED)
        return gl;
    GLint major = 0;
    glGetIntegerv(GL_MAJOR_VERSION,&major);
    if (major < 3)
        return RLW_NULL;
    gl = rlw_instance(r,"WebGL2RenderingContext");
    for (size_t i = 0; i < sizeof(methods)/sizeof(methods[0]); i++)
        rlw_set(r,gl,methods[i].name,rlw_function(r,dispatch,(void *)&methods[i]));
    rlw_set(r,self,"\001webgl2",rlw_retain(r,gl));
    return gl;
}

void rlw_webgl_attach(rlw_realm *r, rlw_val canvas)
{
    rlw_set(r,canvas,"getContext",rlw_function(r,context,NULL));
}
