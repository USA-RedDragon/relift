/**
 * @file spvfix.c
 * @brief See spvfix.h.
 */
#include "spvfix.h"

#include <stdlib.h>
#include <string.h>

/** @brief SPIR-V opcodes, capabilities and values used here (the unified registry's numbers). */
enum {
    SPV_MAGIC = 0x07230203,
    OP_Name = 5,
    OP_EntryPoint = 15,
    OP_ExecutionMode = 16,
    OP_Capability = 17,
    OP_TypeBool = 20,
    OP_TypeInt = 21,
    OP_TypeFloat = 22,
    OP_TypeVector = 23,
    OP_TypeArray = 28,
    OP_TypePointer = 32,
    OP_ConstantFalse = 42,
    OP_Constant = 43,
    OP_Function = 54,
    OP_Variable = 59,
    OP_Load = 61,
    OP_Store = 62,
    OP_AccessChain = 65,
    OP_Decorate = 71,
    OP_CompositeConstruct = 80,
    OP_CompositeExtract = 81,
    OP_ConvertUToF = 112,
    OP_FConvert = 115,
    OP_Bitcast = 124,
    OP_IAdd = 128,
    OP_IMul = 132,
    OP_FMul = 133,
    OP_Select = 169,
    OP_IEqual = 170,
    OP_ULessThan = 176,
    OP_ShiftRightLogical = 194,
    OP_ShiftLeftLogical = 196,
    OP_BitwiseOr = 197,
    OP_BitwiseAnd = 199,
    OP_ControlBarrier = 224,
    OP_TypeImage = 25,
    OP_TypeSampler = 26,
    OP_TypeSampledImage = 27,
    OP_TypeCoop = 4456,
    OP_CoopLoad = 4457,
    OP_CoopStore = 4458,
    CAP_VariablePointersStorageBuffer = 4441,
    CAP_VariablePointers = 4442,
    DEC_BuiltIn = 11,
    DEC_Binding = 33,
    DEC_DescriptorSet = 34,
    BUILTIN_LocalInvocationId = 27,
    MODE_LocalSize = 17,
    SC_Function = 7,
    SC_Workgroup = 4,
    SC_StorageBuffer = 12,
    FP8_E4M3 = 4214,
    MEM_NonPrivatePointer = 0x20,
    USE_A = 0,
    USE_B = 1,
    USE_ACC = 2,
    SPV_1_4 = 0x00010400,
};

/** @brief A growable module under construction. */
typedef struct buf {
    uint32_t *words;
    size_t n, cap;
    bool oom;
} buf;

static void put(buf *b, uint32_t x)
{
    if (b->n == b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 1024;
        uint32_t *nw = realloc(b->words, cap * sizeof *nw);
        if (!nw) {
            b->oom = true;
            return;
        }
        b->words = nw;
        b->cap = cap;
    }
    b->words[b->n++] = x;
}

static void put_all(buf *b, const uint32_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        put(b, p[i]);
}

/** @brief Appends one instruction: opcode, then na operand words. */
static void emit_n(buf *b, uint32_t op, const uint32_t *a, size_t na)
{
    put(b, (uint32_t)((1 + na) << 16) | op);
    put_all(b, a, na);
}

#define EMIT(b, op, ...)                                                                                               \
    do {                                                                                                               \
        const uint32_t a_[] = { __VA_ARGS__ };                                                                         \
        emit_n((b), (op), a_, sizeof a_ / sizeof a_[0]);                                                               \
    } while (0)

/** @brief What one pass over a module learns, indexed by id. */
typedef struct info {
    uint32_t bound;
    /** @brief OpConstant of the 32-bit unsigned type: value, and whether the id is one. */
    uint32_t *lit;
    uint8_t *is_lit;
    /** @brief For a type id that is a pointer, its pointee; the matrix type instruction of a matrix type id. */
    uint32_t *pointee;
    const uint32_t **mat;
    /** @brief Result type of the ops that can yield a matrix. */
    uint32_t *rtype;
    uint32_t u, f, boolean, v3, local, byte;
    bool shape;
} info;

static void info_free(info *s)
{
    free(s->lit);
    free(s->is_lit);
    free(s->pointee);
    free(s->mat);
    free(s->rtype);
}

