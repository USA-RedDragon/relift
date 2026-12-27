#include "bindgen.h"
#include <relift/finish.h>

#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#include <math.h>



const rlw_view *rlw_as_view(rlw_realm *r, rlw_val v) { return rlw_host_ptr(r, v, RLW_VIEW); }

rlw_val rlw_span(rl_ctx *c, uint8_t *mem, uint32_t addr, uint32_t count, unsigned width, char kind)
{
    rlw_realm *r = ((rlw_bindgen *)c->host)->realm;
    uint64_t bytes = (uint64_t)count * width;
    if (!mem || (uint64_t)addr + bytes > rl_wasm_size(c) || addr % width) {
        rl_wasm_trap(c, mem, RL_WASM_TRAP_MEMORY, c->pc);
        return RLW_UNDEFINED;
    }
    if (kind == 's')
        return rlw_string(r, (const char *)mem + addr, bytes);
    rlw_view *v = malloc(sizeof *v);
    if (!v)
        rl_stop("wasm", "WebAssembly cannot allocate a memory view");
    *v = (rlw_view){mem + addr, bytes, width, kind};
    return rlw_host(r, RLW_VIEW, v, free);
}

rlw_val rlw_scalar(rlw_realm *r, uint64_t bits, char type)
{
    float f;
    double d;
    switch (type) {
    case 'r': return rlw_retain(r, (rlw_val)bits);
    case 'b': return rlw_bool((uint32_t)bits != 0);
    case 'i': return rlw_number(r, (int32_t)bits);
    case 'u': return rlw_number(r, (uint32_t)bits);
    case 'f': memcpy(&f, &bits, sizeof(f)); return rlw_number(r, f);
    case 'd': memcpy(&d, &bits, sizeof(d)); return rlw_number(r, d);
    default: return RLW_UNDEFINED;
    }
}

rlw_val rlw_enum(rlw_realm *r, const char *const *names, unsigned count, uint32_t i)
{
    return i < count ? rlw_string(r, names[i], strlen(names[i])) : RLW_UNDEFINED;
}

static int unref_callback(rlw_realm *r, rlw_val fn);

rlw_val rlw_method(rl_ctx *c, rlw_val self, const char *key, const rlw_val *args, unsigned n)
{
    rlw_realm *r = ((rlw_bindgen *)c->host)->realm;
    rlw_bindgen *host = c->host;
    if (self == host->global && host->loop && n) {
        if (!strcmp(key, "queueMicrotask"))
            return rlw_queue_microtask(r,args[0]);
        if (!strcmp(key, "requestAnimationFrame"))
            return rlw_number(r, rlw_loop_animation_frame(host->loop, args[0]));
        if (!strcmp(key, "cancelAnimationFrame")) {
            rlw_loop_cancel_animation_frame(host->loop, (uint32_t)rlw_num(r, args[0]));
            return RLW_UNDEFINED;
        }
        if (!strcmp(key, "setTimeout")) {
            double ms = n > 1 ? rlw_num(r, args[1]) : 0;
            return rlw_number(r, rlw_loop_timeout(host->loop, args[0], ms > 0 && ms <= INT32_MAX ? (uint32_t)ms : 0));
        }
        if (!strcmp(key, "clearTimeout")) {
            rlw_loop_clear_timeout(host->loop, (uint32_t)rlw_num(r, args[0]));
            return RLW_UNDEFINED;
        }
    }
    int array = rlw_kind(r,self)==RLW_K_ARRAY;
    if ((array && !strcmp(key,"slice")) || (rlw_instanceof(r,self,"Uint8Array") &&
        (!strcmp(key,"slice") || !strcmp(key,"subarray")))) {
        size_t size = rlw_length(r,self);
        const uint8_t *bytes = array ? NULL : rlw_bytes(r,self,&size);
        if (!array && !bytes) {
            rl_wasm_trap(c,NULL,RL_WASM_TRAP_MEMORY,c->pc);
            return RLW_UNDEFINED;
        }
        double idx[] = {0, size};
        for (unsigned i=0; i<n && i<2; ++i) {
            double d = trunc(rlw_num(r,args[i]));
            idx[i] = d < 0 ? fmax(0,size+d) : fmin(size,fmax(0,d));
        }
        size_t start = (size_t)idx[0], count = idx[1]>idx[0] ? (size_t)(idx[1]-idx[0]) : 0;
        if (array) {
            rlw_val out = rlw_array(r);
            for (size_t i=0; i<count; i++)
                rlw_push(r,out,rlw_index(r,self,(uint32_t)(start+i)));
            return out;
        }
        if (!strcmp(key,"slice"))
            return rlw_u8_copy(r,bytes+start,count);
        rlw_val buffer = rlw_get(r,self,"buffer"), offset = rlw_get(r,self,"byteOffset");
        rlw_val out = rlw_u8_view(r,buffer,(size_t)rlw_num(r,offset)+start,count);
        rlw_release(r,buffer); rlw_release(r,offset);
        return out;
    }
    if (rlw_instanceof(r, self, "Uint8Array") && !strcmp(key, "set") && n) {
        size_t size, len;
        uint8_t *dest = rlw_bytes(r, self, &size);
        const rlw_view *view = rlw_as_view(r, args[0]);
        const uint8_t *src = view ? view->data : rlw_bytes(r, args[0], &len);
        if (view)
            len = view->bytes;
        double offset = n > 1 ? rlw_num(r, args[1]) : 0;
        if (!dest || !src || !(offset >= 0 && offset <= size) || len > size - (size_t)offset)
            rl_wasm_trap(c, NULL, RL_WASM_TRAP_MEMORY, c->pc);
        else
            memmove(dest + (size_t)offset, src, len);
        return RLW_UNDEFINED;
    }
    if (rlw_kind(r, self) == RLW_K_ARRAY && !strcmp(key, "push")) {
        for (unsigned i = 0; i < n; i++)
            rlw_push(r, self, rlw_retain(r, args[i]));
        return rlw_number(r, rlw_length(r, self));
    }
    if (rlw_kind(r,self)==RLW_K_FUNCTION && !strcmp(key,"call"))
        return rlw_call(r,self,n ? args[0] : RLW_UNDEFINED,n ? args+1 : NULL,n ? n-1 : 0);
    if (rlw_kind(r, self) == RLW_K_PROMISE && !strcmp(key, "then"))
        return rlw_then(r, self, n ? args[0] : RLW_UNDEFINED, n > 1 ? args[1] : RLW_UNDEFINED);
    if (!strcmp(key, "_wbg_cb_unref") && unref_callback(r, self))
        return RLW_UNDEFINED;
    rlw_val fn = rlw_get(r, self, key);
    if (rlw_kind(r, fn) != RLW_K_FUNCTION)
        rlw_unsupported(c, NULL, ((rlw_bindgen *)c->host)->active_import);
    rlw_val value = rlw_call(r, fn, self, args, n);
    rlw_release(r, fn);
    return value;
}

