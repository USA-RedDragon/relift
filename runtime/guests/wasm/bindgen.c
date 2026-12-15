#include "bindgen.h"

#include <stdlib.h>

#define RLW_VIEW 1u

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
        abort();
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

rlw_val rlw_method(rl_ctx *c, rlw_val self, const char *key, const rlw_val *args, unsigned n)
{
    rlw_realm *r = ((rlw_bindgen *)c->host)->realm;
    rlw_val fn = rlw_get(r, self, key);
    if (rlw_kind(r, fn) != RLW_K_FUNCTION)
        c->trap = RL_WASM_TRAP_UNSUPPORTED;
    rlw_val value = rlw_call(r, fn, self, args, n);
    rlw_release(r, fn);
    return value;
}

uint64_t rlw_result(rl_ctx *c, uint8_t *mem, rlw_val v, char type)
{
    rlw_realm *r = ((rlw_bindgen *)c->host)->realm;
    switch (type) {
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