static bool wellformed(const uint32_t *in, size_t n)
{
    if (!in || n < 5 || in[0] != SPV_MAGIC || in[3] > (1u << 22))
        return false;
    for (size_t i = 5; i < n;) {
        size_t wc = in[i] >> 16;
        if (!wc || wc > n - i)
            return false;
        i += wc;
    }
    return true;
}

/**
 * @brief Collects the module's ids and the 32x1x1 workgroup check. Returns false for a malformed module or when the
 * allocations fail.
 */
static bool scan(const uint32_t *in, size_t n, info *s)
{
    memset(s, 0, sizeof *s);
    if (!wellformed(in, n))
        return false;
    s->bound = in[3];
    s->lit = calloc(s->bound + 1, sizeof *s->lit);
    s->is_lit = calloc(s->bound + 1, 1);
    s->pointee = calloc(s->bound + 1, sizeof *s->pointee);
    s->mat = calloc(s->bound + 1, sizeof *s->mat);
    s->rtype = calloc(s->bound + 1, sizeof *s->rtype);
    if (!s->lit || !s->is_lit || !s->pointee || !s->mat || !s->rtype) {
        info_free(s);
        return false;
    }
    size_t entries = 0;
    for (size_t i = 5; i < n; i += in[i] >> 16) {
        const uint32_t *p = in + i;
        size_t wc = p[0] >> 16;
        uint32_t op = (uint16_t)p[0];
        switch (op) {
        case OP_EntryPoint:
            entries++;
            break;
        case OP_ExecutionMode:
            if (wc == 6 && p[2] == MODE_LocalSize && p[3] == 32 && p[4] == 1 && p[5] == 1)
                s->shape = true;
            break;
        case OP_TypeBool:
            if (wc == 2)
                s->boolean = p[1];
            break;
        case OP_TypeInt:
            if (wc == 4 && p[2] == 32 && !p[3])
                s->u = p[1];
            break;
        case OP_TypeFloat:
            if (wc == 3 && p[2] == 32)
                s->f = p[1];
            if (wc == 4 && p[2] == 8 && p[3] == FP8_E4M3)
                s->byte = p[1];
            break;
        case OP_TypeVector:
            if (wc == 4 && s->u && p[2] == s->u && p[3] == 3)
                s->v3 = p[1];
            break;
        case OP_TypePointer:
            if (wc == 4 && p[1] <= s->bound)
                s->pointee[p[1]] = p[3];
            break;
        case OP_TypeCoop:
            if (wc == 7 && p[1] <= s->bound)
                s->mat[p[1]] = p;
            break;
        case OP_Constant:
            if (wc == 4 && s->u && p[1] == s->u && p[2] <= s->bound) {
                s->lit[p[2]] = p[3];
                s->is_lit[p[2]] = 1;
            }
            break;
        case OP_Decorate:
            if (wc == 4 && p[2] == DEC_BuiltIn && p[3] == BUILTIN_LocalInvocationId)
                s->local = p[1];
            break;
        case OP_Load:
        case OP_CoopLoad:
        case OP_FConvert:
        case OP_CompositeConstruct:
        case OP_CompositeExtract:
            if (wc >= 3 && p[2] <= s->bound)
                s->rtype[p[2]] = p[1];
            break;
        default:
            break;
        }
    }
    s->shape = s->shape && entries == 1;
    return true;
}

/** @brief The literal of a 32-bit constant id, or false. */
static bool lit_of(const info *s, uint32_t id, uint32_t *v)
{
    if (id > s->bound || !s->is_lit[id])
        return false;
    *v = s->lit[id];
    return true;
}

/** @brief Whether type id t is a 16x16 cooperative matrix of component `comp` and use `use`. */
static bool mat16(const info *s, uint32_t t, uint32_t comp, uint32_t use)
{
    if (!t || t > s->bound || !s->mat[t])
        return false;
    const uint32_t *p = s->mat[t];
    uint32_t r, c, u;
    return p[2] == comp && lit_of(s, p[4], &r) && lit_of(s, p[5], &c) && lit_of(s, p[6], &u) && r == 16 && c == 16 &&
           u == use;
}