uint64_t rlw_unsupported(rl_ctx *c, uint8_t *mem, const char *name)
{
    fprintf(stderr, "wasm: unsupported import %s\n", name);
    return rl_wasm_trap(c, mem, RL_WASM_TRAP_UNSUPPORTED, c->pc);
}

static rl_wasm_table *externrefs(rl_ctx *c)
{
    int64_t t = rl_wasm_export_index(c->mod, "__wbindgen_externrefs", RL_WASM_TABLE);
    return t < 0 ? NULL : &c->tables[t];
}

rlw_val rlw_extern_array(rl_ctx *c, uint8_t *mem, uint32_t addr, uint32_t count)
{
    rlw_realm *r = ((rlw_bindgen *)c->host)->realm;
    if (!mem || (uint64_t)addr + (uint64_t)count*4 > rl_wasm_size(c)) {
        rl_wasm_trap(c,mem,RL_WASM_TRAP_MEMORY,c->pc);
        return RLW_UNDEFINED;
    }
    rl_wasm_table *table = externrefs(c);
    rlw_val array = rlw_array(r);
    for (uint32_t i=0;i<count;i++) {
        uint32_t index = rl_ld32(mem,(uint64_t)addr+(uint64_t)i*4);
        if (!table || index >= table->size) {
            rlw_release(r,array);
            rl_wasm_trap(c,mem,RL_WASM_TRAP_TABLE,c->pc);
            return RLW_UNDEFINED;
        }
        rlw_push(r,array,rlw_retain(r,table->e[index].value));
    }
    return array;
}

uint64_t rlw_seed(rl_ctx *c, uint8_t *mem, uint32_t first)
{
    rl_wasm_table *t = externrefs(c);
    if (!t || first == 0 || (uint64_t)first + 4 > t->size)
        return rl_wasm_trap(c, mem, RL_WASM_TRAP_TABLE, c->pc);
    t->e[0].value = RLW_UNDEFINED;
    for (unsigned i = 0; i < 4; i++)
        t->e[first+i].value = i;
    return RL_OK;
}

static uint64_t invoke(rl_ctx *c, uint8_t *mem, const char *name, const uint64_t *args, unsigned n,
                       uint64_t *result, unsigned nr)
{
    int64_t f = rl_wasm_export_index(c->mod, name, RL_WASM_FUNC);
    if (f < 0 || c->mod->func_arity[f][0] != n || c->mod->func_arity[f][1] != nr ||
        rl_wasm_word_arity(c->mod, (uint32_t)f, 0) != n || rl_wasm_word_arity(c->mod, (uint32_t)f, 1) != nr)
        return rl_wasm_trap(c, mem, RL_WASM_TRAP_SIGNATURE, c->pc);
    uint64_t *fp = c->fp;
    if (c->depth >= c->depth_max || (uint64_t)(c->fp_hi - fp) < c->mod->func_frame[f])
        return rl_wasm_trap(c, mem, RL_WASM_TRAP_STACK, c->pc);
    unsigned stride = c->mod->func_wide ? 2 : 1;
    for (unsigned i = 0; i < n; i++)
        fp[stride * i] = args[i];
    c->depth++;
    uint64_t rc = c->mod->funcs[f](c, mem);
    c->depth--;
    c->fp = fp;
    if (rc == RL_OK)
        for (unsigned i = 0; i < nr; i++)
            result[i] = fp[stride * i];
    return rc;
}

typedef struct {
    rl_ctx *c;
    uint8_t *mem;
    const char *call, *drop;
    uint64_t env[2];
    unsigned argc, running;
    int mut, released, fallible;
    const char *allocator;
} callback;

static void dispose(callback *cb)
{
    if (!cb->running && cb->released && cb->env[0]) {
        uint64_t args[] = {cb->env[0], cb->env[1]};
        cb->env[0] = 0;
        invoke(cb->c, cb->mem, cb->drop, args, 2, NULL, 0);
    }
}

static rlw_val callback_call(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)r;
    (void)self;
    callback *cb = data;
    if (cb->released || (cb->mut && cb->running)) {
        rlw_unsupported(cb->c, cb->mem, cb->call);
        return RLW_UNDEFINED;
    }
    uint64_t frame[5] = {0, cb->env[0], cb->env[1]};
    uint64_t *a = frame + 1;
    for (unsigned i = 0; i < cb->argc && i < n; i++)
        a[2+i] = args[i];
    cb->running++;
    if (cb->allocator) {
        rlw_val value = a[2];
        a[2] = 0;
        if (value > RLW_NULL) {
            if (invoke(cb->c,cb->mem,cb->allocator,NULL,0,&a[2],1))
                goto done;
            rl_wasm_table *t = externrefs(cb->c);
            if (!t || !a[2] || a[2] >= t->size) {
                rl_wasm_trap(cb->c,cb->mem,RL_WASM_TRAP_TABLE,cb->c->pc);
                goto done;
            }
            t->e[a[2]].value = rlw_retain(r,value);
        }
    }
    if (!cb->fallible)
        invoke(cb->c, cb->mem, cb->call, a, cb->argc + 2, NULL, 0);
    else {
        const char *adjust = "__wbindgen_add_to_stack_pointer";
        uint64_t delta = (uint32_t)-16;
        if (!invoke(cb->c, cb->mem, adjust, &delta, 1, frame, 1)) {
            frame[0] = (uint32_t)frame[0];
            if (frame[0] + 8 > rl_wasm_size(cb->c))
                rl_wasm_trap(cb->c, cb->mem, RL_WASM_TRAP_MEMORY, cb->c->pc);
            else if (!invoke(cb->c, cb->mem, cb->call, frame, cb->argc + 3, NULL, 0) &&
                     rl_ld32(cb->mem, frame[0] + 4))
                rlw_unsupported(cb->c, cb->mem, cb->call);
            delta = 16;
            uint64_t ignored;
            invoke(cb->c, cb->mem, adjust, &delta, 1, &ignored, 1);
        }
    }
done:
    cb->running--;
    dispose(cb);
    return RLW_UNDEFINED;
}

static int unref_callback(rlw_realm *r, rlw_val fn)
{
    callback *cb = rlw_function_data(r, fn, callback_call);
    if (!cb || cb->released)
        return 0;
    cb->released = 1;
    dispose(cb);
    return 1;
}

static void callback_free(rlw_realm *r, void *data)
{
    (void)r;
    free(data);
}

