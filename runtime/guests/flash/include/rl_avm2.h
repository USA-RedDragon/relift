/**
 * @file rl_avm2.h
 * @brief The C ABI between relift-emitted AVM2 methods and the Flash
 * runtime that implements the primitives (cpus/avm2/README.md). Generated
 * by relift_cpu_avm2::frontend::header(); cpus/avm2/tests/abi.rs checks the
 * committed copy.
 *
 * A lifted method is an rl_fn, uint64_t f(rl_ctx *c, uint8_t *mem), run
 * on a context the runtime makes for the call: w points at the method's
 * register window (slot i is local i below num_locals, then the operand
 * stack, then the local scope stack), slots is its length. The method reads
 * and writes the window only through c->w, never caching a slot across a
 * primitive call. It returns RL_OK with the result in slot 0 (returnvalue;
 * returnvoid leaves undefined there), or RL_PENDING with an exception
 * pending in the runtime. A domain-memory access reads or writes the bytes
 * at mem + dm_base + address; dm_len is the domain memory's length.
 *
 * Every primitive takes the context and its lift-time arguments (slot
 * numbers, pool indexes, counts) and returns a status: RL_OK, RL_PENDING,
 * or RL_AVM2_TAKEN + i for a branch's slow primitive that took the branch
 * (lookupswitch: case i).
 */
#ifndef RL_AVM2_H
#define RL_AVM2_H

#include <relift/memory_le.h>

#include <math.h>
#include <stdint.h>
#include <string.h>

/** @brief The status of a branch's slow primitive that took the branch; RL_AVM2_TAKEN + i for lookupswitch case i. */
#define RL_AVM2_TAKEN 2u

/** @brief One window slot: Ruffle's Value discriminant (bit 7 is the with flag of a scope slot) and its payload (an int, a double's bits or a runtime handle). */
typedef struct rl_avm2_slot {
    uint8_t tag;
    uint64_t payload;
} rl_avm2_slot;

/** @brief The context of one call of a lifted method. */
struct rl_ctx {
    /** @brief The core's block (rl_ctx_common). */
    rl_pending pend;
    RL_PTR(struct rl_thread *, thread);
    RL_PTR(rl_fn *, disp_table);
    uint64_t disp_lo;
    uint64_t disp_count;
    /** @brief The register window. */
    RL_PTR(rl_avm2_slot *, w);
    /** @brief Its length in slots. */
    uint32_t slots;
    /** @brief The domain memory's length in bytes. */
    uint32_t dm_len;
    /** @brief The domain memory's base, added to mem. */
    uint64_t dm_base;
    /** @brief Target of a computed transfer. */
    uint64_t pc;
    /** @brief The runtime's own state for the call. */
    RL_PTR(void *, host);
};

/** @brief The dispatch entries lifted code names are this layer's own symbols. */
#define rl_dispatch_miss rl_avm2_dispatch_miss
#define rl_dispatch_jump_miss rl_avm2_dispatch_miss

/** @brief Reports a computed transfer to an address no block of the method has (c->pend.pc the site); returns RL_PENDING. */
RL_RUNTIME_API uint64_t rl_avm2_dispatch_miss(rl_ctx *c, uint8_t *mem);

/** @brief Every computed transfer stays inside its method, whose C switches to the target: none goes through dispatch. */
static inline rl_fn rl_jump_find(rl_ctx *c, uint64_t target) { (void)c; (void)target; return NULL; }
static inline rl_fn rl_indirect(rl_ctx *c, uint64_t target) { (void)c; (void)target; return rl_dispatch_miss; }

/** @brief One method of an ABC file's table: its index in the ABC's method list, its window length, whether it is a stop entry (the method did not verify or lift; fn reports it), and the function. */
typedef struct rl_avm2_method {
    uint32_t method;
    uint32_t slots;
    uint32_t stop;
    rl_fn fn;
} rl_avm2_method;

/** @brief The methods of one ABC file, keyed by the SHA-256 of its exact bytes (a DoAbc or DoAbc2 tag's data after flags and name), sorted by method index. */
typedef struct rl_avm2_table {
    uint8_t sha256[32];
    uint32_t count;
    const rl_avm2_method *methods;
} rl_avm2_table;