/** @brief The `use` of matrix type t, or UINT32_MAX when t is not a matrix. */
static uint32_t use_of(const info *s, uint32_t t)
{
    uint32_t u;
    if (!t || t > s->bound || !s->mat[t] || !lit_of(s, s->mat[t][6], &u))
        return UINT32_MAX;
    return u;
}

size_t rl_spv_drop_dead_ssbos(uint32_t *p, size_t n, bool (*missing)(void *, uint32_t, uint32_t), void *ctx)
{
    if (!wellformed(p, n))
        return n;
    bool vp = false;
    for (size_t i = 5; i < n; i += p[i] >> 16)
        if ((uint16_t)p[i] == OP_Capability && (p[i] >> 16) == 2 &&
            (p[i + 1] == CAP_VariablePointers || p[i + 1] == CAP_VariablePointersStorageBuffer))
            vp = true;
    if (!vp)
        return n;
    for (size_t v = 5; v < n;) {
        size_t next = v + (p[v] >> 16);
        if ((uint16_t)p[v] != OP_Variable || next - v != 4 || p[v + 3] != SC_StorageBuffer) {
            v = next;
            continue;
        }
        uint32_t id = p[v + 2], set = UINT32_MAX, binding = UINT32_MAX;
        bool used = false;
        for (size_t i = 5; i < n && !used; i += p[i] >> 16) {
            uint16_t op = (uint16_t)p[i];
            size_t wc = p[i] >> 16;
            if (i == v || op == OP_Name)
                continue;
            if (op == OP_Decorate) {
                if (wc == 4 && p[i + 1] == id) {
                    if (p[i + 2] == DEC_DescriptorSet)
                        set = p[i + 3];
                    if (p[i + 2] == DEC_Binding)
                        binding = p[i + 3];
                }
                continue;
            }
            for (size_t j = 1; j < wc; j++)
                if (p[i + j] == id) {
                    used = true;
                    break;
                }
        }
        if (used || set == UINT32_MAX || binding == UINT32_MAX || (missing && !missing(ctx, set, binding))) {
            v = next;
            continue;
        }
        size_t out = 5;
        for (size_t i = 5; i < n;) {
            size_t wc = p[i] >> 16;
            uint16_t op = (uint16_t)p[i];
            if (i != v && !((op == OP_Name || op == OP_Decorate) && wc >= 2 && p[i + 1] == id)) {
                memmove(p + out, p + i, wc * sizeof *p);
                out += wc;
            }
            if (i == v)
                next = out;
            i += wc;
        }
        n = out;
        v = next;
    }
    return n;
}

/** @brief Whether the type id t is an image, sampler or sampled image type, by a pass over the module. */
static bool opaque_type(const uint32_t *p, size_t n, uint32_t t)
{
    for (size_t i = 5; i < n; i += p[i] >> 16) {
        uint16_t op = (uint16_t)p[i];
        if ((op == OP_TypeImage || op == OP_TypeSampler || op == OP_TypeSampledImage) && (p[i] >> 16) >= 2 &&
            p[i + 1] == t)
            return true;
    }
    return false;
}

/** @brief Whether the Function pointer type t points at an opaque type. */
static bool opaque_pointer(const uint32_t *p, size_t n, uint32_t t)
{
    for (size_t i = 5; i < n; i += p[i] >> 16)
        if ((uint16_t)p[i] == OP_TypePointer && (p[i] >> 16) == 4 && p[i + 1] == t)
            return p[i + 2] == SC_Function && opaque_type(p, n, p[i + 3]);
    return false;
}