rlw_val rlw_closure(rl_ctx *c, uint8_t *mem, const char *call, const char *drop, unsigned argc, int mut, int fallible, const char *allocator)
{
    if (argc > 2) {
        rlw_unsupported(c, mem, call);
        return RLW_UNDEFINED;
    }
    callback *cb = calloc(1, sizeof *cb);
    if (!cb)
        rl_stop("wasm", "WebAssembly cannot allocate a bindgen callback");
    *cb = (callback){c, mem, call, drop, {c->fp[0], c->fp[1]}, argc, 0, mut, 0, fallible, allocator};
    return rlw_function_owning(((rlw_bindgen *)c->host)->realm, callback_call, cb, callback_free);
}

static uint64_t optional(rl_ctx *c, uint8_t *mem, rlw_val v)
{
    rlw_bindgen *host = c->host;
    if (v == RLW_UNDEFINED || v == RLW_NULL) {
        c->fp[0] = 0;
        return RL_OK;
    }
    uint64_t i;
    const char *alloc = host->allocator;
    if (!alloc || invoke(c, mem, alloc, NULL, 0, &i, 1)) {
        rlw_release(host->realm, v);
        return alloc ? RL_PENDING : rlw_unsupported(c, mem, host->active_import);
    }
    rl_wasm_table *t = externrefs(c);
    if (!t || i >= t->size) {
        rlw_release(host->realm, v);
        return rl_wasm_trap(c, mem, RL_WASM_TRAP_TABLE, c->pc);
    }
    t->e[i].value = v;
    c->fp[0] = i;
    return RL_OK;
}

/* This host has no video codec backend. Return a capability result rather
 * than failing the import or advertising an encoder it cannot construct. */
rlw_val rlw_video_support(rl_ctx *c, rlw_val config)
{
    rlw_bindgen *host = c->host;
    rlw_realm *r = host->realm;
    rlw_val copy = rlw_object(r);
    const char *fields[] = {"codec", "width", "height", "displayWidth", "displayHeight", "bitrate",
                            "framerate", "hardwareAcceleration", "alpha", "bitrateMode", "latencyMode",
                            "scalabilityMode", "contentHint"};
    int valid = 1;
    for (size_t i = 0; i < sizeof fields / sizeof *fields; i++) {
        rlw_val value = rlw_get(r, config, fields[i]);
        if (!i) {
            const char *codec = rlw_str(r, value, NULL);
            valid = codec && codec[strspn(codec, " \t\r\n")];
        } else if (i <= 2) {
            double d = rlw_num(r, value);
            valid = valid && d >= 1 && d <= UINT32_MAX;
        }
        if (value != RLW_UNDEFINED)
            rlw_set(r, copy, fields[i], value);
    }
    if (!valid) {
        rlw_release(r, copy);
        rlw_val reject, p = rlw_promise(r, NULL, &reject);
        rlw_val error = rlw_instance(r, "TypeError");
        rlw_release(r, rlw_call(r, reject, RLW_UNDEFINED, &error, 1));
        rlw_release(r, error);
        rlw_release(r, reject);
        return p;
    }
    rlw_val result = rlw_object(r);
    rlw_set(r, result, "config", copy);
    rlw_set(r, result, "supported", RLW_FALSE);
    rlw_val promise = rlw_resolved(r, result);
    rlw_release(r, result);
    return promise;
}

rlw_val rlw_error(rl_ctx *c, rlw_val message)
{
    rlw_realm *r = ((rlw_bindgen *)c->host)->realm;
    rlw_val e = rlw_instance(r,"Error");
    rlw_set(r,e,"name",rlw_string(r,"Error",5));
    rlw_set(r,e,"message",message == RLW_UNDEFINED ? rlw_string(r,"",0) : message);
    char stack[128];
    int n = snprintf(stack,sizeof stack,"Error\n    at wasm offset 0x%llx (depth %u)",(unsigned long long)c->pc,(unsigned)c->depth);
    rlw_set(r,e,"stack",rlw_string(r,stack,(size_t)n));
    return e;
}

uint64_t rlw_console_bytes(rl_ctx *c, uint8_t *mem, const char *release)
{
    uint64_t args[] = {(uint32_t)c->fp[0],(uint32_t)c->fp[1],1};
    if (args[0]+args[1] > rl_wasm_size(c))
        return rl_wasm_trap(c,mem,RL_WASM_TRAP_MEMORY,c->pc);
    fwrite(mem+args[0],1,args[1],stderr);
    fputc('\n',stderr);
    return invoke(c,mem,release,args,3,NULL,0);
}

rlw_val rlw_log(rlw_realm *r, rlw_val value)
{
    size_t len;
    const char *s = rlw_str(r, value, &len);
    if (s)
        fwrite(s, 1, len, stderr);
    else if (rlw_kind(r, value) == RLW_K_NUMBER)
        fprintf(stderr, "%.17g", rlw_num(r, value));
    else {
        static const char *const constants[] = {"undefined", "null", "true", "false"};
        fputs(value < 4 ? constants[value] : "[object Object]", stderr);
    }
    fputc('\n', stderr);
    return RLW_UNDEFINED;
}

rlw_val rlw_property(rlw_realm *r, const uint64_t *a, int set)
{
    size_t n;
    const char *key = rlw_str(r,a[1],&n);
    if (!key || strlen(key) != n || rlw_kind(r,a[0]) != RLW_K_OBJECT)
        return RLW_FALSE;
    if (!set)
        return rlw_bool(rlw_has(r,a[0],key));
    rlw_set(r,a[0],key,rlw_retain(r,a[2]));
    return RLW_TRUE;
}

rlw_val rlw_reflect(rlw_realm *r, rlw_val self, rlw_val key)
{
    size_t n;
    const char *s = rlw_str(r, key, &n);
    return s && strlen(s) == n ? rlw_get(r, self, s) : RLW_UNDEFINED;
}

uint64_t rlw_return_number(rl_ctx *c, uint8_t *mem, rlw_val number)
{
    rlw_realm *r = ((rlw_bindgen *)c->host)->realm;
    uint64_t ptr = (uint32_t)c->fp[0];
    if (ptr + 16 > rl_wasm_size(c))
        return rl_wasm_trap(c, mem, RL_WASM_TRAP_MEMORY, c->pc);
    int ok = rlw_kind(r, number) == RLW_K_NUMBER;
    double value = ok ? rlw_num(r, number) : 0;
    rl_st32(mem, ptr, ok);
    memcpy(mem + ptr + 8, &value, 8);
    return RL_OK;
}