/** @brief Reports that method `method` of the ABC file with hash `sha256` was not lifted, for `reason`, and makes that a pending stop; returns RL_PENDING. */
RL_RUNTIME_API uint64_t rl_avm2_stop(rl_ctx *c, const uint8_t *sha256, uint32_t method, const char *reason);
/** @brief Reports a block the emitter could not write (guest address pc, raw unit insn); returns RL_PENDING. */
RL_RUNTIME_API uint32_t rl_avm2_undefined(rl_ctx *c, uint64_t pc, uint64_t insn);

static inline double rl_avm2_d(uint64_t b) { double f; memcpy(&f, &b, 8); return f; }
static inline uint64_t rl_avm2_db(double f) { uint64_t b; memcpy(&b, &f, 8); return b; }
static inline float rl_avm2_s(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static inline uint32_t rl_avm2_sb(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }

/** @brief ECMAScript % on two doubles' bits: C fmod (ECMA-262 11.5.3). */
static inline uint64_t rl_es_fmod(uint64_t a, uint64_t b) { return rl_avm2_db(fmod(rl_avm2_d(a), rl_avm2_d(b))); }

/** @brief The IEEE operations of the IR (FpOp): round to nearest even, truncating conversions saturate and give 0 for NaN. */
static inline uint32_t rl_avm2_f32_add(uint32_t a, uint32_t b) { return rl_avm2_sb(rl_avm2_s(a) + rl_avm2_s(b)); }
static inline uint32_t rl_avm2_f32_sub(uint32_t a, uint32_t b) { return rl_avm2_sb(rl_avm2_s(a) - rl_avm2_s(b)); }
static inline uint32_t rl_avm2_f32_mul(uint32_t a, uint32_t b) { return rl_avm2_sb(rl_avm2_s(a) * rl_avm2_s(b)); }
static inline uint32_t rl_avm2_f32_div(uint32_t a, uint32_t b) { return rl_avm2_sb(rl_avm2_s(a) / rl_avm2_s(b)); }
static inline uint32_t rl_avm2_f32_trunc(uint32_t a) { return rl_avm2_sb(truncf(rl_avm2_s(a))); }
static inline uint8_t rl_avm2_f32_s8(uint32_t a) { double x = (double)rl_avm2_s(a); if (x != x) return 0; if (x >= 128.0) return (uint8_t)INT8_MAX; if (x < -128.0) return (uint8_t)INT8_MIN; return (uint8_t)(int8_t)x; }
static inline uint32_t rl_avm2_s8_f32(uint8_t a) { return rl_avm2_sb((float)(int8_t)a); }
static inline uint32_t rl_avm2_u8_f32(uint8_t a) { return rl_avm2_sb((float)a); }
static inline uint16_t rl_avm2_f32_s16(uint32_t a) { double x = (double)rl_avm2_s(a); if (x != x) return 0; if (x >= 32768.0) return (uint16_t)INT16_MAX; if (x < -32768.0) return (uint16_t)INT16_MIN; return (uint16_t)(int16_t)x; }
static inline uint32_t rl_avm2_s16_f32(uint16_t a) { return rl_avm2_sb((float)(int16_t)a); }
static inline uint32_t rl_avm2_u16_f32(uint16_t a) { return rl_avm2_sb((float)a); }
static inline uint32_t rl_avm2_f32_s32(uint32_t a) { double x = (double)rl_avm2_s(a); if (x != x) return 0; if (x >= 2147483648.0) return (uint32_t)INT32_MAX; if (x < -2147483648.0) return (uint32_t)INT32_MIN; return (uint32_t)(int32_t)x; }
static inline uint32_t rl_avm2_s32_f32(uint32_t a) { return rl_avm2_sb((float)(int32_t)a); }
static inline uint32_t rl_avm2_u32_f32(uint32_t a) { return rl_avm2_sb((float)a); }
static inline uint64_t rl_avm2_f32_s64(uint32_t a) { double x = (double)rl_avm2_s(a); if (x != x) return 0; if (x >= 9223372036854775808.0) return (uint64_t)INT64_MAX; if (x < -9223372036854775808.0) return (uint64_t)INT64_MIN; return (uint64_t)(int64_t)x; }
static inline uint32_t rl_avm2_s64_f32(uint64_t a) { return rl_avm2_sb((float)(int64_t)a); }
static inline uint32_t rl_avm2_u64_f32(uint64_t a) { return rl_avm2_sb((float)a); }
static inline uint64_t rl_avm2_f64_add(uint64_t a, uint64_t b) { return rl_avm2_db(rl_avm2_d(a) + rl_avm2_d(b)); }
static inline uint64_t rl_avm2_f64_sub(uint64_t a, uint64_t b) { return rl_avm2_db(rl_avm2_d(a) - rl_avm2_d(b)); }
static inline uint64_t rl_avm2_f64_mul(uint64_t a, uint64_t b) { return rl_avm2_db(rl_avm2_d(a) * rl_avm2_d(b)); }
static inline uint64_t rl_avm2_f64_div(uint64_t a, uint64_t b) { return rl_avm2_db(rl_avm2_d(a) / rl_avm2_d(b)); }
static inline uint64_t rl_avm2_f64_trunc(uint64_t a) { return rl_avm2_db(trunc(rl_avm2_d(a))); }
static inline uint8_t rl_avm2_f64_s8(uint64_t a) { double x = (double)rl_avm2_d(a); if (x != x) return 0; if (x >= 128.0) return (uint8_t)INT8_MAX; if (x < -128.0) return (uint8_t)INT8_MIN; return (uint8_t)(int8_t)x; }
static inline uint64_t rl_avm2_s8_f64(uint8_t a) { return rl_avm2_db((double)(int8_t)a); }
static inline uint64_t rl_avm2_u8_f64(uint8_t a) { return rl_avm2_db((double)a); }
static inline uint16_t rl_avm2_f64_s16(uint64_t a) { double x = (double)rl_avm2_d(a); if (x != x) return 0; if (x >= 32768.0) return (uint16_t)INT16_MAX; if (x < -32768.0) return (uint16_t)INT16_MIN; return (uint16_t)(int16_t)x; }
static inline uint64_t rl_avm2_s16_f64(uint16_t a) { return rl_avm2_db((double)(int16_t)a); }
static inline uint64_t rl_avm2_u16_f64(uint16_t a) { return rl_avm2_db((double)a); }
static inline uint32_t rl_avm2_f64_s32(uint64_t a) { double x = (double)rl_avm2_d(a); if (x != x) return 0; if (x >= 2147483648.0) return (uint32_t)INT32_MAX; if (x < -2147483648.0) return (uint32_t)INT32_MIN; return (uint32_t)(int32_t)x; }
static inline uint64_t rl_avm2_s32_f64(uint32_t a) { return rl_avm2_db((double)(int32_t)a); }
static inline uint64_t rl_avm2_u32_f64(uint32_t a) { return rl_avm2_db((double)a); }
static inline uint64_t rl_avm2_f64_s64(uint64_t a) { double x = (double)rl_avm2_d(a); if (x != x) return 0; if (x >= 9223372036854775808.0) return (uint64_t)INT64_MAX; if (x < -9223372036854775808.0) return (uint64_t)INT64_MIN; return (uint64_t)(int64_t)x; }
static inline uint64_t rl_avm2_s64_f64(uint64_t a) { return rl_avm2_db((double)(int64_t)a); }
static inline uint64_t rl_avm2_u64_f64(uint64_t a) { return rl_avm2_db((double)a); }
static inline uint64_t rl_avm2_f32_f64(uint32_t a) { return rl_avm2_db((double)rl_avm2_s(a)); }
static inline uint32_t rl_avm2_f64_f32(uint64_t a) { return rl_avm2_sb((float)rl_avm2_d(a)); }

/** @brief The primitives (cpus/avm2/README.md): each returns a status. */
RL_RUNTIME_API uint32_t rl_avm2_getproperty(rl_ctx *c, uint32_t d, uint32_t obj, uint32_t mn, uint32_t rt, uint32_t n);
RL_RUNTIME_API uint32_t rl_avm2_getsuper(rl_ctx *c, uint32_t d, uint32_t obj, uint32_t mn, uint32_t rt, uint32_t n);
RL_RUNTIME_API uint32_t rl_avm2_deleteproperty(rl_ctx *c, uint32_t d, uint32_t obj, uint32_t mn, uint32_t rt, uint32_t n);
RL_RUNTIME_API uint32_t rl_avm2_getdescendants(rl_ctx *c, uint32_t d, uint32_t obj, uint32_t mn, uint32_t rt, uint32_t n);
RL_RUNTIME_API uint32_t rl_avm2_setproperty(rl_ctx *c, uint32_t obj, uint32_t mn, uint32_t rt, uint32_t n, uint32_t value);
RL_RUNTIME_API uint32_t rl_avm2_initproperty(rl_ctx *c, uint32_t obj, uint32_t mn, uint32_t rt, uint32_t n, uint32_t value);
RL_RUNTIME_API uint32_t rl_avm2_setsuper(rl_ctx *c, uint32_t obj, uint32_t mn, uint32_t rt, uint32_t n, uint32_t value);
RL_RUNTIME_API uint32_t rl_avm2_callproperty(rl_ctx *c, uint32_t d, uint32_t obj, uint32_t mn, uint32_t rt, uint32_t n, uint32_t args, uint32_t argc);
RL_RUNTIME_API uint32_t rl_avm2_callproplex(rl_ctx *c, uint32_t d, uint32_t obj, uint32_t mn, uint32_t rt, uint32_t n, uint32_t args, uint32_t argc);
RL_RUNTIME_API uint32_t rl_avm2_callsuper(rl_ctx *c, uint32_t d, uint32_t obj, uint32_t mn, uint32_t rt, uint32_t n, uint32_t args, uint32_t argc);
RL_RUNTIME_API uint32_t rl_avm2_constructprop(rl_ctx *c, uint32_t d, uint32_t obj, uint32_t mn, uint32_t rt, uint32_t n, uint32_t args, uint32_t argc);
RL_RUNTIME_API uint32_t rl_avm2_callpropvoid(rl_ctx *c, uint32_t obj, uint32_t mn, uint32_t rt, uint32_t n, uint32_t args, uint32_t argc);
RL_RUNTIME_API uint32_t rl_avm2_callsupervoid(rl_ctx *c, uint32_t obj, uint32_t mn, uint32_t rt, uint32_t n, uint32_t args, uint32_t argc);
RL_RUNTIME_API uint32_t rl_avm2_findpropstrict(rl_ctx *c, uint32_t d, uint32_t mn, uint32_t rt, uint32_t n, uint32_t s0, uint32_t sd);
RL_RUNTIME_API uint32_t rl_avm2_findproperty(rl_ctx *c, uint32_t d, uint32_t mn, uint32_t rt, uint32_t n, uint32_t s0, uint32_t sd);
RL_RUNTIME_API uint32_t rl_avm2_finddef(rl_ctx *c, uint32_t d, uint32_t mn);
RL_RUNTIME_API uint32_t rl_avm2_getlex(rl_ctx *c, uint32_t d, uint32_t mn, uint32_t s0, uint32_t sd);
RL_RUNTIME_API uint32_t rl_avm2_call(rl_ctx *c, uint32_t d, uint32_t function, uint32_t receiver, uint32_t args, uint32_t argc);
RL_RUNTIME_API uint32_t rl_avm2_construct(rl_ctx *c, uint32_t d, uint32_t ctor, uint32_t args, uint32_t argc);
RL_RUNTIME_API uint32_t rl_avm2_constructsuper(rl_ctx *c, uint32_t receiver, uint32_t args, uint32_t argc);
RL_RUNTIME_API uint32_t rl_avm2_callmethod(rl_ctx *c, uint32_t d, uint32_t receiver, uint32_t disp, uint32_t args, uint32_t argc);
RL_RUNTIME_API uint32_t rl_avm2_callstatic(rl_ctx *c, uint32_t d, uint32_t receiver, uint32_t method, uint32_t args, uint32_t argc, uint32_t s0, uint32_t sd);
RL_RUNTIME_API uint32_t rl_avm2_applytype(rl_ctx *c, uint32_t d, uint32_t base, uint32_t args, uint32_t argc);
RL_RUNTIME_API uint32_t rl_avm2_newobject(rl_ctx *c, uint32_t d, uint32_t first, uint32_t count);
RL_RUNTIME_API uint32_t rl_avm2_newarray(rl_ctx *c, uint32_t d, uint32_t first, uint32_t count);
RL_RUNTIME_API uint32_t rl_avm2_newfunction(rl_ctx *c, uint32_t d, uint32_t method, uint32_t s0, uint32_t sd);
RL_RUNTIME_API uint32_t rl_avm2_newclass(rl_ctx *c, uint32_t d, uint32_t base, uint32_t class, uint32_t s0, uint32_t sd);
RL_RUNTIME_API uint32_t rl_avm2_newcatch(rl_ctx *c, uint32_t d, uint32_t exception);
RL_RUNTIME_API uint32_t rl_avm2_newactivation(rl_ctx *c, uint32_t d);
RL_RUNTIME_API uint32_t rl_avm2_pushnamespace(rl_ctx *c, uint32_t d, uint32_t ns);
RL_RUNTIME_API uint32_t rl_avm2_getouterscope(rl_ctx *c, uint32_t d, uint32_t i);
RL_RUNTIME_API uint32_t rl_avm2_getglobalscope(rl_ctx *c, uint32_t d, uint32_t s0, uint32_t sd);
RL_RUNTIME_API uint32_t rl_avm2_getslot(rl_ctx *c, uint32_t d, uint32_t obj, uint32_t i);
RL_RUNTIME_API uint32_t rl_avm2_setslot(rl_ctx *c, uint32_t obj, uint32_t i, uint32_t value);
RL_RUNTIME_API uint32_t rl_avm2_getglobalslot(rl_ctx *c, uint32_t d, uint32_t i, uint32_t s0, uint32_t sd);
RL_RUNTIME_API uint32_t rl_avm2_setglobalslot(rl_ctx *c, uint32_t i, uint32_t value, uint32_t s0, uint32_t sd);
RL_RUNTIME_API uint32_t rl_avm2_hasnext2(rl_ctx *c, uint32_t d, uint32_t objlocal, uint32_t idxlocal);
RL_RUNTIME_API uint32_t rl_avm2_hasnext(rl_ctx *c, uint32_t d, uint32_t obj, uint32_t idx);
RL_RUNTIME_API uint32_t rl_avm2_nextname(rl_ctx *c, uint32_t d, uint32_t obj, uint32_t idx);
RL_RUNTIME_API uint32_t rl_avm2_nextvalue(rl_ctx *c, uint32_t d, uint32_t obj, uint32_t idx);
RL_RUNTIME_API uint32_t rl_avm2_in(rl_ctx *c, uint32_t d, uint32_t name, uint32_t obj);
RL_RUNTIME_API uint32_t rl_avm2_instanceof(rl_ctx *c, uint32_t d, uint32_t value, uint32_t type);
RL_RUNTIME_API uint32_t rl_avm2_istypelate(rl_ctx *c, uint32_t d, uint32_t value, uint32_t class);
RL_RUNTIME_API uint32_t rl_avm2_astypelate(rl_ctx *c, uint32_t d, uint32_t value, uint32_t class);
RL_RUNTIME_API uint32_t rl_avm2_coerce(rl_ctx *c, uint32_t d, uint32_t value, uint32_t mn);
RL_RUNTIME_API uint32_t rl_avm2_astype(rl_ctx *c, uint32_t d, uint32_t value, uint32_t mn);
RL_RUNTIME_API uint32_t rl_avm2_istype(rl_ctx *c, uint32_t d, uint32_t value, uint32_t mn);
RL_RUNTIME_API uint32_t rl_avm2_typeof(rl_ctx *c, uint32_t d, uint32_t value);
RL_RUNTIME_API uint32_t rl_avm2_esc_xelem(rl_ctx *c, uint32_t d, uint32_t value);
RL_RUNTIME_API uint32_t rl_avm2_esc_xattr(rl_ctx *c, uint32_t d, uint32_t value);
RL_RUNTIME_API uint32_t rl_avm2_checkfilter(rl_ctx *c, uint32_t d, uint32_t value);
RL_RUNTIME_API uint32_t rl_avm2_dxns(rl_ctx *c, uint32_t string);
RL_RUNTIME_API uint32_t rl_avm2_dxnslate(rl_ctx *c, uint32_t value);
RL_RUNTIME_API uint32_t rl_avm2_throw(rl_ctx *c, uint32_t value);
RL_RUNTIME_API uint32_t rl_avm2_catch_match(rl_ctx *c, uint32_t handler);
RL_RUNTIME_API uint32_t rl_avm2_take_exception(rl_ctx *c, uint32_t slot);
RL_RUNTIME_API uint32_t rl_avm2_pushstring(rl_ctx *c, uint32_t d, uint32_t string);
RL_RUNTIME_API uint32_t rl_avm2_add(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_subtract(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_multiply(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_divide(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_modulo(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_add_i(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_subtract_i(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_multiply_i(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_bitand(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_bitor(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_bitxor(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_lshift(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_rshift(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_urshift(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_equals(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_strictequals(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_lessthan(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_lessequals(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_greaterthan(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_greaterequals(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_negate(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_increment(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_decrement(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_negate_i(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_increment_i(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_decrement_i(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_bitnot(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_not(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_sxi1(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_sxi8(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_sxi16(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_convert_i(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_coerce_i(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_convert_u(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_coerce_u(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_convert_d(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_coerce_d(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_convert_b(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_coerce_b(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_convert_s(rl_ctx *c, uint32_t d, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_coerce_s(rl_ctx *c, uint32_t d, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_convert_o(rl_ctx *c, uint32_t d, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_pushscope(rl_ctx *c, uint32_t scopeslot, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_pushwith(rl_ctx *c, uint32_t scopeslot, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_inclocal(rl_ctx *c, uint32_t local);
RL_RUNTIME_API uint32_t rl_avm2_declocal(rl_ctx *c, uint32_t local);
RL_RUNTIME_API uint32_t rl_avm2_inclocal_i(rl_ctx *c, uint32_t local);
RL_RUNTIME_API uint32_t rl_avm2_declocal_i(rl_ctx *c, uint32_t local);
RL_RUNTIME_API uint32_t rl_avm2_li8(rl_ctx *c, uint32_t addr);
RL_RUNTIME_API uint32_t rl_avm2_li16(rl_ctx *c, uint32_t addr);
RL_RUNTIME_API uint32_t rl_avm2_li32(rl_ctx *c, uint32_t addr);
RL_RUNTIME_API uint32_t rl_avm2_lf32(rl_ctx *c, uint32_t addr);
RL_RUNTIME_API uint32_t rl_avm2_lf64(rl_ctx *c, uint32_t addr);
RL_RUNTIME_API uint32_t rl_avm2_si8(rl_ctx *c, uint32_t value, uint32_t addr);
RL_RUNTIME_API uint32_t rl_avm2_si16(rl_ctx *c, uint32_t value, uint32_t addr);
RL_RUNTIME_API uint32_t rl_avm2_si32(rl_ctx *c, uint32_t value, uint32_t addr);
RL_RUNTIME_API uint32_t rl_avm2_sf32(rl_ctx *c, uint32_t value, uint32_t addr);
RL_RUNTIME_API uint32_t rl_avm2_sf64(rl_ctx *c, uint32_t value, uint32_t addr);
RL_RUNTIME_API uint32_t rl_avm2_iflt(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_ifle(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_ifgt(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_ifge(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_ifnlt(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_ifnle(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_ifngt(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_ifnge(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_ifeq(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_ifne(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_ifstricteq(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_ifstrictne(rl_ctx *c, uint32_t a, uint32_t b);
RL_RUNTIME_API uint32_t rl_avm2_iftrue(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_iffalse(rl_ctx *c, uint32_t a);
RL_RUNTIME_API uint32_t rl_avm2_lookupswitch(rl_ctx *c, uint32_t index);

#endif