size_t rl_spv_drop_opaque_stores(uint32_t *p, size_t n)
{
    if (!wellformed(p, n))
        return n;
    for (size_t v = 5; v < n;) {
        size_t next = v + (p[v] >> 16);
        if ((uint16_t)p[v] != OP_Variable || next - v != 4 || p[v + 3] != SC_Function ||
            !opaque_pointer(p, n, p[v + 1])) {
            v = next;
            continue;
        }
        uint32_t id = p[v + 2];
        bool used = false;
        for (size_t i = 5; i < n && !used; i += p[i] >> 16) {
            uint16_t op = (uint16_t)p[i];
            size_t wc = p[i] >> 16;
            if (i == v || op == OP_Name || op == OP_Decorate)
                continue;
            for (size_t j = 1; j < wc; j++) {
                bool dest = op == OP_Store && j == 1;
                if (p[i + j] == id && !dest) {
                    used = true;
                    break;
                }
            }
        }
        if (used) {
            v = next;
            continue;
        }
        size_t out = 5;
        for (size_t i = 5; i < n;) {
            size_t wc = p[i] >> 16;
            uint16_t op = (uint16_t)p[i];
            bool drop = i == v || ((op == OP_Name || op == OP_Decorate || op == OP_Store) && wc >= 2 && p[i + 1] == id);
            if (!drop) {
                memmove(p + out, p + i, wc * sizeof *p);
                out += wc;
            }
            if (i == v)
                next = out;
            i += wc;
        }
        n = out;
        v = next;
    }
    return n;
}

/** @brief A rewrite in progress: the output, the next free id and the types the new code is made of. */
typedef struct rw {
    buf o;
    const info *s;
    uint32_t next;
    bool bad;
    uint32_t cv[24], cid[24];
    size_t ncv;
    uint32_t b, acc, ptr, scale, vec, a_type, b_type;
    /** @brief Per id: the access chain instruction that defines it (Pad only). */
    const uint32_t **chain;
    /** @brief Per id: the type of ids this pass has seen as matrices (Pad only). */
    uint32_t *seen;
} rw;

static uint32_t val_n(rw *r, uint32_t op, uint32_t type, const uint32_t *a, size_t na)
{
    uint32_t id = r->next++;
    put(&r->o, (uint32_t)((3 + na) << 16) | op);
    put(&r->o, type);
    put(&r->o, id);
    put_all(&r->o, a, na);
    return id;
}

#define VAL(r, op, type, ...)                                                                                          \
    val_n((r), (op), (type), (const uint32_t[]){ __VA_ARGS__ }, sizeof((const uint32_t[]){ __VA_ARGS__ }) / 4)

/** @brief Declares the 32-bit constant x, remembered for c(). */
static void decl_const(rw *r, uint32_t x)
{
    r->cv[r->ncv] = x;
    r->cid[r->ncv++] = VAL(r, OP_Constant, r->s->u, x);
}

/** @brief The id of the constant x declared by decl_const; marks the rewrite bad when there is none. */
static uint32_t c(rw *r, uint32_t x)
{
    for (size_t i = 0; i < r->ncv; i++)
        if (r->cv[i] == x)
            return r->cid[i];
    r->bad = true;
    return 0;
}

static uint32_t plus(rw *r, uint32_t x, uint32_t y)
{
    return VAL(r, OP_IAdd, r->s->u, x, y);
}

static uint32_t mul(rw *r, uint32_t x, uint32_t y)
{
    return VAL(r, OP_IMul, r->s->u, x, y);
}

static uint32_t slot(rw *r, uint32_t array, uint32_t index)
{
    return VAL(r, OP_AccessChain, r->ptr, array, index);
}

static void sync(rw *r)
{
    EMIT(&r->o, OP_ControlBarrier, c(r, 3), c(r, 3), c(r, 24840));
}

/** @brief The invocation's x in its 32-lane workgroup. */
static uint32_t lane(rw *r)
{
    uint32_t v = VAL(r, OP_Load, r->s->v3, r->s->local);
    return VAL(r, OP_CompositeExtract, r->s->u, v, 0);
}

static void ent_copy(rw *r, const uint32_t *p, size_t wc, uint32_t version)
{
    size_t at = r->o.n;
    put_all(&r->o, p, wc);
    if (version >= SPV_1_4 && r->b) {
        r->o.words[at] += 2u << 16;
        put(&r->o, r->b);
        put(&r->o, r->acc);
    }
}

static void rw_free(rw *r)
{
    free(r->o.words);
    free(r->chain);
    free(r->seen);
}

/** @brief Finishes a rewrite: sets the bound and hands the module over, or frees it when anything failed. */
static uint32_t *rw_done(rw *r, size_t *out_n)
{
    if (r->bad || r->o.oom) {
        rw_free(r);
        return NULL;
    }
    r->o.words[3] = r->next;
    free(r->chain);
    free(r->seen);
    *out_n = r->o.n;
    return r->o.words;
}