uint64_t rlw_return_string(rl_ctx *c, uint8_t *mem, rlw_val v, const char *allocate)
{
    rlw_realm *r = ((rlw_bindgen *)c->host)->realm;
    uint64_t ptr = (uint32_t)c->fp[0], dest = 0;
    size_t n = 0;
    const char *s = rlw_str(r, v, &n);
    uint64_t rc = RL_OK;
    if (ptr + 8 > rl_wasm_size(c) || n > UINT32_MAX)
        rc = rl_wasm_trap(c, mem, RL_WASM_TRAP_MEMORY, c->pc);
    else if (s) {
        uint64_t args[] = {n, 1};
        rc = invoke(c, mem, allocate, args, 2, &dest, 1);
        if (rc == RL_OK) {
            if (dest > UINT32_MAX || dest + n > rl_wasm_size(c))
                rc = rl_wasm_trap(c, mem, RL_WASM_TRAP_MEMORY, c->pc);
            else
                memcpy(mem + dest, s, n);
        }
    }
    if (rc == RL_OK) {
        rl_st32(mem, ptr, dest);
        rl_st32(mem, ptr + 4, n);
    }
    rlw_release(r, v);
    return rc;
}

uint64_t rlw_result(rl_ctx *c, uint8_t *mem, rlw_val v, char type)
{
    rlw_realm *r = ((rlw_bindgen *)c->host)->realm;
    switch (type) {
    case 'o': return optional(c, mem, v);
    case 'B':
        c->fp[0] = v == RLW_UNDEFINED || v == RLW_NULL ? 0xffffff : rlw_truthy(r,v);
        break;
    case 'r':
        c->fp[0] = v;
        return RL_OK;
    case 'd': {
        double d = rlw_num(r, v);
        memcpy(c->fp, &d, sizeof(d));
        break;
    }
    case 'f': {
        float f = (float)rlw_num(r, v);
        c->fp[0] = 0;
        memcpy(c->fp, &f, sizeof(f));
        break;
    }
    case 'i': {
        double d = rlw_num(r, v);
        if (rlw_kind(r, v) == RLW_K_BOOL)
            d = rlw_truthy(r, v);
        c->fp[0] = isfinite(d) ? (uint32_t)(int64_t)fmod(d, 4294967296.0) : 0;
        break;
    }
    case 'v': break;
    default:
        rlw_release(r, v);
        return rl_wasm_trap(c, mem, RL_WASM_TRAP_UNSUPPORTED, c->pc);
    }
    rlw_release(r, v);
    return RL_OK;
}
/* wasm-bindgen's fallback for browsers without Atomics.waitAsync. No JS
 * runs here: the known wait helper uses the shared-memory wait queue. */
rlw_val rlw_wait_url(rlw_bindgen *host)
{
    static const char js[] = "onmessage = function (ev) { let [ia, index, value] = ev.data; ia = new Int32Array(ia.buffer); let result = Atomics.wait(ia, index, value); postMessage(result); }; ";
    rlw_realm *r = host->realm;
    rlw_val blob = rlw_instance(r,"Blob");
    rlw_set(r,blob,"\001body",rlw_string(r,js,sizeof js-1));
    rlw_set(r,blob,"\001wait",RLW_TRUE);
    rlw_set(r,blob,"type",rlw_string(r,"text/javascript",15));
    rlw_set(r,blob,"size",rlw_number(r,sizeof js-1));
    rlw_val url = rlw_object_url(host,blob);
    rlw_release(r,blob);
    return url;
}

static void release_worker(rlw_realm *r, void *data)
{
    rlw_release(r,(uintptr_t)data);
}

static rlw_val wait_reply(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)self;
    rlw_val worker = (uintptr_t)data;
    rlw_val fn = rlw_get(r,worker,"onmessage");
    if (n && rlw_kind(r,fn)==RLW_K_FUNCTION) {
        rlw_val event = rlw_instance(r,"MessageEvent");
        rlw_set(r,event,"data",rlw_retain(r,args[0]));
        rlw_release(r,rlw_call(r,fn,worker,&event,1));
        rlw_release(r,event);
    }
    rlw_release(r,fn);
    return RLW_UNDEFINED;
}

static rlw_val wait_post(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    if (!n || rlw_length(r,args[0]) != 3)
        return RLW_UNDEFINED;
    rlw_val inputs[3];
    for (unsigned i=0;i<3;i++)
        inputs[i] = rlw_index(r,args[0],i);
    rlw_val fn = rlw_wait_function(data);
    rlw_val result = rlw_call(r,fn,RLW_UNDEFINED,inputs,3);
    rlw_release(r,fn);
    for (unsigned i=0;i<3;i++)
        rlw_release(r,inputs[i]);
    if (result == RLW_UNDEFINED)
        return result;
    rlw_val value = rlw_get(r,result,"value");
    rlw_val promise = rlw_resolved(r,value);
    rlw_val reply = rlw_function_owning(r,wait_reply,(void *)(uintptr_t)rlw_retain(r,self),release_worker);
    rlw_release(r,rlw_then(r,promise,reply,RLW_UNDEFINED));
    rlw_release(r,reply);
    rlw_release(r,promise);
    rlw_release(r,value);
    rlw_release(r,result);
    return RLW_UNDEFINED;
}

rlw_val rlw_spawn(rl_ctx *c, uint8_t *mem, rlw_val options)
{
    rlw_bindgen *host = c->host;
    rlw_realm *r = host->realm;
    rlw_val url = rlw_span(c,mem,c->fp[0],c->fp[1],1,'s');
    if (c->trap)
        return RLW_UNDEFINED;
    rlw_val blob = rlw_object_url_lookup(host,url);
    int wait = rlw_get(r,blob,"\001wait")==RLW_TRUE;
    rlw_release(r,blob);
    if (wait) {
        rlw_val worker = rlw_instance(r,"Worker");
        rlw_set(r,worker,"postMessage",rlw_function(r,wait_post,c));
        rlw_release(r,url);
        return worker;
    }
    rlw_val name = rlw_get(r,options,"name");
    const char *text = rlw_str(r,name,NULL);
    rlw_val obj = rlw_worker_new(r,rlw_str(r,url,NULL),text ? text : "",host->worker_init,host->worker_data);
    rlw_release(r,name);
    rlw_release(r,url);
    if (obj == RLW_UNDEFINED)
        rlw_unsupported(c,mem,host->active_import);
    return obj;
}
#define RLW_MODULE 0x4d4f4455u
#define RLW_SHARED_VIEW 0x53484152u

typedef struct shared_view {
    rlw_view view;
    struct rl_wasm_shared *storage;
} shared_view;

static void *clone_shared_view(void *data)
{
    shared_view *copy = malloc(sizeof *copy);
    if (!copy)
        rl_stop("wasm", "WebAssembly cannot clone a shared memory view");
    *copy = *(shared_view *)data;
    rl_wasm_shared_retain(copy->storage);
    return copy;
}

static void drop_shared_view(void *data)
{
    shared_view *view = data;
    rl_wasm_shared_release(view->storage);
    free(view);
}

/* Lifted module descriptors live in the executable's read-only data. */
static void *clone_module(void *data) { return data; }

rlw_val rlw_module(rl_ctx *c)
{
    rlw_realm *r = ((rlw_bindgen *)c->host)->realm;
    rlw_val module = rlw_instance(r, "WebAssembly.Module");
    rlw_set(r, module, "\001module", rlw_cloneable_host(r, RLW_MODULE, (void *)c->mod, NULL, clone_module));
    return module;
}

rl_ctx *rlw_new_sharing(rlw_realm *r, rlw_val module, rlw_val memory, uint8_t **mem)
{
    if (!rlw_instanceof(r, module, "WebAssembly.Module") || !rlw_instanceof(r, memory, "WebAssembly.Memory"))
        return NULL;
    rlw_val handle = rlw_get(r, module, "\001module");
    const rl_wasm_module *m = rlw_host_ptr(r, handle, RLW_MODULE);
    rlw_val buffer = rlw_get(r, memory, "buffer");
    rlw_val bytes = rlw_get(r, buffer, "\001bytes");
    shared_view *view = rlw_host_ptr(r, bytes, RLW_SHARED_VIEW);
    rl_ctx *c = m && view ? rl_wasm_new_on_memory(m, view->storage, mem) : NULL;
    rlw_release(r, bytes);
    rlw_release(r, buffer);
    rlw_release(r, handle);
    return c;
}

/* wasm-bindgen-rayon waits for every instance to finish initialization
 * before calling build. Worker entry can then block on the builder's channel;
 * never join a running pool on the calling thread. */
typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    unsigned ready;
    int failed, release;
} rayon_gate;

typedef struct {
    rayon_gate *gate;
    rl_ctx *ctx;
    uint8_t *mem;
    uint64_t receiver;
} rayon_job;

static void *rayon_worker(void *arg)
{
    rayon_job job = *(rayon_job *)arg;
    free(arg);
    rl_ctx *c = job.ctx;
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r, .global = rlw_object(r), .loop = rlw_loop_new(r, NULL, NULL)};
    c->host = &host;
    uint64_t stack = 0;
    int failed = rl_wasm_instantiate(c, job.mem) ||
        invoke(c, job.mem, "__wbindgen_start", &stack, 1, NULL, 0);
    rayon_gate *g = job.gate;
    pthread_mutex_lock(&g->lock);
    g->failed |= failed;
    ++g->ready;
    pthread_cond_broadcast(&g->changed);
    while (!g->release)
        pthread_cond_wait(&g->changed, &g->lock);
    int run = !g->failed;
    --g->ready;
    pthread_cond_broadcast(&g->changed);
    pthread_mutex_unlock(&g->lock);
    if (run)
        invoke(c, job.mem, "wbg_rayon_start_worker", &job.receiver, 1, NULL, 0);
    rlw_loop_free(host.loop);
    rlw_realm_free(r);
    rl_wasm_free(c, job.mem);
    return NULL;
}

rlw_val rlw_start_workers(rl_ctx *c, uint8_t *mem, rlw_val module, rlw_val memory, uint32_t builder)
{
    rlw_realm *r = ((rlw_bindgen *)c->host)->realm;
    uint64_t ptr = builder, count, receiver;
    if (invoke(c, mem, "wbg_rayon_poolbuilder_numThreads", &ptr, 1, &count, 1) ||
        invoke(c, mem, "wbg_rayon_poolbuilder_receiver", &ptr, 1, &receiver, 1))
        return RLW_UNDEFINED;
    int64_t f = rl_wasm_export_index(c->mod, "wbg_rayon_start_worker", RL_WASM_FUNC);
    rayon_gate gate = {.lock = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER};
    unsigned started = 0;
    if (count <= 64 && f >= 0 && rl_wasm_word_arity(c->mod, (uint32_t)f, 0) == 1 && !c->mod->func_arity[f][1]) {
        while (started < count) {
            rayon_job *job = calloc(1, sizeof *job);
            if (!job)
                break;
            job->gate = &gate;
            job->receiver = receiver;
            job->ctx = rlw_new_sharing(r, module, memory, &job->mem);
            pthread_t thread;
            if (!job->ctx || job->ctx->mod != c->mod || job->ctx->shared != c->shared ||
                pthread_create(&thread, NULL, rayon_worker, job)) {
                if (job->ctx)
                    rl_wasm_free(job->ctx, job->mem);
                free(job);
                break;
            }
            pthread_detach(thread);
            ++started;
        }
    }
    pthread_mutex_lock(&gate.lock);
    while (gate.ready != started)
        pthread_cond_wait(&gate.changed, &gate.lock);
    gate.failed |= !started || started != count;
    gate.release = 1;
    pthread_cond_broadcast(&gate.changed);
    while (gate.ready)
        pthread_cond_wait(&gate.changed, &gate.lock);
    pthread_mutex_unlock(&gate.lock);
    pthread_cond_destroy(&gate.changed);
    pthread_mutex_destroy(&gate.lock);
    if (gate.failed) {
        rlw_val reject, p = rlw_promise(r, NULL, &reject);
        rlw_val error = rlw_instance(r, "Error");
        rlw_release(r, rlw_call(r, reject, RLW_UNDEFINED, &error, 1));
        rlw_release(r, error);
        rlw_release(r, reject);
        return p;
    }
    if (invoke(c, mem, "wbg_rayon_poolbuilder_build", &ptr, 1, NULL, 0))
        return RLW_UNDEFINED;
    return rlw_resolved(r, RLW_UNDEFINED);
}

static void *memory_bytes(rlw_realm *r, rlw_val buffer, size_t *length)
{
    rlw_val h = rlw_get(r, buffer, "\001bytes");
    shared_view *shared = rlw_host_ptr(r, h, RLW_SHARED_VIEW);
    const rlw_view *v = shared ? &shared->view : rlw_as_view(r, h);
    rlw_release(r, h);
    if (!v)
        return NULL;
    *length = v->bytes;
    return v->data;
}

rlw_val rlw_u8_new(rl_ctx *c, uint8_t *mem, rlw_val buffer, uint32_t offset, uint64_t length)
{
    rlw_realm *r = ((rlw_bindgen *)c->host)->realm;
    size_t n;
    uint8_t *bytes = rlw_bytes(r, buffer, &n);
    rlw_val result = RLW_UNDEFINED;
    if (bytes && length == UINT64_MAX && rlw_instanceof(r, buffer, "Uint8Array"))
        result = rlw_u8_copy(r, bytes, n);
    else if (bytes && (length == UINT64_MAX || length <= SIZE_MAX))
        result = rlw_u8_view(r, buffer, offset, length == UINT64_MAX ? n : (size_t)length);
    if (result == RLW_UNDEFINED)
        rl_wasm_trap(c, mem, RL_WASM_TRAP_MEMORY, c->pc);
    return result;
}