static bool rw_start(rw *r, const info *s, const uint32_t *in, size_t extra_ids)
{
    memset(r, 0, sizeof *r);
    r->s = s;
    r->next = in[3];
    r->b = r->next++;
    r->acc = r->next++;
    r->ptr = r->next++;
    r->scale = r->next++;
    r->vec = r->next++;
    (void)extra_ids;
    put_all(&r->o, in, 5);
    r->chain = calloc(s->bound + 1, sizeof *r->chain);
    r->seen = calloc(s->bound + 1, sizeof *r->seen);
    return r->chain && r->seen;
}

/** @brief The shared scratch declarations: constants, arrays of `small` and `large` dwords and their variables. */
static void declare_scratch(rw *r, uint32_t small_n, uint32_t large_n, const uint32_t *consts, size_t nconsts)
{
    for (size_t i = 0; i < nconsts; i++)
        decl_const(r, consts[i]);
    uint32_t small = r->next++, large = r->next++, pb = r->next++, pa = r->next++;
    EMIT(&r->o, OP_TypeArray, small, r->s->u, c(r, small_n));
    EMIT(&r->o, OP_TypeArray, large, r->s->u, c(r, large_n));
    EMIT(&r->o, OP_TypePointer, r->ptr, SC_Workgroup, r->s->u);
    EMIT(&r->o, OP_TypePointer, pb, SC_Workgroup, small);
    EMIT(&r->o, OP_TypePointer, pa, SC_Workgroup, large);
    EMIT(&r->o, OP_Variable, pb, r->b, SC_Workgroup);
    EMIT(&r->o, OP_Variable, pa, r->acc, SC_Workgroup);
}

/** @brief Whether the module has what both matrix rewrites need besides their own trigger. */
static bool matrix_ready(const info *s)
{
    return s->shape && s->u && s->f && s->v3 && s->local && s->byte;
}

/** @brief Expands the 16x16 FP8 operand src into the f32 accumulator dst of type `type`. */
static void expand(rw *r, uint32_t type, uint32_t dst, uint32_t src)
{
    const uint32_t shared = MEM_NonPrivatePointer;
    uint32_t u = r->s->u;
    EMIT(&r->o, OP_CoopStore, slot(r, r->b, c(r, 0)), src, c(r, 0), c(r, 4), shared);
    sync(r);
    uint32_t ln = lane(r);
    for (uint32_t base = 0; base < 64; base += 32) {
        uint32_t index = plus(r, ln, c(r, base));
        uint32_t packed = VAL(r, OP_Load, u, slot(r, r->b, index), shared);
        for (uint32_t j = 0; j < 4; j++) {
            uint32_t byte = VAL(r, OP_ShiftRightLogical, u, packed, c(r, 8 * j));
            uint32_t sign = VAL(r, OP_ShiftLeftLogical, u, VAL(r, OP_BitwiseAnd, u, byte, c(r, 128)), c(r, 24));
            uint32_t mag = VAL(r, OP_BitwiseAnd, u, byte, c(r, 127));
            uint32_t normal = plus(r, VAL(r, OP_ShiftLeftLogical, u, mag, c(r, 20)), c(r, 120u << 23));
            uint32_t sub = VAL(r, OP_Bitcast, u, VAL(r, OP_FMul, r->s->f, VAL(r, OP_ConvertUToF, r->s->f, mag), r->scale));
            uint32_t bits = VAL(r, OP_Select, u, VAL(r, OP_ULessThan, r->s->boolean, mag, c(r, 8)), sub, normal);
            bits = VAL(r, OP_Select, u, VAL(r, OP_IEqual, r->s->boolean, mag, c(r, 127)), c(r, 0x7fc00000), bits);
            bits = VAL(r, OP_BitwiseOr, u, bits, sign);
            uint32_t k = plus(r, VAL(r, OP_ShiftLeftLogical, u, index, c(r, 2)), c(r, j));
            EMIT(&r->o, OP_Store, slot(r, r->acc, k), bits, shared);
        }
    }
    sync(r);
    EMIT(&r->o, OP_CoopLoad, type, dst, slot(r, r->acc, c(r, 0)), c(r, 0), c(r, 16), shared);
    sync(r);
}