rlw_val rlw_copy_bytes(rl_ctx *c, uint8_t *mem, uint32_t addr, uint32_t length, rlw_val source)
{
    rlw_realm *r = ((rlw_bindgen *)c->host)->realm;
    if ((uint64_t)addr + length <= rl_wasm_size(c)) {
        if (source == RLW_UNDEFINED)
            return rlw_u8_copy(r, mem + addr, length);
        size_t size;
        const uint8_t *bytes = rlw_bytes(r, source, &size);
        if (bytes && size <= length) {
            memmove(mem + addr, bytes, size);
            return RLW_UNDEFINED;
        }
    }
    rl_wasm_trap(c, mem, RL_WASM_TRAP_MEMORY, c->pc);
    return RLW_UNDEFINED;
}

rlw_val rlw_memory(rl_ctx *c, uint8_t *mem)
{
    rlw_realm *r = ((rlw_bindgen *)c->host)->realm;
    rlw_val obj = rlw_instance(r,"WebAssembly.Memory");
    rlw_val buffer = rlw_instance(r,c->shared ? "SharedArrayBuffer" : "ArrayBuffer");
    shared_view v = {{mem, rl_wasm_size(c), 1, 'u'}, c->shared};
    rlw_val bytes;
    if (c->shared) {
        bytes = rlw_cloneable_host(r, RLW_SHARED_VIEW, clone_shared_view(&v), drop_shared_view, clone_shared_view);
    } else {
        rlw_view *plain = malloc(sizeof *plain);
        if (!plain)
            rl_stop("wasm", "WebAssembly cannot allocate a byte view");
        *plain = v.view;
        bytes = rlw_host(r, RLW_VIEW, plain, free);
    }
    rlw_set(r, buffer, "byteLength", rlw_number(r, (double)v.view.bytes));
    rlw_set(r, buffer, "\001bytes", bytes);
    rlw_storage(r, buffer, memory_bytes);
    rlw_set(r,obj,"buffer",buffer);
    return obj;
}

rlw_val rlw_buffer_view(rl_ctx *c, uint8_t *mem, rlw_val buffer, unsigned width, char kind)
{
    rlw_bindgen *host = c->host;
    rlw_realm *r = host->realm;
    rlw_val backing = rlw_get(r,buffer,"\001bytes");
    shared_view *shared = rlw_host_ptr(r, backing, RLW_SHARED_VIEW);
    const rlw_view *src = shared ? &shared->view : rlw_as_view(r, backing);
    rlw_val result = RLW_UNDEFINED;
    if (src && src->data == mem && src->bytes <= rl_wasm_size(c) && !(src->bytes % width)) {
        rlw_view *v = malloc(sizeof *v);
        if (!v)
            rl_stop("wasm", "WebAssembly cannot allocate a typed array view");
        *v = (rlw_view){mem,src->bytes,width,kind};
        result = rlw_host(r,RLW_VIEW,v,free);
    } else {
        rlw_unsupported(c,mem,host->active_import);
    }
    rlw_release(r,backing);
    return result;
}
double rlw_now(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_REALTIME,&t))
        return NAN;
    return (double)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static rlw_val read_date(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)args; (void)n;
    rlw_val value = rlw_get(r,self,"\001time");
    if (!data)
        return value;
    double ms = rlw_num(r,value);
    rlw_release(r,value);
    if (!isfinite(ms))
        return rlw_number(r,NAN);
    time_t seconds = (time_t)floor(ms/1000);
    struct tm local,utc;
#ifdef _WIN32
    if (localtime_s(&local,&seconds) || gmtime_s(&utc,&seconds))
#else
    if (!localtime_r(&seconds,&local) || !gmtime_r(&seconds,&utc))
#endif
        return rlw_number(r,NAN);
    int days = local.tm_year == utc.tm_year ? utc.tm_yday - local.tm_yday : utc.tm_year > local.tm_year ? 1 : -1;
    return rlw_number(r,days*1440+(utc.tm_hour-local.tm_hour)*60+utc.tm_min-local.tm_min);
}

rlw_val rlw_date(rlw_realm *r, double ms)
{
    rlw_val date = rlw_instance(r,"Date");
    rlw_set(r,date,"\001time",rlw_number(r,fabs(ms) <= 8.64e15 ? trunc(ms) : NAN));
    rlw_set(r,date,"getTime",rlw_function(r,read_date,NULL));
    rlw_set(r,date,"getTimezoneOffset",rlw_function(r,read_date,r));
    return date;
}
static rlw_val time_zone(rlw_realm *r)
{
    const char *zone = getenv("TZ");
#ifndef _WIN32
    char path[1024];
    if (!zone) {
        ssize_t n = readlink("/etc/localtime",path,sizeof(path)-1);
        if (n>0 && (size_t)n<sizeof(path)-1) {
            path[n] = 0;
            const char *part = strstr(path,"/zoneinfo/");
            if (part)
                zone = part+10;
        }
    }
#endif
    if (zone && *zone == ':')
        zone++;
    if (!zone || !*zone || *zone == '/')
        zone = "UTC";
    return rlw_string(r,zone,strlen(zone));
}

static rlw_val resolved_options(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    rlw_val options = rlw_object(r);
    rlw_set(r,options,"timeZone",rlw_get(r,self,"\001zone"));
    return options;
}

rlw_val rlw_datetime(rlw_realm *r, rlw_val options)
{
    rlw_val zone = rlw_get(r,options,"timeZone");
    if (zone == RLW_UNDEFINED)
        zone = time_zone(r);
    rlw_val fmt = rlw_instance(r,"Intl.DateTimeFormat");
    rlw_set(r,fmt,"\001zone",zone);
    rlw_set(r,fmt,"resolvedOptions",rlw_function(r,resolved_options,NULL));
    return fmt;
}
rlw_val rlw_descriptor(rlw_realm *r, rlw_val obj, rlw_val key)
{
    const char *name = rlw_str(r,key,NULL);
    if (!name || !rlw_has(r,obj,name))
        return RLW_UNDEFINED;
    rlw_val result = rlw_object(r);
    rlw_set(r,result,"value",rlw_get(r,obj,name));
    rlw_set(r,result,"enumerable",RLW_TRUE);
    rlw_set(r,result,"writable",RLW_TRUE);
    rlw_set(r,result,"configurable",RLW_TRUE);
    return result;
}
typedef struct {
    rl_wasm_waiter *waiter;
    rlw_val resolve;
} async_wait;

static void drop_wait(rlw_realm *r, void *data)
{
    async_wait *w = data;
    rl_wasm_wait_cancel(w->waiter);
    rlw_release(r,w->resolve);
    free(w);
}