uint32_t *rl_spv_fix_coop_convert(const uint32_t *in, size_t n, size_t *out_n)
{
    info s;
    if (!scan(in, n, &s))
        return NULL;
    bool need = matrix_ready(&s) && s.boolean;
    bool any = false;
    if (need) {
        for (size_t i = 5; i < n; i += in[i] >> 16) {
            const uint32_t *p = in + i;
            if ((uint16_t)p[0] == OP_FConvert && (p[0] >> 16) == 4 && mat16(&s, p[1], s.f, USE_ACC) && p[3] <= s.bound &&
                (mat16(&s, s.rtype[p[3]], s.byte, USE_A) || mat16(&s, s.rtype[p[3]], s.byte, USE_B)))
                any = true;
        }
    }
    if (!need || !any) {
        info_free(&s);
        return NULL;
    }
    rw r;
    if (!rw_start(&r, &s, in, 0)) {
        rw_free(&r);
        info_free(&s);
        return NULL;
    }
    bool inserted = false;
    for (size_t i = 5; i < n; i += in[i] >> 16) {
        const uint32_t *p = in + i;
        size_t wc = p[0] >> 16;
        uint32_t op = (uint16_t)p[0];
        if (op == OP_Function && !inserted) {
            static const uint32_t consts[] = { 0, 1, 2, 3, 4, 8, 16, 20, 24, 32, 64, 127, 128, 256, 24840, 120u << 23,
                                               0x7fc00000 };
            declare_scratch(&r, 64, 256, consts, sizeof consts / sizeof consts[0]);
            EMIT(&r.o, OP_Constant, s.f, r.scale, 0x3b000000);
            inserted = true;
        }
        if (op == OP_FConvert && wc == 4 && mat16(&s, p[1], s.f, USE_ACC) && p[3] <= s.bound &&
            (mat16(&s, s.rtype[p[3]], s.byte, USE_A) || mat16(&s, s.rtype[p[3]], s.byte, USE_B))) {
            expand(&r, p[1], p[2], p[3]);
            continue;
        }
        if (op == OP_EntryPoint)
            ent_copy(&r, p, wc, in[1]);
        else
            put_all(&r.o, p, wc);
    }
    info_free(&s);
    return rw_done(&r, out_n);
}

/** @brief Whether type id t is a 16x16 FP8 E4M3 operand matrix (use A or B). */
static bool operand16(const info *s, uint32_t t)
{
    return mat16(s, t, s->byte, USE_A) || mat16(s, t, s->byte, USE_B);
}

/**
 * @brief Moves the 16x16 operand tile between its memory and a K 32 operand through workgroup memory: the original
 * footprint is read or written, the pad is zero. `load` is an OpCooperativeMatrixLoadKHR, else a store. Marks the
 * rewrite bad when the pointer is not an access chain to 32-bit words.
 */
static void transfer(rw *r, const uint32_t *p, bool load)
{
    const info *s = r->s;
    uint32_t u = s->u, np = MEM_NonPrivatePointer;
    uint32_t type = load ? p[1] : r->seen[p[2]];
    uint32_t layout = p[load ? 4 : 3], stride = p[load ? 5 : 4], layout_v = 0;
    uint32_t ptr_id = p[load ? 3 : 1];
    const uint32_t *address = ptr_id <= s->bound ? r->chain[ptr_id] : NULL;
    size_t wc = p[0] >> 16;
    if (!address || !lit_of(s, layout, &layout_v) || s->pointee[address[1]] != u) {
        r->bad = true;
        return;
    }
    bool a_op = type == r->a_type;
    bool inner = a_op == (layout_v == 0);
    uint32_t pitch = c(r, inner ? 8 : 4);
    if (!load) {
        EMIT(&r->o, OP_CoopStore, slot(r, r->b, c(r, 0)), p[2], layout, pitch, np);
        sync(r);
    }
    uint32_t id = lane(r);
    size_t awc = address[0] >> 16;
    for (uint32_t offset = 0; offset < 64; offset += 32) {
        uint32_t i = plus(r, id, c(r, offset));
        uint32_t row = VAL(r, OP_ShiftRightLogical, u, i, c(r, 2));
        uint32_t col = VAL(r, OP_BitwiseAnd, u, i, c(r, 3));
        uint32_t k = plus(r, mul(r, row, pitch), col);
        uint32_t delta = plus(r, mul(r, row, stride), col);
        uint32_t dest;
        if (awc == 6)
            dest = VAL(r, OP_AccessChain, address[1], address[3], address[4], plus(r, address[5], delta));
        else if (awc == 5)
            dest = VAL(r, OP_AccessChain, address[1], address[3], plus(r, address[4], delta));
        else {
            r->bad = true;
            return;
        }
        if (load) {
            EMIT(&r->o, OP_Store, slot(r, r->b, k), VAL(r, OP_Load, u, dest), np);
            EMIT(&r->o, OP_Store, slot(r, r->b, plus(r, k, c(r, inner ? 4 : 64))), c(r, 0), np);
        } else {
            uint32_t bits = VAL(r, OP_Load, u, slot(r, r->b, k), np);
            if (wc > 5 && !load)
                EMIT(&r->o, OP_Store, dest, bits, p[5]);
            else
                EMIT(&r->o, OP_Store, dest, bits);
        }
    }
    sync(r);
    if (load) {
        EMIT(&r->o, OP_CoopLoad, type, p[2], slot(r, r->b, c(r, 0)), layout, pitch, np);
        sync(r);
    }
}

/** @brief Converts the f32 accumulator p[3] into the operand p[2] of type p[1]: spill, pack four bytes, reload. */
static void pack(rw *r, const uint32_t *p)
{
    const info *s = r->s;
    uint32_t u = s->u, np = MEM_NonPrivatePointer;
    uint32_t layout = c(r, p[1] == r->a_type ? 0 : 1);
    EMIT(&r->o, OP_CoopStore, slot(r, r->acc, c(r, 0)), p[3], layout, c(r, 16), np);
    sync(r);
    uint32_t id = lane(r);
    for (uint32_t offset = 0; offset < 64; offset += 32) {
        uint32_t i = plus(r, id, c(r, offset)), base = mul(r, i, c(r, 4));
        uint32_t comp[4];
        for (uint32_t j = 0; j < 4; j++) {
            uint32_t bits = VAL(r, OP_Load, u, slot(r, r->acc, plus(r, base, c(r, j))), np);
            comp[j] = VAL(r, OP_FConvert, s->byte, VAL(r, OP_Bitcast, s->f, bits));
        }
        uint32_t packed = VAL(r, OP_Bitcast, u, VAL(r, OP_CompositeConstruct, r->vec, comp[0], comp[1], comp[2], comp[3]));
        uint32_t k = plus(r, i, mul(r, VAL(r, OP_ShiftRightLogical, u, i, c(r, 2)), c(r, 4)));
        EMIT(&r->o, OP_Store, slot(r, r->b, k), packed, np);
        EMIT(&r->o, OP_Store, slot(r, r->b, plus(r, k, c(r, 4))), c(r, 0), np);
    }
    sync(r);
    EMIT(&r->o, OP_CoopLoad, p[1], p[2], slot(r, r->b, c(r, 0)), layout, c(r, 8), np);
    sync(r);
}