static rlw_val complete_wait(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)self; (void)args; (void)n;
    async_wait *w = data;
    rlw_val ok = rlw_string(r,"ok",2);
    rlw_release(r,rlw_call(r,w->resolve,RLW_UNDEFINED,&ok,1));
    rlw_release(r,ok);
    return RLW_UNDEFINED;
}

rlw_val rlw_wait_async(rl_ctx *c, rlw_val view, uint32_t index, uint32_t expected)
{
    rlw_bindgen *host = c->host;
    rlw_realm *r = host->realm;
    const rlw_view *v = rlw_as_view(r,view);
    if (!host->loop || !c->shared || !v || v->width != 4 || v->kind != 'i' || index >= v->bytes/4) {
        rlw_unsupported(c,NULL,host->active_import);
        return RLW_UNDEFINED;
    }
    async_wait *w = calloc(1,sizeof *w);
    if (!w)
        rl_stop("wasm", "WebAssembly cannot allocate an asynchronous wait");
    rlw_val result = rlw_object(r);
    rlw_val promise = rlw_promise(r,&w->resolve,NULL);
    rlw_val fn = rlw_function_owning(r,complete_wait,w,drop_wait);
    rlw_ticket *ticket = rlw_loop_defer(host->loop,fn);
    rlw_release(r,fn);
    w->waiter = rl_wasm_wait_async(v->data,(uint64_t)index*4,expected,rlw_loop_signal,ticket);
    if (w->waiter) {
        rlw_set(r,result,"async",RLW_TRUE);
        rlw_set(r,result,"value",promise);
    } else {
        rlw_loop_cancel(ticket);
        rlw_release(r,promise);
        rlw_set(r,result,"async",RLW_FALSE);
        rlw_set(r,result,"value",rlw_string(r,"not-equal",9));
    }
    return result;
}

static rlw_val call_wait(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)self;
    if (n != 3)
        return RLW_UNDEFINED;
    double index = rlw_num(r,args[1]), expected = rlw_num(r,args[2]);
    if (!(index >= 0 && index <= UINT32_MAX && expected >= INT32_MIN && expected <= INT32_MAX))
        return RLW_UNDEFINED;
    return rlw_wait_async(data,args[0],(uint32_t)index,(uint32_t)(int32_t)expected);
}

rlw_val rlw_wait_function(rl_ctx *c)
{
    rlw_bindgen *host = c->host;
    return rlw_function(host->realm,call_wait,c);
}
unsigned rlw_enum_index(rlw_realm *r, rlw_val v, const char *const *names, unsigned count)
{
    size_t len;
    const char *s = rlw_str(r,v,&len);
    if (s)
        for (unsigned i=0;i<count;i++)
            if (strlen(names[i])==len && !memcmp(names[i],s,len))
                return i;
    return count;
}
uint64_t rlw_execute_promise(rl_ctx *c, uint8_t *mem, const char *executor)
{
    rlw_bindgen *host = c->host;
    rlw_realm *r = host->realm;
    rlw_val resolve, reject;
    rlw_val promise = rlw_promise(r, &resolve, &reject);
    uint64_t args[] = {c->fp[0], c->fp[1], resolve, reject};
    uint64_t rc = invoke(c, mem, executor, args, 4, NULL, 0);
    if (rc && c->trap == RL_WASM_TRAP_EXCEPTION) {
        c->trap = 0;
        rlw_release(r, rlw_call(r, reject, RLW_UNDEFINED, &host->exception, 1));
        rlw_release(r, host->exception);
        host->exception = RLW_UNDEFINED;
        rc = RL_OK;
    }
    rlw_release(r, resolve);
    rlw_release(r, reject);
    if (rc)
        rlw_release(r, promise);
    else
        c->fp[0] = promise;
    return rc;
}
rlw_val rlw_key_range(rl_ctx *c, uint8_t *mem, rlw_val lower, rlw_val upper)
{
    rlw_bindgen *host = c->host;
    rlw_realm *r = host->realm;
    size_t n, m;
    const char *lo = rlw_str(r, lower, &n), *hi = rlw_str(r, upper, &m);
    /* The SQLite adapter currently stores string keys only. */
    int cmp = lo && hi ? memcmp(lo,hi,n < m ? n : m) : 1;
    if (cmp > 0 || (!cmp && n > m)) {
        rlw_release(r,host->exception);
        host->exception = rlw_error(c, rlw_string(r,"DataError",9));
        rl_wasm_trap(c, mem, RL_WASM_TRAP_EXCEPTION, c->pc);
        return RLW_UNDEFINED;
    }
    rlw_val range = rlw_instance(r,"IDBKeyRange");
    rlw_set(r,range,"lower",rlw_retain(r,lower));
    rlw_set(r,range,"upper",rlw_retain(r,upper));
    rlw_set(r,range,"lowerOpen",RLW_FALSE);
    rlw_set(r,range,"upperOpen",RLW_FALSE);
    return range;
}
rlw_val rlw_image_data(rl_ctx *c, uint8_t *mem, rlw_val view, uint32_t width)
{
    rlw_bindgen *host = c->host;
    rlw_realm *r = host->realm;
    size_t n;
    if (!rlw_instanceof(r,view,"Uint8ClampedArray") || !rlw_bytes(r,view,&n) || !n || !width ||
        n % (4ull * width)) {
        rlw_release(r,host->exception);
        host->exception = rlw_error(c,rlw_string(r,"IndexSizeError",14));
        rl_wasm_trap(c,mem,RL_WASM_TRAP_EXCEPTION,c->pc);
        return RLW_UNDEFINED;
    }
    rlw_val image = rlw_instance(r,"ImageData");
    rlw_set(r,image,"data",rlw_retain(r,view));
    rlw_set(r,image,"width",rlw_number(r,width));
    rlw_set(r,image,"height",rlw_number(r,n/4/width));
    return image;
}
static rlw_val host_error(rl_ctx *c, uint8_t *mem, const char *reason)
{
    rlw_bindgen *host = c->host;
    rlw_release(host->realm,host->exception);
    host->exception = rlw_error(c,rlw_string(host->realm,reason,strlen(reason)));
    rl_wasm_trap(c,mem,RL_WASM_TRAP_EXCEPTION,c->pc);
    return RLW_UNDEFINED;
}

rlw_val rlw_video_new(rl_ctx *c, uint8_t *mem, const char *name, const rlw_val *args, unsigned count)
{
    rlw_bindgen *host = c->host;
    rlw_realm *r = host->realm;
    rlw_val ctor = rlw_get(r, host->global, name);
    rlw_val value = rlw_kind(r, ctor) == RLW_K_FUNCTION
        ? rlw_call(r, ctor, host->global, args, count)
        : host_error(c, mem, "NotSupportedError");
    rlw_release(r, ctor);
    return value;
}