uint32_t *rl_spv_pad_e4m3_k(const uint32_t *in, size_t n, uint32_t k, size_t *out_n)
{
    if (k != 32)
        return NULL;
    info s;
    if (!scan(in, n, &s))
        return NULL;
    bool any = false;
    if (matrix_ready(&s))
        for (uint32_t t = 1; t <= s.bound; t++)
            any = any || operand16(&s, t);
    rw r;
    if (!any || !rw_start(&r, &s, in, 0)) {
        if (any)
            rw_free(&r);
        info_free(&s);
        return NULL;
    }
    bool declared = false;
    for (size_t i = 5; i < n; i += in[i] >> 16) {
        const uint32_t *p = in + i;
        size_t wc = p[0] >> 16;
        uint32_t op = (uint16_t)p[0];
        if (op == OP_Function && !declared) {
            static const uint32_t consts[] = { 0, 1, 2, 3, 4, 8, 16, 32, 64, 128, 256, 24840 };
            declare_scratch(&r, 128, 256, consts, sizeof consts / sizeof consts[0]);
            EMIT(&r.o, OP_TypeVector, r.vec, s.byte, 4);
            declared = true;
        }
        if (op == OP_AccessChain && wc >= 4 && p[2] <= s.bound)
            r.chain[p[2]] = p;
        if ((op == OP_CompositeExtract || op == OP_FConvert || op == OP_CoopLoad || op == OP_CompositeConstruct) &&
            wc >= 3 && p[2] <= s.bound)
            r.seen[p[2]] = p[1];
        if (op == OP_TypeCoop && wc == 7 && operand16(&s, p[1])) {
            bool a = use_of(&s, p[1]) == USE_A;
            uint32_t kc = VAL(&r, OP_Constant, s.u, 32);
            EMIT(&r.o, op, p[1], p[2], p[3], a ? p[4] : kc, a ? kc : p[5], p[6]);
            (a ? &r.a_type : &r.b_type)[0] = p[1];
            continue;
        }
        if (op == OP_CoopLoad && wc >= 6 && operand16(&s, p[1])) {
            transfer(&r, p, true);
            continue;
        }
        if (op == OP_CoopStore && wc >= 5 && p[2] <= s.bound && operand16(&s, r.seen[p[2]])) {
            transfer(&r, p, false);
            continue;
        }
        if (op == OP_FConvert && wc == 4 && operand16(&s, p[1])) {
            pack(&r, p);
            continue;
        }
        if (op == OP_EntryPoint)
            ent_copy(&r, p, wc, in[1]);
        else
            put_all(&r.o, p, wc);
    }
    info_free(&s);
    return rw_done(&r, out_n);
}

uint32_t *rl_spvfix_apply(const uint32_t *in, size_t n, const rl_spvfix_policy *pol, size_t *out_n)
{
    uint32_t *own = NULL;
    const uint32_t *cur = in;
    size_t cn = n;
    if (!pol)
        return NULL;
    if (pol->strip_dead_ssbos) {
        uint32_t *copy = malloc(n * sizeof *copy);
        if (copy) {
            memcpy(copy, in, n * sizeof *copy);
            size_t m = rl_spv_drop_dead_ssbos(copy, n, pol->missing, pol->ctx);
            if (m < n) {
                own = copy;
                cur = copy;
                cn = m;
            } else {
                free(copy);
            }
        }
    }
    if (pol->drop_opaque_stores) {
        uint32_t *copy = malloc(cn * sizeof *copy);
        if (copy) {
            memcpy(copy, cur, cn * sizeof *copy);
            size_t m = rl_spv_drop_opaque_stores(copy, cn);
            if (m < cn) {
                free(own);
                own = copy;
                cur = copy;
                cn = m;
            } else {
                free(copy);
            }
        }
    }
    if (pol->fix_coop_convert) {
        size_t m = 0;
        uint32_t *t = rl_spv_fix_coop_convert(cur, cn, &m);
        if (t) {
            free(own);
            own = t;
            cur = t;
            cn = m;
        }
    }
    if (pol->e4m3_k == 32) {
        size_t m = 0;
        uint32_t *t = rl_spv_pad_e4m3_k(cur, cn, 32, &m);
        if (t) {
            free(own);
            own = t;
            cur = t;
            cn = m;
        }
    }
    if (own)
        *out_n = cn;
    return own;
}

uint32_t rl_spvfix_e4m3_k(const rl_spvfix_shape *shapes, size_t n)
{
    uint32_t best = 0;
    for (size_t i = 0; shapes && i < n; i++) {
        const rl_spvfix_shape *h = &shapes[i];
        if (h->scope != RL_SPVFIX_SUBGROUP || h->a != RL_SPVFIX_E4M3 || h->b != RL_SPVFIX_E4M3 ||
            h->c != RL_SPVFIX_F32 || h->result != RL_SPVFIX_F32 || h->m != 16 || h->n != 16)
            continue;
        if (h->k == 16)
            return 0;
        if (h->k > 16 && (!best || h->k < best))
            best = h->k;
    }
    return best;
}