rlw_val rlw_blob(rl_ctx *c, uint8_t *mem, rlw_val parts, rlw_val options)
{
    rlw_realm *r = ((rlw_bindgen *)c->host)->realm;
    if (rlw_kind(r,parts) != RLW_K_ARRAY)
        return host_error(c,mem,"TypeError");
    char *body = NULL;
    size_t used = 0, capacity = 0;
    for (uint32_t i=0; i<rlw_length(r,parts); i++) {
        rlw_val part = rlw_index(r,parts,i);
        if (rlw_instanceof(r,part,"Blob")) {
            rlw_val data = rlw_get(r,part,"\001body");
            rlw_release(r,part);
            part = data;
        }
        size_t n;
        const void *src = rlw_str(r,part,&n);
        if (!src)
            src = rlw_bytes(r,part,&n);
        if (!src || n > UINT32_MAX-used) {
            rlw_release(r,part);
            free(body);
            return host_error(c,mem,"TypeError");
        }
        if (n+used > capacity) {
            capacity = used+n;
            if (capacity < SIZE_MAX/2)
                capacity *= 2;
            char *next = realloc(body,capacity);
            if (!next) {
                rlw_release(r,part);
                free(body);
                return host_error(c,mem,"RangeError");
            }
            body = next;
        }
        if (n)
            memcpy(body+used,src,n);
        used += n;
        rlw_release(r,part);
    }
    rlw_val blob = rlw_instance(r,"Blob");
    rlw_set(r,blob,"\001body",rlw_string(r,body ? body : "",used));
    free(body);
    rlw_set(r,blob,"size",rlw_number(r,used));
    rlw_val type = rlw_get(r,options,"type");
    size_t length = 0;
    const char *mime = rlw_str(r,type,&length);
    char *lower = malloc(length+1);
    if (!lower)
        rl_stop("wasm", "WebAssembly cannot allocate a lowercase string");
    for (size_t i=0; i<length; i++) {
        if (mime[i] < 32 || mime[i] > 126) {
            length = 0;
            break;
        }
        lower[i] = mime[i] >= 'A' && mime[i] <= 'Z' ? mime[i]+32 : mime[i];
    }
    rlw_set(r,blob,"type",rlw_string(r,lower,length));
    free(lower);
    rlw_release(r,type);
    return blob;
}

rlw_val rlw_object_url(rlw_bindgen *host, rlw_val blob)
{
    rlw_realm *r = host->realm;
    if (!rlw_instanceof(r,blob,"Blob"))
        return RLW_UNDEFINED;
    if (!host->object_urls)
        host->object_urls = rlw_object(r);
    char key[48];
    int n = snprintf(key,sizeof key,"blob:null/%llu",(unsigned long long)++host->next_url);
    rlw_set(r,host->object_urls,key,rlw_retain(r,blob));
    return rlw_string(r,key,(size_t)n);
}

rlw_val rlw_object_url_lookup(rlw_bindgen *host, rlw_val url)
{
    size_t n;
    const char *key = rlw_str(host->realm,url,&n);
    return key && strlen(key)==n ? rlw_get(host->realm,host->object_urls,key) : RLW_UNDEFINED;
}

rlw_val rlw_revoke_url(rl_ctx *c, uint8_t *mem)
{
    rlw_bindgen *host = c->host;
    rlw_realm *r = host->realm;
    rlw_val url = rlw_span(c,mem,c->fp[0],c->fp[1],1,'s');
    rlw_val blob = rlw_object_url_lookup(host,url);
    if (blob != RLW_UNDEFINED)
        rlw_set(r,host->object_urls,rlw_str(r,url,NULL),RLW_UNDEFINED);
    rlw_release(r,blob);
    rlw_release(r,url);
    return RLW_UNDEFINED;
}
static void release_reader(rlw_realm *r, void *data)
{
    rlw_release(r,(uintptr_t)data);
}

static rlw_val finish_read(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)self; (void)args; (void)n;
    rlw_val reader = (uintptr_t)data;
    rlw_val result = rlw_get(r,reader,"\001pending");
    rlw_set(r,reader,"\001pending",RLW_UNDEFINED);
    rlw_set(r,reader,"result",result);
    rlw_set(r,reader,"readyState",rlw_number(r,2));
    const char *events[] = {"onload","onloadend"};
    for (unsigned i=0;i<2;i++) {
        rlw_val handler = rlw_get(r,reader,events[i]);
        if (rlw_kind(r,handler)==RLW_K_FUNCTION) {
            rlw_val event = rlw_instance(r,"ProgressEvent");
            rlw_set(r,event,"target",rlw_retain(r,reader));
            rlw_set(r,event,"type",rlw_string(r,events[i]+2,strlen(events[i]+2)));
            rlw_release(r,rlw_call(r,handler,reader,&event,1));
            rlw_release(r,event);
        }
        rlw_release(r,handler);
    }
    return RLW_UNDEFINED;
}

static rlw_val read_blob(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)data;
    if (!n || !rlw_instanceof(r,args[0],"Blob"))
        return RLW_UNDEFINED;
    rlw_val state = rlw_get(r,self,"readyState");
    int busy = rlw_num(r,state)==1;
    rlw_release(r,state);
    if (busy)
        return RLW_UNDEFINED;
    rlw_val body = rlw_get(r,args[0],"\001body");
    size_t size;
    const char *bytes = rlw_str(r,body,&size);
    rlw_val view = rlw_u8_copy(r,(const uint8_t *)bytes,size);
    rlw_release(r,body);
    rlw_set(r,self,"\001pending",rlw_get(r,view,"buffer"));
    rlw_release(r,view);
    rlw_set(r,self,"readyState",rlw_number(r,1));
    rlw_set(r,self,"result",RLW_NULL);
    rlw_val task = rlw_function_owning(r,finish_read,(void *)(uintptr_t)rlw_retain(r,self),release_reader);
    rlw_queue_microtask(r,task);
    rlw_release(r,task);
    return RLW_UNDEFINED;
}

rlw_val rlw_file_reader(rlw_realm *r)
{
    rlw_val reader = rlw_instance(r,"FileReader");
    rlw_set(r,reader,"readyState",rlw_number(r,0));
    rlw_set(r,reader,"result",RLW_NULL);
    rlw_set(r,reader,"error",RLW_NULL);
    rlw_set(r,reader,"readAsArrayBuffer",rlw_function(r,read_blob,NULL));
    return reader;
}

rlw_val rlw_empty_image(rlw_realm *r)
{
    rlw_val image = rlw_instance(r,"HTMLImageElement");
    rlw_set(r,image,"complete",RLW_TRUE);
    rlw_set(r,image,"src",rlw_string(r,"",0));
    const char *dimensions[] = {"width","height","naturalWidth","naturalHeight"};
    for (unsigned i=0;i<4;i++)
        rlw_set(r,image,dimensions[i],rlw_number(r,0));
    return image;
}