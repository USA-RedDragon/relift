#include "nvn_memory.h"
/**
 * @file nvn_module.c
 * @brief Shader modules of translated programs (see nvn_module.h).
 */
#include "nvn_module.h"
#include "nvn_async.h"
#include "nvn_pipe.h"
#include "nvn_priv.h"
#include "spirvval.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

/** @brief What patch_spirv learns of one id: its decorations and, plus one, its storage class. */
typedef struct spv_var {
    uint8_t component;
    bool f32, vec4, vec4_ptr, one, unit_position, interpolated;
    uint32_t set, binding, location, storage, builtin;
    bool has_set, has_binding, has_location, has_builtin, flat, word, word_ptr, packed, vec4_var;
} spv_var;

uint32_t nvn_spirv_writes(const uint32_t *w, size_t n)
{
    if (n < 5 || w[0] != 0x07230203)
        return 0;
    uint32_t bound = w[3];
    uint32_t *cls = calloc(bound, sizeof *cls), *type = calloc(bound, sizeof *type), *root = calloc(bound, sizeof *root);
    uint8_t *set3 = calloc(bound, 1), *bind2 = calloc(bound, 1);
    bool oom = !cls || !type || !root || !set3 || !bind2;
    uint32_t bits = oom ? NVN_WRITE_STORE : 0;
    for (size_t i = 5; !oom && i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n)
            break;
        if (op == 32 && len >= 4 && w[i + 1] < bound) {
            cls[w[i + 1]] = w[i + 2] + 1u;
        } else if (op == 71 && len >= 4 && w[i + 1] < bound) {
            if (w[i + 2] == 34 && w[i + 3] == NVN_MESH_BUFFER_SET)
                set3[w[i + 1]] = 1;
            else if (w[i + 2] == 33 && w[i + 3] == NVN_MESH_BUFFER_BINDING)
                bind2[w[i + 1]] = 1;
        } else if (op >= 54 && (op < 71 || op > 75) && op != 332 && op != 5632 && op != 5633 && len >= 3 &&
                   w[i + 1] < bound && w[i + 2] < bound && cls[w[i + 1]]) {
            uint32_t id = w[i + 2];
            type[id] = w[i + 1];
            root[id] = (op == 65 || op == 66 || op == 67 || op == 70 || op == 83 || op == 124) && len >= 4 &&
                               w[i + 3] < bound && root[w[i + 3]]
                           ? root[w[i + 3]]
                           : id;
        }
        uint32_t ptr = 0;
        if ((op == 62 || op == 63 || op == 64 || op == 228) && len >= 2)
            ptr = w[i + 1];
        else if (((op >= 229 && op <= 242) || op == 5614 || op == 5615 || op == 6035) && len >= 4)
            ptr = w[i + 3];
        if (ptr && ptr < bound && type[ptr] && type[ptr] < bound) {
            uint32_t c = cls[type[ptr]] - 1u, r = root[ptr];
            bool mesh = r && r < bound && set3[r] && bind2[r];
            if ((c == 5349 || c == 12 || c == 2) && !mesh)
                bits |= (op >= 228 && op <= 242) || op == 5614 || op == 5615 || op == 6035 ? NVN_WRITE_ATOMIC
                                                                                          : NVN_WRITE_STORE;
        }
        i += len;
    }
    free(cls);
    free(type);
    free(root);
    free(set3);
    free(bind2);
    return bits;
}

bool nvn_spirv_stores(const uint32_t *w, size_t n) { return nvn_spirv_writes(w, n) != 0; }

/** The interface gives each native XFB stride, not the trailing padding.
 * Prove an upper bound for ordinary scalar/vector outputs. Unsupported layouts
 * (including interface blocks with member offsets) keep the full stride. */
static void xfb_extent(nvn_module *m, const uint32_t *w, size_t n)
{
    uint32_t bound = w[3], end[4] = { 0 };
    struct field { uint32_t width, buffer, stride, offset; bool placed; } *v = calloc(bound, sizeof *v);
    if (!v)
        return;
    for (size_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n || op == 73 || (op == 72 && len >= 4 && w[i + 3] == 35))
            goto out;
        if (len >= 3 && w[i + 1] < bound) {
            struct field *x = &v[w[i + 1]];
            if (op == 71 && len == 4) { /* OpDecorate Offset, XfbBuffer, XfbStride */
                if (w[i + 2] == 35)
                    x->offset = w[i + 3], x->placed = true;
                if (w[i + 2] == 36)
                    x->buffer = w[i + 3];
                if (w[i + 2] == 37)
                    x->stride = w[i + 3];
            } else if ((op == 21 || op == 22) && w[i + 2] == 32) {
                x->width = 4;
            } else if (op == 23 && len == 4 && w[i + 2] < bound && w[i + 3] <= 4) {
                x->width = v[w[i + 2]].width * w[i + 3];
            } else if (op == 32 && len == 4 && w[i + 3] < bound) {
                x->width = v[w[i + 3]].width;
            } else if (op == 59 && len >= 4 && w[i + 3] == 3 && w[i + 2] < bound) {
                struct field *o = &v[w[i + 2]];
                if (o->placed) {
                    uint32_t b = o->buffer;
                    if (b >= 4 || !x->width || o->stride != m->xfb_stride[b] || o->offset >= o->stride ||
                        x->width > o->stride - o->offset)
                        goto out;
                    if (end[b] < o->offset + x->width)
                        end[b] = o->offset + x->width;
                }
            }
        }
        i += len;
    }
    memcpy(m->xfb_end, end, sizeof end);
out:
    free(v);
}

/** Graphics ranges may be absent or padded to 16 bytes. Prove a tighter bound for a
 * uniform address loaded from the first two words of c[1], with no arithmetic
 * and zero-offset structure members. Never infer execution from the bound.
 * Unrecognized stores, copies and atomics retain the write-anywhere path. */
static bool c1_word_stores(const uint32_t *w, size_t n, const spv_var *vars)
{
    struct info {
        uint32_t pointee, storage;
        bool first, word, zero, uniform, loaded, address, physical, output;
    } *v = calloc(w[3], sizeof *v);
    if (!v)
        return false;
    bool found = false;
    for (size_t i = 5; i < n;) {
        const uint32_t *p = w + i;
        uint32_t op = p[0] & 65535, len = p[0] >> 16;
        if (!len || len > n - i || op == 63 || op == 64 || (op >= 227 && op <= 242) || op == 318 || op == 319 ||
            op == 5614 || op == 5615 || op == 6035)
            goto unknown;
        i += len;
        if (len < 3 || p[1] >= w[3]) {
            if (op == 62)
                goto unknown;
            continue;
        }
        struct info *type = &v[p[1]];
        if (op == 72 && len == 5 && !p[2] && p[3] == 35 && !p[4]) /* Offset 0 on member zero */
            type->first = true;
        if ((op == 21 || op == 22) && p[2] == 32)
            type->word = true;
        if (op == 32 && len == 4 && p[3] < w[3]) {
            type->pointee = p[3];
            type->storage = p[2];
        }
        if (op == 62) { /* OpStore */
            if (type->output)
                continue;
            if (!type->physical || !v[type->pointee].word)
                goto unknown;
            found = true;
        }
        if (len < 4 || p[2] >= w[3] || p[3] >= w[3])
            continue;
        struct info *dst = &v[p[2]], *src = &v[p[3]];
        if (op == 43 && len == 4 && type->word && !p[3])
            dst->zero = true;
        if (op == 59) { /* OpVariable */
            const spv_var *x = &vars[p[2]];
            dst->uniform = p[3] == 2 && x->has_set && x->set == 1 && x->has_binding && x->binding == 1;
            dst->output = p[3] == 3;
            dst->pointee = type->pointee;
        }
        if (op == 65 || op == 66) { /* OpAccessChain */
            dst->output = src->output;
            if (len == 5 && p[4] < w[3] && v[p[4]].zero && v[src->pointee].first) {
                dst->uniform = src->uniform;
                dst->physical = src->physical;
                dst->pointee = type->pointee;
            }
        }
        if (op == 61 && src->uniform)
            dst->loaded = true;
        if (op == 79 && len == 7 && src->loaded && p[3] == p[4] && !p[5] && p[6] == 1)
            dst->address = true;
        if (op == 124 && src->address && type->storage == 5349) {
            dst->physical = true;
            dst->pointee = type->pointee;
        }
    }
    free(v);
    return found;
unknown:
    free(v);
    return false;
}

/** @brief Reads which banks, inputs and sets words (n of them) uses, and moves its bindings for stage. */
static bool patch_spirv(uint32_t *w, size_t n, int stage, nvn_module *m)
{
    if (n < 5 || w[0] != 0x07230203)
        return false;
    uint32_t bound = w[3];
    spv_var *v = calloc(bound, sizeof *v);
    if (!v)
        return false;
    uint32_t blocks = 0, stores = 0;
    uint32_t entry = 0, function = 0, labels = 0, position = 0;
    bool initialized = false, affine = true, varying = false;
    uint32_t frag_coord = 0;
    m->span_depth_unused = stage == 1;
    for (size_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n) {
            m->span_depth_unused = false;
            break;
        }
        if (stage == 0 || stage == 1) {
            const uint32_t *p = w + i;
            if (m->span_depth_unused) {
                if (op == 71 && len == 4 && p[2] == 11 && p[3] == 15) {
                    m->span_depth_unused = !frag_coord;
                    frag_coord = p[1];
                }
                if ((op == 71 && len == 4 && p[2] == 11 && p[3] == 22) ||
                    (op == 72 && len == 5 && p[3] == 11 && (p[4] == 15 || p[4] == 22)) ||
                    (op == 16 && len >= 3 && p[2] == 12) || op == 74 || op == 75)
                    m->span_depth_unused = false;
                if (function && frag_coord)
                    for (uint32_t j = 1; j < len; ++j)
                        if (p[j] == frag_coord) {
                            uint32_t channel = (op == 65 || op == 66) && len == 5 && j == 3 && p[4] < bound
                                                   ? v[p[4]].component : 0;
                            m->span_depth_unused &= channel == 1 || channel == 2 || channel == 4;
                            m->span_frag_w |= channel == 4;
                        }
            }
            if (op == 15 && len >= 4)
                entry = p[2];
            if (op == 54 && len >= 3) {
                function = p[2];
                labels = 0;
            }
            if (op == 248)
                labels++;
            if (op == 22 && len == 3 && p[1] < bound && p[2] == 32)
                v[p[1]].f32 = true;
            if (op == 23 && len == 4 && p[1] < bound && p[2] < bound && p[3] == 4)
                v[p[1]].vec4 = v[p[2]].f32;
            if (op == 32 && len == 4 && p[1] < bound && p[3] < bound)
                v[p[1]].vec4_ptr = v[p[3]].vec4;
            if (op == 43 && len == 4 && p[2] < bound && p[3] == 0x3f800000)
                v[p[2]].one = true;
            if (op == 44 && len == 7 && p[1] < bound && p[2] < bound && p[5] < bound && p[6] < bound)
                v[p[2]].unit_position = v[p[1]].vec4 && v[p[5]].component == 1 && v[p[6]].one;
            if (op == 71 && len >= 3 && p[1] < bound && ((p[2] >= 13 && p[2] <= 17) || p[2] == 31))
                v[p[1]].interpolated = true;
            if (op == 59 && len >= 4 && p[1] < bound && p[2] < bound && p[3] == (stage ? 1u : 3u)) {
                const spv_var *x = &v[p[2]];
                if (x->has_location && !x->location && v[p[1]].vec4_ptr && !x->interpolated)
                    varying = true;
                else if (stage == 1 && !(x->has_builtin && (x->builtin == 15 || x->builtin == 17)))
                    affine = false;
                else if (stage == 0 && x->has_builtin && x->builtin == 0 && v[p[1]].vec4_ptr)
                    position = p[2];
                else if (stage == 0 && !x->has_location && !(x->has_builtin && x->builtin == 1))
                    affine = false;
            }
            if (position && op == 62 && len >= 3 && p[1] == position) {
                affine &= p[2] < bound && v[p[2]].unit_position;
                initialized |= function == entry && labels == 1;
            }
            if (position && (op == 65 || op == 66) && len >= 4 && p[3] == position)
                affine &= len == 5 && p[4] < bound && v[p[4]].component && v[p[4]].component <= 2;
            if (position && (op == 57 || op == 63 || op == 64 || op == 67 || op == 70 || op == 83 || op == 124 ||
                             op == 169 || op == 245))
                for (uint32_t j = 1; j < len; ++j)
                    affine &= p[j] != position;
        }
        /* Range records are normally only bounds. A single basic block and
         * one physical scalar store let a one-word record prove coverage. */
        if (m->store_ranged) {
            if (op == 248) /* OpLabel */
                blocks++;
            if (len >= 3 && w[i + 1] < bound) {
                spv_var *x = &v[w[i + 1]];
                if ((op == 21 || op == 22) && w[i + 2] == 32)
                    x->word = true;
                if (op == 32 && len == 4 && w[i + 2] == 5349 && w[i + 3] < bound)
                    x->word_ptr = v[w[i + 3]].word;
                if ((op == 65 || op == 66 || op == 67 || op == 124) && w[i + 2] < bound)
                    v[w[i + 2]].word_ptr = x->word_ptr;
                if (op == 62 && x->word_ptr)
                    stores++;
            }
        }
        /* OpExecutionMode Invocations: pipeline statistics count every instance of a native GS. */
        if (stage == 0 && op == 17 && len == 2 && (w[i + 1] == 32 || w[i + 1] == 33))
            m->span_incompatible = true;
        if (stage == 2 && op == 16 && len == 4 && w[i + 2] == 0)
            m->gs_invocations = w[i + 3];
        if (stage == 1 && op == 16 && len == 3 && w[i + 2] == 5366)
            m->interlock_native = true;
        if (op == 71 && len >= 4 && w[i + 1] < bound) {
            spv_var *x = &v[w[i + 1]];
            if (w[i + 2] == 34)
                x->set = w[i + 3], x->has_set = true;
            else if (w[i + 2] == 33)
                x->binding = w[i + 3], x->has_binding = true;
            else if (w[i + 2] == 30)
                x->location = w[i + 3], x->has_location = true;
            else if (w[i + 2] == 11)
                x->builtin = w[i + 3], x->has_builtin = true;
            else if (w[i + 2] == 31)
                x->packed = true;
            else if (w[i + 2] == 1 && w[i + 3] == ALPHA_FUNC_SPEC)
                m->alpha_test = true;
            else if (w[i + 2] == 1 && w[i + 3] == A2C_SPEC)
                m->a2c = true;
            else if (w[i + 2] == 1 && w[i + 3] == PIXLD_COUNT_SPEC)
                m->pixld_count = true;
            else if (w[i + 2] == 1 && w[i + 3] == Y_DIRECTION_SPEC)
                m->y_direction = true;
            else if (stage == 0 && w[i + 2] == 1 && w[i + 3] >= VERTEX_PULL_SPEC && w[i + 3] < VERTEX_PULL_SPEC + 32)
                m->vertex_pulls |= 1u << (w[i + 3] - VERTEX_PULL_SPEC);
        } else if (op == 71 && len == 3 && w[i + 1] < bound && w[i + 2] == 14) {
            v[w[i + 1]].flat = true;
        } else if (op == 43 && len == 4 && w[i + 2] < bound && w[i + 3] < 4) {
            v[w[i + 2]].component = (uint8_t)(w[i + 3] + 1);
        } else if (op == 59 && len >= 4 && w[i + 2] < bound) {
            v[w[i + 2]].storage = w[i + 3] + 1u;
            v[w[i + 2]].vec4_var = w[i + 1] < bound && v[w[i + 1]].vec4_ptr;
            m->fixed_push |= w[i + 3] == 9;
        }
        i += len;
    }
    for (size_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n)
            break;
        if (stage == 1 && (op == 61 || op == 65 || op == 66 || op == 67 || op == 83) &&
            len >= 4 && w[i + 3] < bound) {
            const spv_var *base = &v[w[i + 3]];
            if (base->has_builtin && base->builtin == 15 && base->storage == 2) {
                uint32_t c = (op == 65 || op == 66) && len == 5 && w[i + 4] < bound ? v[w[i + 4]].component : 0;
                const uint32_t *p = w + i;
                bool dither = m->a2c && (c == 1 || c == 2) && i + 18 <= n && p[5] == (4u << 16 | 61u) &&
                              p[8] == p[2] && p[9] == (4u << 16 | 109u) && p[12] == p[7] &&
                              p[13] == (5u << 16 | 199u) && p[16] == p[11] && p[17] < bound && v[p[17]].component == 2;
                m->reads_frag_coord |= c < 3 && !dither;
            }
        }
        if (op == 71 && len >= 4 && w[i + 2] == 33 && w[i + 1] < bound) {
            spv_var *x = &v[w[i + 1]];
            if (x->set == 0) {
                m->user |= 1u << (x->binding & 31);
                w[i + 3] = USER_BINDINGS * (uint32_t)stage + x->binding;
            } else if (x->set == 1 && x->binding == NVN_SLOT_BINDING_BASE && stage != (int)NVN_STAGE_COMPUTE) {
                m->slot_array = true;
                w[i + 3] = nvn_slot_binding((uint32_t)stage);
            } else if (x->set == 1 && stage == (int)NVN_STAGE_COMPUTE && x->binding == NVN_COMPUTE_BASE_TABLE_BINDING) {
                m->cbase_table = true;
            } else if (x->set == 1 && stage == (int)NVN_STAGE_COMPUTE && x->binding >= NVN_COMPUTE_BASE_BINDING &&
                       x->binding < NVN_COMPUTE_BASE_BINDING + NVN_COMPUTE_BASE_BYTES / 8) {
                uint16_t off = (uint16_t)(8 * (x->binding - NVN_COMPUTE_BASE_BINDING));
                uint32_t j = 0;
                while (j < m->ncbase && m->cbase[j] != off)
                    j++;
                if (j == m->ncbase && j < NVN_STORAGE_SLOTS)
                    m->cbase[m->ncbase++] = off;
                if (j < NVN_STORAGE_SLOTS)
                    w[i + 3] = NVN_SLOT_BINDING_BASE + j;
                else
                    m->other_sets = true;
            } else if (x->set == 1) {
                m->driver |= 1u << (x->binding & 31);
                w[i + 3] = DRIVER_BINDINGS * (uint32_t)stage + x->binding;
            } else if (x->set == 2) {
                if (x->binding < 32)
                    m->texture_bindings |= 1u << x->binding;
                else
                    m->images = true;
            } else if (x->set == NVN_POOL_SET && (x->binding == NVN_POOL_ARRAY_BINDING || x->binding == NVN_POOL_TABLE_BINDING)) {
                /* without the pool table the layouts have no set for it */
                m->pools = true;
                if (!nvn_pools_layout())
                    m->other_sets = true;
            } else if (x->set == NVN_MESH_BUFFER_SET && x->binding == NVN_MESH_BUFFER_BINDING) {
                m->mesh_buffer = true;
            } else if (x->set == NVN_TRACE_SET && x->binding == NVN_TRACE_BINDING) {
                if (stage == NVN_STAGE_TASK || stage == NVN_STAGE_MESH) {
                    nvn_mesh_info mesh;
                    if (!m->trace_words || !nvn_mesh_info_of(m->recs, m->nrecs, &mesh) || !mesh.native ||
                        mesh.stage != (uint32_t)stage)
                        m->other_sets = true;
                } else if (stage != (int)NVN_STAGE_COMPUTE && stage != (int)NVN_STAGE_VERTEX && stage != 1 &&
                           !(stage >= 2 && stage <= 4 && m->trace_words)) {
                    m->other_sets = true;
                }
            } else {
                m->other_sets = true;
            }
        }
        i += len;
    }
    m->affine_span = affine && varying && (stage == 1 || initialized);
    m->store_word = blocks == 1 && stores == 1;
    m->store_c1_word = stage != (int)NVN_STAGE_COMPUTE && m->global_store && c1_word_stores(w, n, v);
    uint32_t writes = nvn_spirv_writes(w, n);
    m->stores_guest = writes != 0;
    m->atomics_guest = writes & NVN_WRITE_ATOMIC;
    m->plain_stores_guest = writes & NVN_WRITE_STORE;
    for (uint32_t id = 0; id < bound; id++) {
        if (stage == 1 && v[id].storage == 2 && (!v[id].has_builtin || v[id].builtin != 17))
            m->span_incompatible = true;
        bool plain_vec4 = v[id].has_location && v[id].vec4_var && !v[id].packed && v[id].location < 32;
        if (stage == 1 && v[id].storage == 2 && !(v[id].has_builtin && (v[id].builtin == 15 || v[id].builtin == 17))) {
            if (plain_vec4 && v[id].flat && v[id].location < NVN_SPAN_FLAT_LOCATIONS)
                m->span_flat |= 1u << v[id].location;
            else
                m->span_flat_refused = true;
        }
        if (stage == 0 && v[id].storage == 4 && plain_vec4)
            m->vec4_outputs |= 1u << v[id].location;
        if (stage == 0 && v[id].storage == 4 && v[id].has_builtin &&
            (v[id].builtin == 3 || v[id].builtin == 4 || v[id].builtin == 9 || v[id].builtin == 10))
            m->span_incompatible = true;
        if (v[id].storage == 2 && v[id].has_location && v[id].location < 32)
            m->inputs |= 1u << v[id].location;
        if (v[id].storage == 4 && v[id].has_location && v[id].location < 32)
            m->outputs |= 1u << v[id].location;
        if (v[id].storage == 4 && v[id].has_builtin) {
            m->writes_layer |= v[id].builtin == 9;
            m->writes_viewport |= v[id].builtin == 10;
        }
        if (v[id].storage == 2 && v[id].has_location && v[id].flat)
            m->flat_inputs = true;
        if (v[id].storage == 2 && v[id].has_builtin && v[id].builtin == 7)
            m->reads_primitive_id = true;
    }
    free(v);
    return true;
}

uint32_t *nvn_spirv_demote_inputs(const uint32_t *w, size_t n, uint32_t mask, size_t *out_n)
{
    uint32_t bound = w[3];
    uint32_t *loc = calloc(bound, sizeof *loc), *pointee = calloc(bound, sizeof *pointee);
    uint32_t *tcomp = calloc(bound, sizeof *tcomp), *tcount = calloc(bound, sizeof *tcount);
    uint8_t *tfloat = calloc(bound, 1);
    uint8_t *hasloc = calloc(bound, 1), *demote = calloc(bound, 1);
    uint8_t *chained = calloc(bound, 1), *privtype = calloc(bound, 1);
    uint32_t *privof = calloc(bound, sizeof *privof);
    uint32_t *o = malloc((n + 16 * 32 + 16 + 4 * (size_t)bound) * sizeof *o);
    if (!loc || !pointee || !tcomp || !tcount || !tfloat || !hasloc || !demote || !chained || !privtype || !privof ||
        !o) {
        free(chained);
        free(privtype);
        free(privof);
        free(tcomp);
        free(tcount);
        free(tfloat);
        free(loc);
        free(pointee);
        free(hasloc);
        free(demote);
        free(o);
        return NULL;
    }
    for (size_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n)
            break;
        if (op == 71 && len >= 4 && w[i + 2] == 30 && w[i + 1] < bound)
            loc[w[i + 1]] = w[i + 3], hasloc[w[i + 1]] = 1;
        i += len;
    }
    for (size_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n)
            break;
        if (op == 59 && len >= 4 && w[i + 3] == 1 && w[i + 2] < bound && hasloc[w[i + 2]] && loc[w[i + 2]] < 32 &&
            (mask >> loc[w[i + 2]] & 1))
            demote[w[i + 2]] = 1;
        if ((op == 65 || op == 66) && len >= 4 && w[i + 1] < bound && w[i + 2] < bound && w[i + 3] < bound &&
            (demote[w[i + 3]] || chained[w[i + 3]]))
            chained[w[i + 2]] = 1, privtype[w[i + 1]] = 1;
        i += len;
    }
    memcpy(o, w, 5 * sizeof *o);
    size_t at = 5;
    uint32_t next = bound;
    for (size_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n)
            break;
        if (op == 32 && len >= 4 && w[i + 1] < bound)
            pointee[w[i + 1]] = w[i + 3];
        if (op == 22 && len >= 3 && w[i + 1] < bound && w[i + 2] == 32)
            tfloat[w[i + 1]] = 1;
        if (op == 23 && len >= 4 && w[i + 1] < bound && w[i + 2] < bound && tfloat[w[i + 2]])
            tcomp[w[i + 1]] = w[i + 2], tcount[w[i + 1]] = w[i + 3];
        if (op == 71 && len >= 3 && w[i + 1] < bound && demote[w[i + 1]]) {
        } else if (op == 32 && len >= 4 && w[i + 1] < bound && privtype[w[i + 1]]) {
            memcpy(o + at, w + i, len * sizeof *o);
            at += len;
            privof[w[i + 1]] = next++;
            o[at++] = 4u << 16 | 32;
            o[at++] = privof[w[i + 1]];
            o[at++] = 6;
            o[at++] = w[i + 3];
        } else if ((op == 65 || op == 66) && len >= 4 && w[i + 2] < bound && chained[w[i + 2]] && w[i + 1] < bound &&
                   privof[w[i + 1]]) {
            memcpy(o + at, w + i, len * sizeof *o);
            o[at + 1] = privof[w[i + 1]];
            at += len;
        } else if (op == 59 && len >= 4 && w[i + 2] < bound && demote[w[i + 2]]) {
            uint32_t ptr = next++, init = next++, ty = pointee[w[i + 1]];
            o[at++] = 4u << 16 | 32;
            o[at++] = ptr;
            o[at++] = 6;
            o[at++] = ty;
            if (ty < bound && tfloat[ty]) {
                o[at++] = 4u << 16 | 43;
                o[at++] = ty;
                o[at++] = init;
                o[at++] = UNWRITTEN_VARYING[0];
            } else if (ty < bound && tcount[ty] >= 2 && tcount[ty] <= 4) {
                uint32_t comps[4], ct = tcomp[ty];
                for (uint32_t k = 0; k < tcount[ty]; k++) {
                    comps[k] = next++;
                    o[at++] = 4u << 16 | 43;
                    o[at++] = ct;
                    o[at++] = comps[k];
                    o[at++] = UNWRITTEN_VARYING[k];
                }
                o[at++] = (3u + tcount[ty]) << 16 | 44;
                o[at++] = ty;
                o[at++] = init;
                for (uint32_t k = 0; k < tcount[ty]; k++)
                    o[at++] = comps[k];
            } else {
                o[at++] = 3u << 16 | 46;
                o[at++] = ty;
                o[at++] = init;
            }
            o[at++] = 5u << 16 | 59;
            o[at++] = ptr;
            o[at++] = w[i + 2];
            o[at++] = 6;
            o[at++] = init;
        } else {
            memcpy(o + at, w + i, len * sizeof *o);
            at += len;
        }
        i += len;
    }
    o[3] = next;
    *out_n = at;
    free(tcomp);
    free(tcount);
    free(tfloat);
    free(loc);
    free(pointee);
    free(hasloc);
    free(demote);
    free(chained);
    free(privtype);
    free(privof);
    return o;
}

/**
 * @brief The fragment module of frag to draw with after vertex program vert: frag itself when the vertex program writes
 * every location frag reads, else a variant of frag with the unwritten inputs demoted (nvn_spirv_demote_inputs). 0 when it
 * cannot be made.
 */
const nvn_module *nvn_module_last_stage(nvn_module *const mods[5])
{
    return mods[2] ? mods[2] : mods[4] ? mods[4] : mods[0];
}

static _Atomic uint64_t g_made;

uint64_t nvn_module_handles_made(void) { return g_made; }

/** @brief The VkShaderModule of SPIR-V w (n words), checked; NULL when the driver refuses it. */
static VkShaderModule make_handle(const uint32_t *w, size_t n, const char *what)
{
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize = n * 4,
                                    .pCode = w };
    VkShaderModule m = NULL;
    rl_spirv_check(w, n, what);
    if (VK(vkCreateShaderModule)(g.dev, &ci, NULL, &m) != VK_SUCCESS)
        m = NULL;
    else
        g_made++;
    return m;
}

uint32_t *nvn_spirv_tess_modes(const uint32_t *w, size_t n, uint32_t parameters, size_t *out_n)
{
    static const uint32_t domains[] = { 25, 22, 24 }, spacings[] = { 1, 3, 2 };
    uint32_t domain = parameters & 3u, spacing = (parameters >> 4) & 3u, output = (parameters >> 8) & 3u;
    if (n < 5 || n > SIZE_MAX / sizeof *w - 12 || (parameters & ~0x333u) || domain >= 3 || spacing >= 3 ||
        (output && (domain == 0) != (output == 1)))
        return NULL;
    uint32_t *dst = malloc((n + 12) * sizeof *dst);
    if (!dst)
        return NULL;
    memcpy(dst, w, 5 * sizeof *dst);
    size_t write_at = 5;
    uint32_t entry = 0;
    bool replaced = false;
    for (size_t read_at = 5; read_at < n;) {
        uint32_t op = w[read_at] & 0xffffu;
        size_t words = w[read_at] >> 16;
        if (!words || words > n - read_at)
            goto fail;
        if (op == 15 && words >= 4 && w[read_at + 1] == 2)
            entry = w[read_at + 2];
        uint32_t mode = op == 16 && words == 3 && entry && w[read_at + 1] == entry ? w[read_at + 2] : 0;
        if ((mode >= 1 && mode <= 5) || mode == 10 || mode == 22 || mode == 24 || mode == 25) {
            if (!replaced) {
                uint32_t layout[] = { domains[domain], spacings[spacing], output == 2 ? 4u : 5u, 10 };
                unsigned count = output ? 3 : 4;
                for (unsigned i = 0; i < count; i++) {
                    dst[write_at++] = 0x30010;
                    dst[write_at++] = entry;
                    dst[write_at++] = layout[i];
                }
                replaced = true;
            }
        } else {
            memcpy(dst + write_at, w + read_at, words * sizeof *dst);
            write_at += words;
        }
        read_at += words;
    }
    if (replaced) {
        *out_n = write_at;
        return dst;
    }
fail:
    free(dst);
    return NULL;
}

static uint32_t *variant_spirv(const nvn_module *m, uint32_t mask, size_t *out_n)
{
    size_t n;
    uint32_t *w = nvn_shader_spirv(m->key, &n);
    if (!w)
        return NULL;
    nvn_module scratch;
    memset(&scratch, 0, sizeof scratch);
    uint32_t *dw = NULL;
    if (patch_spirv(w, n, m->stage, &scratch)) {
        if (m->stage == 4)
            dw = nvn_spirv_tess_modes(w, n, mask, out_n);
        else if (m->stage == (int)NVN_STAGE_VERTEX)
            dw = nvn_spirv_add_outputs(w, n, mask, out_n);
        else
            dw = nvn_spirv_demote_inputs(w, n, mask, out_n);
    }
    free(w);
    return dw;
}

/**
 * @brief The id of m's variant for mask, made the first time (its handle stays live, unheld, until a pipeline creation
 * uses and releases it); 0 when it cannot be made or m has all eight.
 */
static nvn_shader_id variant_for(nvn_module *m, uint32_t mask)
{
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < m->nvariants; i++)
        if (m->variants[i].mask == mask) {
            nvn_shader_id id = m->id | (i + 1);
            pthread_mutex_unlock(&g_lock);
            return id;
        }
    bool full = m->nvariants == 8;
    pthread_mutex_unlock(&g_lock);
    if (NVN_OWNER("a shader variant cache miss"))
        return 0;
    size_t dn;
    uint32_t *dw = full ? NULL : variant_spirv(m, mask, &dn);
    if (!dw)
        return 0;
    const char *name = m->stage == 4 ? "a tessellation evaluation program with guest layout"
                       : m->stage == (int)NVN_STAGE_VERTEX ? "a vertex program with outputs added for its fragment program"
                                                         : "a fragment program with demoted inputs";
    VkShaderModule h = make_handle(dw, dn, name);
    free(dw);
    if (!h)
        return 0;
    nvn_shader_id id = 0;
    bool spare = true;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < m->nvariants; i++)
        if (m->variants[i].mask == mask)
            id = m->id | (i + 1);
    if (!id && m->nvariants < 8) {
        m->variants[m->nvariants].mask = mask;
        m->variants[m->nvariants].handle = h;
        id = m->id | (m->nvariants + 1);
        m->nvariants++;
        spare = false;
    }
    pthread_mutex_unlock(&g_lock);
    if (spare)
        VK(vkDestroyShaderModule)(g.dev, h, NULL);
    return id;
}

nvn_shader_id nvn_module_tess_for(nvn_module *m, uint32_t parameters)
{
    return m && m->stage == 4 ? variant_for(m, parameters) : 0;
}

nvn_shader_id nvn_module_fragment_for(const nvn_module *vert, nvn_module *frag)
{
    uint32_t missing = frag->inputs & ~vert->outputs;
    return missing ? variant_for(frag, missing) : frag->id;
}


bool nvn_spirv_float_inputs(const uint32_t *w, size_t n)
{
    if (n < 5)
        return false;
    uint32_t bound = w[3];
    uint8_t *f32 = calloc(bound, 1), *vec = calloc(bound, 1), *isloc = calloc(bound, 1);
    uint32_t *pointee = calloc(bound, sizeof *pointee);
    bool ok = f32 && vec && isloc && pointee;
    for (size_t i = 5; ok && i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n)
            break;
        if (op == 71 && len >= 4 && w[i + 2] == 30 && w[i + 1] < bound)
            isloc[w[i + 1]] = 1;
        else if (op == 22 && len >= 3 && w[i + 1] < bound && w[i + 2] == 32)
            f32[w[i + 1]] = 1;
        else if (op == 23 && len >= 4 && w[i + 1] < bound && w[i + 2] < bound && f32[w[i + 2]] && w[i + 3] <= 4)
            vec[w[i + 1]] = 1;
        else if (op == 32 && len >= 4 && w[i + 1] < bound)
            pointee[w[i + 1]] = w[i + 3];
        else if (op == 59 && len >= 4 && w[i + 3] == 1 && w[i + 2] < bound && isloc[w[i + 2]] && w[i + 1] < bound) {
            uint32_t t = pointee[w[i + 1]];
            ok = t < bound && (f32[t] || vec[t]);
        }
        i += len;
    }
    free(f32);
    free(vec);
    free(isloc);
    free(pointee);
    return ok;
}

uint32_t *nvn_spirv_add_outputs(const uint32_t *w, size_t n, uint32_t mask, size_t *out_n)
{
    if (n < 5 || !mask)
        return NULL;
    uint32_t f = 0, v4 = 0, nloc = 0;
    size_t first_type = 0, first_fn = 0, entry = 0;
    for (size_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n)
            return NULL;
        if (op == 15 && !entry)
            entry = i;
        if (!first_type && ((op >= 19 && op <= 39) || (op >= 41 && op <= 52) || op == 59))
            first_type = i;
        if (op == 54 && !first_fn)
            first_fn = i;
        if (op == 22 && len >= 3 && w[i + 2] == 32)
            f = w[i + 1];
        i += len;
    }
    for (size_t i = 5; f && i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == 23 && len >= 4 && w[i + 2] == f && w[i + 3] == 4)
            v4 = w[i + 1];
        i += len;
    }
    if (!entry || !first_type || !first_fn)
        return NULL;
    uint32_t locs[32];
    for (uint32_t l = 0; l < 32; l++)
        if (mask >> l & 1)
            locs[nloc++] = l;
    /* Optional float and vec4 types, pointer, four scalar constants and the
     * composite; then a decoration, variable and entry-point id per output. */
    size_t added = (f ? 0u : 3u) + (v4 ? 0u : 4u) + 4u + 4u * 4u + 7u + 10u * nloc;
    if (n > SIZE_MAX / sizeof(uint32_t) - added)
        return NULL;
    uint32_t *o = malloc((n + added) * sizeof *o);
    if (!o)
        return NULL;
    uint32_t next = w[3];
    uint32_t nf = f ? 0 : next++, nv4 = v4 ? 0 : next++;
    f = f ? f : nf;
    v4 = v4 ? v4 : nv4;
    uint32_t ptr = next++, comps[4], init, var0;
    for (uint32_t k = 0; k < 4; k++)
        comps[k] = next++;
    init = next++;
    var0 = next;
    next += nloc;
    memcpy(o, w, 5 * sizeof *o);
    size_t at = 5;
    for (size_t i = 5; i < n;) {
        uint32_t len = w[i] >> 16;
        if (i == first_type)
            for (uint32_t k = 0; k < nloc; k++) {
                o[at++] = 4u << 16 | 71;
                o[at++] = var0 + k;
                o[at++] = 30;
                o[at++] = locs[k];
            }
        if (i == first_fn) {
            if (nf) {
                o[at++] = 3u << 16 | 22;
                o[at++] = nf;
                o[at++] = 32;
            }
            if (nv4) {
                o[at++] = 4u << 16 | 23;
                o[at++] = nv4;
                o[at++] = f;
                o[at++] = 4;
            }
            o[at++] = 4u << 16 | 32;
            o[at++] = ptr;
            o[at++] = 3;
            o[at++] = v4;
            for (uint32_t k = 0; k < 4; k++) {
                o[at++] = 4u << 16 | 43;
                o[at++] = f;
                o[at++] = comps[k];
                o[at++] = UNWRITTEN_VARYING[k];
            }
            o[at++] = 7u << 16 | 44;
            o[at++] = v4;
            o[at++] = init;
            for (uint32_t k = 0; k < 4; k++)
                o[at++] = comps[k];
            for (uint32_t k = 0; k < nloc; k++) {
                o[at++] = 5u << 16 | 59;
                o[at++] = ptr;
                o[at++] = var0 + k;
                o[at++] = 3;
                o[at++] = init;
            }
        }
        memcpy(o + at, w + i, len * sizeof *o);
        if (i == entry) {
            o[at] = (len + nloc) << 16 | 15;
            for (uint32_t k = 0; k < nloc; k++)
                o[at + len + k] = var0 + k;
            at += nloc;
        }
        at += len;
        i += len;
    }
    o[3] = next;
    *out_n = at;
    return o;
}

/** @brief Whether every input of frag is a 32-bit float scalar or vector, which a vertex variant's added outputs can feed. */
static bool float_inputs(nvn_module *frag)
{
    pthread_mutex_lock(&g_lock);
    uint8_t known = frag->float_inputs;
    pthread_mutex_unlock(&g_lock);
    if (!known) {
        if (NVN_OWNER("a shader input analysis cache miss"))
            return false;
        size_t n;
        uint32_t *w = nvn_shader_spirv(frag->key, &n);
        known = w && nvn_spirv_float_inputs(w, n) ? 2 : 1;
        free(w);
        pthread_mutex_lock(&g_lock);
        frag->float_inputs = known;
        pthread_mutex_unlock(&g_lock);
    }
    return known == 2;
}

/** @brief Complete a partial block of four vec4 locations. Limit this to the first two blocks, leaving
 * headroom for position, point size, clip/cull distances, layer and viewport outputs. A direct link may
 * consume any subset of the added locations: like the exact link they all carry UNWRITTEN_VARYING. */
static uint32_t vertex_padding(const nvn_module *vert)
{
    if (vert->stage != (int)NVN_STAGE_VERTEX || !vert->outputs || vert->outputs > 0xffu)
        return 0;
    uint32_t count = vert->outputs <= 0xfu ? 4 : 8;
    if (vert->outputs == 0xffu)
        count++;
    return g.max_vertex_output_components >= 4 * count + 32 ? ((1u << count) - 1) & ~vert->outputs : 0;
}

nvn_shader_id nvn_module_vertex_default(nvn_module *vert)
{
    uint32_t mask = vertex_padding(vert);
    nvn_shader_id v = mask ? variant_for(vert, mask) : 0;
    return v ? v : vert->id;
}

nvn_shader_id nvn_module_vertex_for(nvn_module *vert, nvn_module *frag)
{
    uint32_t missing = frag->inputs & ~vert->outputs;
    if (!missing)
        return nvn_module_vertex_default(vert);
    if (vert->stage != (int)NVN_STAGE_VERTEX || !float_inputs(frag))
        return 0;
    uint32_t mask = vertex_padding(vert);
    if (!(missing & ~mask)) {
        nvn_shader_id v = variant_for(vert, mask);
        if (v)
            return v;
    }
    return variant_for(vert, missing);
}

bool nvn_module_link(nvn_module *const mods[5], nvn_shader_id out[5])
{
    if (!mods[1])
        return true;
    if (mods[0] && !mods[2] && !mods[3] && !mods[4]) {
        nvn_shader_id v = nvn_module_vertex_for(mods[0], mods[1]);
        if (v) {
            out[0] = v;
            out[1] = mods[1]->id;
            return true;
        }
    }
    return (out[1] = nvn_module_fragment_for(nvn_module_last_stage(mods), mods[1])) != 0;
}

bool nvn_spirv_stage(const uint32_t *w, size_t n, int *stage)
{
    static const int map[] = { 0, 3, 4, 2, 1, 5 };
    for (size_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n)
            break;
        if (op == 15 && len >= 2 && (w[i + 1] < sizeof map / sizeof map[0] || w[i + 1] == 5364 || w[i + 1] == 5365)) {
            *stage = w[i + 1] == 5364 ? (int)NVN_STAGE_TASK : w[i + 1] == 5365 ? (int)NVN_STAGE_MESH : map[w[i + 1]];
            return true;
        }
        i += len;
    }
    return false;
}

/** @brief The modules made so far, in an open-addressed table by key. */
static struct {
    nvn_module **slot;
    uint32_t cap, n;
    /** @brief Every module by serial minus one, wrapped ones too. */
    nvn_module **ser;
    uint32_t nser, capser;
} g_mods;

/** @brief Gives m its serial and id and lists it by serial; false when memory runs out; g_lock held. */
static bool register_locked(nvn_module *m)
{
    if (g_mods.nser == g_mods.capser) {
        uint32_t cap = g_mods.capser ? g_mods.capser * 2 : 1024;
        nvn_module **s = realloc(g_mods.ser, cap * sizeof *s);
        if (!s)
            return false;
        g_mods.ser = s;
        g_mods.capser = cap;
    }
    g_mods.ser[g_mods.nser++] = m;
    m->serial = g_mods.nser;
    m->id = (nvn_shader_id)m->serial << 4;
    return true;
}

static uint32_t key_hash(const char *key)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < 64; i++)
        h = (h ^ (uint8_t)key[i]) * 16777619u;
    return h;
}

/** @brief The module with key made for stage (any stage when it is negative) in the table, or NULL; g_lock held. */
static nvn_module *find_locked(const char *key, int stage)
{
    if (!g_mods.cap)
        return NULL;
    for (uint32_t i = key_hash(key) & (g_mods.cap - 1);; i = (i + 1) & (g_mods.cap - 1)) {
        if (!g_mods.slot[i])
            return NULL;
        if (!memcmp(g_mods.slot[i]->key, key, 64) && (stage < 0 || g_mods.slot[i]->stage == stage))
            return g_mods.slot[i];
    }
}

/** @brief Puts m in the table, growing it; false when memory runs out; g_lock held. */
static bool insert_locked(nvn_module *m)
{
    if ((g_mods.n + 1) * 2 > g_mods.cap) {
        uint32_t cap = g_mods.cap ? g_mods.cap * 2 : 1024;
        nvn_module **slot = calloc(cap, sizeof *slot);
        if (!slot)
            return false;
        for (uint32_t i = 0; i < g_mods.cap; i++)
            if (g_mods.slot[i]) {
                uint32_t j = key_hash(g_mods.slot[i]->key) & (cap - 1);
                while (slot[j])
                    j = (j + 1) & (cap - 1);
                slot[j] = g_mods.slot[i];
            }
        free(g_mods.slot);
        g_mods.slot = slot;
        g_mods.cap = cap;
    }
    if (!register_locked(m))
        return false;
    uint32_t j = key_hash(m->key) & (g_mods.cap - 1);
    while (g_mods.slot[j])
        j = (j + 1) & (g_mods.cap - 1);
    g_mods.slot[j] = m;
    g_mods.n++;
    return true;
}

static void why_set(char *why, size_t n, const char *fmt, ...) RL_PRINTF(3, 4);

/** @brief Writes the printf-style reason into why (n bytes) when there is room for one. */
static void why_set(char *why, size_t n, const char *fmt, ...)
{
    if (!why || !n)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, n, fmt, ap);
    va_end(ap);
}

uint32_t nvn_modules_held(void)
{
    pthread_mutex_lock(&g_lock);
    uint32_t n = g_mods.n;
    pthread_mutex_unlock(&g_lock);
    return n;
}

nvn_module *nvn_module_get(const char key[65], int stage, char *why, size_t why_n)
{
    pthread_mutex_lock(&g_lock);
    nvn_module *have = find_locked(key, stage);
    pthread_mutex_unlock(&g_lock);
    if (have)
        return have;
    if (NVN_OWNER("a shader module cache miss"))
        return NULL;
    if (nvn_guard_bad(key, why, why_n))
        return NULL;
    char stamp_why[3072];
    if (!nvn_shader_stamp_check(stamp_why, sizeof stamp_why)) {
        why_set(why, why_n, "%s", stamp_why);
        return NULL;
    }
    size_t n;
    uint32_t *w = nvn_shader_spirv(key, &n);
    if (!w) {
        char refused[600];
        if (nvn_shader_refusal(key, refused, sizeof refused))
            why_set(why, why_n, "the translator refused program %s for this device: %s", key, refused);
        else
            why_set(why, why_n, "program %s is not in the build's shader table", key);
        return NULL;
    }
    nvn_module *m = calloc(1, sizeof *m);
    if (!m) {
        free(w);
        why_set(why, why_n, "out of memory making module %s", key);
        return NULL;
    }
    memcpy(m->key, key, 65);
    if (stage < 0 && !nvn_spirv_stage(w, n, &stage)) {
        free(w);
        free(m);
        why_set(why, why_n, "translation %s has no entry point", key);
        return NULL;
    }
    m->stage = stage;
    m->nrecs = nvn_shader_iface(key, NULL, 0);
    m->recs = calloc(m->nrecs ? m->nrecs : 1, sizeof *m->recs);
    if (!m->recs) {
        free(w);
        free(m);
        why_set(why, why_n, "out of memory reading the interface of %s", key);
        return NULL;
    }
    nvn_shader_iface(key, m->recs, m->nrecs);
    memset(m->xfb_select, 0xff, sizeof m->xfb_select);
    uint32_t loads = 0;
    bool untraced = false;
    for (uint32_t i = 0; i < m->nrecs; i++) {
        m->global_store |= m->recs[i].kind == NVN_IFACE_GLOBAL_STORE;
        m->marks_pages |= m->recs[i].kind == NVN_IFACE_GLOBAL_STORE && m->recs[i].bank == 1;
        if (m->recs[i].kind == NVN_IFACE_GLOBAL_STORE) {
            m->unmarked_stores |= m->recs[i].offset;
            m->store_ranged = m->recs[i].spec == 1;
        }
        if (m->recs[i].kind == NVN_IFACE_BOUND_STORE) {
            m->bound_store = true;
            m->bound_marked = m->recs[i].bank == 1;
        }
        m->register_handles |= m->recs[i].kind == NVN_IFACE_REGISTER_HANDLES;
        if (m->recs[i].kind == NVN_IFACE_HANDLE_LOAD)
            loads++;
        untraced |= m->recs[i].kind == NVN_IFACE_HANDLE_UNTRACED;
        if (m->recs[i].kind == NVN_IFACE_TRACE)
            m->trace_words = m->recs[i].bank;
        if (m->recs[i].kind == NVN_IFACE_XFB_MEMORY) {
            m->xfb_record = m->recs[i].bank;
            m->xfb_slots = m->recs[i].offset;
            m->xfb_topology = m->recs[i].spec;
        }
        m->word_mask |= m->recs[i].kind == NVN_IFACE_WORD_MASK;
        m->interlock |= m->recs[i].kind == NVN_IFACE_INTERLOCK;
        if (m->recs[i].kind == NVN_IFACE_GS_COMPUTE) {
            m->gs_row_words = m->recs[i].bank;
            m->gs_max_vertices = m->recs[i].offset;
            m->gs_topology = m->recs[i].spec & 0xff;
            m->gs_invocations = m->recs[i].spec >> 8;
        }
        if (m->recs[i].kind == NVN_IFACE_XFB_SELECT && m->recs[i].bank < 4 && m->recs[i].offset + 4 <= 512)
            memcpy(&m->xfb_select[m->recs[i].bank][m->recs[i].offset], &m->recs[i].spec, 4);
        if (m->recs[i].kind == NVN_IFACE_XFB && m->recs[i].bank < 4) {
            m->xfb_mask |= 1u << m->recs[i].bank;
            m->xfb_stride[m->recs[i].bank] = m->recs[i].offset;
        }
        if (m->recs[i].kind == NVN_IFACE_SHARED_DECLARED) {
            m->shared_declared = m->recs[i].bank;
            m->has_shared_declared = true;
            if (m->recs[i].offset)
                rl_log(RL_LOG_WARN, "nvn", "translation %s: constant shared accesses reach %u bytes past the %u it declares",
                       key, m->recs[i].offset, m->recs[i].bank);
        }
        if (m->recs[i].kind == NVN_IFACE_STORAGE_SLOT && m->recs[i].bank < NVN_STORAGE_SLOTS)
            m->storage_slots |= 1u << m->recs[i].bank;
        if (m->recs[i].kind == NVN_IFACE_IMAGE_BINDING && !nvn_texset_declares_image(m->recs[i].bank)) {
            uint32_t b = m->recs[i].bank;
            free(w);
            free(m->recs);
            free(m);
            why_set(why, why_n,
                    "translation %s uses storage image array %u, which the texture set does not declare (its layout "
                    "follows the arrays the shader table's programs use, and this program is not in that table)",
                    key, b);
            return NULL;
        }
    }
    m->handles_traced = m->register_handles && loads && !untraced;
    if (!patch_spirv(w, n, stage, m)) {
        free(w);
        free(m->recs);
        free(m);
        why_set(why, why_n, "translation %s is not SPIR-V", key);
        return NULL;
    }
    if (m->xfb_mask && !m->xfb_record)
        xfb_extent(m, w, n);
    m->handle = make_handle(w, n, key);
    free(w);
    if (!m->handle) {
        free(m->recs);
        free(m);
        why_set(why, why_n, "vkCreateShaderModule failed for %s", key);
        return NULL;
    }
    /* the pool span waits learn every module where it is made: a draw whose pipeline is cached takes no module_keyed */
    {
        bool tex_wide = m->register_handles;
        for (uint32_t i = 0; i < m->nrecs; i++)
            tex_wide |= m->recs[i].kind == NVN_IFACE_BINDLESS ||
                        (m->recs[i].kind == NVN_IFACE_TEXTURE && (m->recs[i].bank & 0xffu) != 2);
        nvn_span_learn(key, nvn_span_module_wide(m));
        nvn_span_learn_tex(key, tex_wide);
    }
    pthread_mutex_lock(&g_lock);
    have = find_locked(key, stage);
    bool ok = have || insert_locked(m);
    pthread_mutex_unlock(&g_lock);
    if (have || !ok) {
        VK(vkDestroyShaderModule)(g.dev, m->handle, NULL);
        free(m->recs);
        free(m);
        if (have)
            return have;
        why_set(why, why_n, "out of memory making module %s", key);
        return NULL;
    }
    return m;
}

/** @brief Module id's handle slot and holders; g_lock held. NULL when id names no module or variant. */
static nvn_module *slot_locked(nvn_shader_id id, VkShaderModule **h, uint32_t **refs, uint32_t *mask)
{
    uint64_t serial = id >> 4, slot = id & 15;
    if (!serial || serial > g_mods.nser)
        return NULL;
    nvn_module *m = g_mods.ser[serial - 1];
    if (slot > m->nvariants)
        return NULL;
    *h = slot ? &m->variants[slot - 1].handle : &m->handle;
    *refs = slot ? &m->variants[slot - 1].refs : &m->refs;
    *mask = slot ? m->variants[slot - 1].mask : 0;
    return m;
}

/**
 * The translator declares Position and ViewportIndex as standalone outputs. Read them together just before
 * rasterization, not when a component is stored: the guest can still change the index after writing Position.
 * A geometry stage has one such boundary per EmitVertex, other stages one per return from main.
 */
uint32_t *nvn_spirv_swizzle(const uint32_t *w, size_t n, const uint32_t *axes, uint32_t count, size_t *out_n)
{
    if (n < 5 || w[0] != 0x07230203 || !count || count > 16)
        return NULL;
    uint32_t pos = 0, index = 0, vec = 0, scalar = 0, integer = 0, boolean = 0, main_id = 0, fn = 0;
    uint32_t pos_ptr = 0, index_ptr = 0, next = w[3];
    bool geometry = false;
    size_t sites = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        uint32_t op = w[i] & 65535, len = w[i] >> 16;
        if (!len || len > n - i)
            return NULL;
        if (op == 15 && len >= 4) {
            main_id = w[i + 2];
            geometry = w[i + 1] == 3;
        } else if (op == 71 && len == 4 && w[i + 2] == 11) {
            if (w[i + 3] == 0)
                pos = w[i + 1];
            if (w[i + 3] == 10)
                index = w[i + 1];
        } else if (op == 59 && len >= 4 && w[i + 3] == 3) {
            if (w[i + 2] == pos)
                pos_ptr = w[i + 1];
            if (w[i + 2] == index)
                index_ptr = w[i + 1];
        } else if (op == 20 && len == 2)
            boolean = w[i + 1];
        else if (op == 54 && len >= 5)
            fn = w[i + 2];
        else if (geometry ? op == 218 || op == 220 : op == 253 && fn == main_id)
            sites++;
    }
    if (!pos_ptr || !sites || !main_id)
        return NULL;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        if (w[i] != 0x40020)
            continue;
        if (w[i + 1] == pos_ptr)
            vec = w[i + 3];
        if (w[i + 1] == index_ptr)
            integer = w[i + 3];
    }
    for (size_t i = 5; i < n; i += w[i] >> 16)
        if (w[i] == 0x40017 && w[i + 1] == vec && w[i + 3] == 4)
            scalar = w[i + 2];
    if (!scalar || (index_ptr && !integer))
        return NULL;
    if (!index_ptr)
        count = 1;
    /* Per site: two loads, four extracts, up to four negations and four selects per slot, construct/store. */
    size_t per = 40 + 48 * count;
    if (n > SIZE_MAX / 8 || sites > (SIZE_MAX / 4 - n - 80) / per)
        return NULL;
    uint32_t *out = malloc((n + 80 + sites * per) * sizeof *out);
    if (!out)
        return NULL;
    memcpy(out, w, 5 * sizeof *out);
    size_t at = 5;
    uint32_t constants[16] = { 0 };
    bool declared = false;
#define EMIT(...) do { const uint32_t inst[] = { __VA_ARGS__ }; memcpy(out + at, inst, sizeof inst); at += sizeof inst / 4; } while (0)
    fn = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        uint32_t op = w[i] & 65535, len = w[i] >> 16;
        if (op == 54 && len >= 5) {
            fn = w[i + 2];
            if (!declared && count > 1) {
                if (!boolean) {
                    boolean = next++;
                    EMIT(0x20014, boolean);
                }
                for (uint32_t j = 1; j < count; j++) {
                    constants[j] = next++;
                    EMIT(0x4002b, integer, constants[j], j);
                }
                declared = true;
            }
        }
        if (geometry ? op == 218 || op == 220 : op == 253 && fn == main_id) {
            uint32_t xyz[4], selected[4] = { 0 }, value = next++, slot = 0;
            EMIT(0x4003d, vec, value, pos);
            if (count > 1) {
                slot = next++;
                EMIT(0x4003d, integer, slot, index);
            }
            for (unsigned j = 0; j < 4; j++) {
                xyz[j] = next++;
                EMIT(0x50051, scalar, xyz[j], value, j);
            }
            for (uint32_t j = 0; j < count; j++) {
                uint32_t match = 0;
                if (j) {
                    match = next++;
                    EMIT(0x500aa, boolean, match, slot, constants[j]);
                }
                for (unsigned c = 0; c < 4; c++) {
                    uint32_t axis = axes[j] >> (4 * c) & 7u, part = xyz[axis >> 1];
                    if (axis & 1) {
                        EMIT(0x4007f, scalar, next, part);
                        part = next++;
                    }
                    if (j) {
                        EMIT(0x600a9, scalar, next, match, part, selected[c]);
                        part = next++;
                    }
                    selected[c] = part;
                }
            }
            EMIT(0x70050, vec, next, selected[0], selected[1], selected[2], selected[3]);
            EMIT(0x3003e, pos, next);
            next++;
        }
        memcpy(out + at, w + i, len * sizeof *w);
        at += len;
    }
#undef EMIT
    out[3] = next;
    *out_n = at;
    return out;
}

VkShaderModule nvn_module_swizzled(nvn_shader_id id, const uint32_t *axes, uint32_t count)
{
    VkShaderModule *h;
    uint32_t *refs, mask;
    pthread_mutex_lock(&g_lock);
    nvn_module *m = slot_locked(id, &h, &refs, &mask);
    pthread_mutex_unlock(&g_lock);
    if (!m)
        return NULL;
    size_t n, out_n;
    uint32_t *w = (id & 15) ? variant_spirv(m, mask, &n) : nvn_shader_spirv(m->key, &n);
    if (!w)
        return NULL;
    nvn_module scratch = { 0 };
    uint32_t *out = (id & 15) || patch_spirv(w, n, m->stage, &scratch)
                        ? nvn_spirv_swizzle(w, n, axes, count, &out_n)
                        : NULL;
    free(w);
    VkShaderModule result = out ? make_handle(out, out_n, m->key) : NULL;
    free(out);
    return result;
}

VkShaderModule nvn_module_acquire(nvn_shader_id id)
{
    VkShaderModule *h;
    uint32_t *refs, mask;
    pthread_mutex_lock(&g_lock);
    nvn_module *m = slot_locked(id, &h, &refs, &mask);
    if (!m) {
        pthread_mutex_unlock(&g_lock);
        return NULL;
    }
    if (*h) {
        ++*refs;
        VkShaderModule have = *h;
        pthread_mutex_unlock(&g_lock);
        return have;
    }
    pthread_mutex_unlock(&g_lock);
    VkShaderModule made = NULL;
    size_t n;
    uint32_t *w = (id & 15) ? variant_spirv(m, mask, &n) : NULL;
    if (!(id & 15)) {
        uint32_t *base = nvn_shader_spirv(m->key, &n);
        nvn_module scratch;
        memset(&scratch, 0, sizeof scratch);
        if (base && patch_spirv(base, n, m->stage, &scratch))
            w = base;
        else
            free(base);
    }
    if (w) {
        made = make_handle(w, n, m->key);
        free(w);
    }
    if (!made) {
        rl_log(RL_LOG_ERROR, "nvn", "cannot make the shader module of program %s again", m->key);
        return NULL;
    }
    pthread_mutex_lock(&g_lock);
    VkShaderModule have = *h;
    if (!have)
        *h = made;
    ++*refs;
    have = *h;
    pthread_mutex_unlock(&g_lock);
    if (have != made)
        VK(vkDestroyShaderModule)(g.dev, made, NULL);
    return have;
}

bool nvn_module_spans(nvn_shader_id id, bool affine, bool require_unused_depth)
{
    VkShaderModule *h;
    uint32_t *refs, mask;
    pthread_mutex_lock(&g_lock);
    nvn_module *m = slot_locked(id, &h, &refs, &mask);
    bool ok = m && !m->external && (!affine || m->affine_span) && (!require_unused_depth || m->span_depth_unused) &&
              (!m->span_incompatible || (affine && m->stage == 1)) && (m->stage != 1 || !nvn_draw_module_writes(m));
    pthread_mutex_unlock(&g_lock);
    return ok;
}

bool nvn_module_span_flat(nvn_shader_id id, uint32_t *flat)
{
    VkShaderModule *h;
    uint32_t *refs, mask;
    pthread_mutex_lock(&g_lock);
    nvn_module *m = slot_locked(id, &h, &refs, &mask);
    bool ok = m && !m->external && m->stage == 1 && !m->span_flat_refused && m->span_depth_unused && !m->span_frag_w;
    *flat = ok ? m->span_flat : 0;
    pthread_mutex_unlock(&g_lock);
    return ok;
}

uint32_t nvn_module_vec4_outputs(nvn_shader_id id)
{
    VkShaderModule *h;
    uint32_t *refs, mask;
    pthread_mutex_lock(&g_lock);
    nvn_module *m = slot_locked(id, &h, &refs, &mask);
    uint32_t outputs = m && !m->external && m->stage == 0 ? m->vec4_outputs : 0;
    pthread_mutex_unlock(&g_lock);
    return outputs;
}

int nvn_module_span_why(nvn_shader_id id, char *out, size_t size)
{
    VkShaderModule *h;
    uint32_t *refs, mask;
    pthread_mutex_lock(&g_lock);
    nvn_module *m = slot_locked(id, &h, &refs, &mask);
    int n = !m ? snprintf(out, size, "unknown")
               : snprintf(out, size, "%.8s stage %d%s%s%s%s%s%s flat 0x%x vec4 out 0x%x", m->key, m->stage, m->external ? " external" : "",
                          m->affine_span ? " affine" : "", m->span_depth_unused ? " depth-unused" : "",
                          m->span_incompatible ? " incompatible" : "", m->span_flat_refused ? " not-flat" : "",
                          m->stage == 1 && nvn_draw_module_writes(m) ? " writes" : "", m->span_flat, m->vec4_outputs);
    pthread_mutex_unlock(&g_lock);
    return n;
}

bool nvn_module_key(nvn_shader_id id, char key[65])
{
    VkShaderModule *h;
    uint32_t *refs, mask;
    pthread_mutex_lock(&g_lock);
    nvn_module *m = slot_locked(id, &h, &refs, &mask);
    if (m)
        memcpy(key, m->key, 65);
    pthread_mutex_unlock(&g_lock);
    return m && !m->external;
}

void nvn_module_release(nvn_shader_id id)
{
    VkShaderModule *h;
    uint32_t *refs, mask;
    pthread_mutex_lock(&g_lock);
    nvn_module *m = slot_locked(id, &h, &refs, &mask);
    VkShaderModule gone = NULL;
    if (m && *refs && !--*refs && !m->external) {
        gone = *h;
        *h = NULL;
    }
    pthread_mutex_unlock(&g_lock);
    if (gone)
        VK(vkDestroyShaderModule)(g.dev, gone, NULL);
}

void nvn_module_release_idle(void)
{
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < g_mods.nser; i++) {
        nvn_module *m = g_mods.ser[i];
        if (m->external)
            continue;
        if (m->handle && !m->refs) {
            VK(vkDestroyShaderModule)(g.dev, m->handle, NULL);
            m->handle = NULL;
        }
        for (uint32_t v = 0; v < m->nvariants; v++)
            if (m->variants[v].handle && !m->variants[v].refs) {
                VK(vkDestroyShaderModule)(g.dev, m->variants[v].handle, NULL);
                m->variants[v].handle = NULL;
            }
    }
    pthread_mutex_unlock(&g_lock);
}

uint32_t nvn_module_live_handles(void)
{
    uint32_t live = 0;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < g_mods.nser; i++) {
        nvn_module *m = g_mods.ser[i];
        if (m->external)
            continue;
        live += m->handle != NULL;
        for (uint32_t v = 0; v < m->nvariants; v++)
            live += m->variants[v].handle != NULL;
    }
    pthread_mutex_unlock(&g_lock);
    return live;
}

nvn_shader_id nvn_module_wrap(VkShaderModule handle)
{
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < g_mods.nser; i++)
        if (g_mods.ser[i]->external && g_mods.ser[i]->handle == handle) {
            nvn_shader_id id = g_mods.ser[i]->id;
            pthread_mutex_unlock(&g_lock);
            return id;
        }
    pthread_mutex_unlock(&g_lock);
    nvn_module *m = calloc(1, sizeof *m);
    if (!m)
        return 0;
    m->stage = -1;
    m->handle = handle;
    m->external = true;
    pthread_mutex_lock(&g_lock);
    bool ok = register_locked(m);
    pthread_mutex_unlock(&g_lock);
    if (!ok) {
        free(m);
        return 0;
    }
    return m->id;
}

uint32_t nvn_y_direction_bits(uint32_t origin)
{
    return origin == NVN_ORIGIN_UPPER_LEFT ? 0x3f800000u : 0xbf800000u;
}

void nvn_module_origin_spec(const nvn_module *m, uint32_t *n, VkSpecializationMapEntry *map, uint32_t *vals)
{
    if (!m->y_direction || *n == NVN_MAX_SPECS)
        return;
    for (uint32_t i = 0; i < *n; i++)
        if (map[i].constantID == Y_DIRECTION_SPEC)
            return;
    map[*n] = (VkSpecializationMapEntry){ Y_DIRECTION_SPEC, 4 * *n, 4 };
    vals[(*n)++] = nvn_y_direction_bits(nvn_device_origin_mode());
}

void nvn_module_default_spec(const nvn_module *m, uint32_t *n, VkSpecializationMapEntry *map, uint32_t *vals)
{
    for (uint32_t i = 0; i < m->nrecs; i++) {
        const nvn_iface_rec *h = &m->recs[i];
        if (h->kind != NVN_IFACE_TEXTURE)
            continue;
        for (uint32_t j = 0; j < m->nrecs; j++) {
            const nvn_iface_rec *c = &m->recs[j];
            if ((c->kind != NVN_IFACE_TEXTURE_KIND && c->kind != NVN_IFACE_TEXTURE_DIM) || c->bank != h->bank ||
                c->offset != h->offset || *n == NVN_MAX_SPECS)
                continue;
            map[*n] = (VkSpecializationMapEntry){ c->spec, 4 * *n, 4 };
            vals[(*n)++] = c->kind != NVN_IFACE_TEXTURE_KIND             ? 1u
                           : c->spec >= NVN_FETCH_KIND_SPEC && c->spec < NVN_FETCH_KIND_SPEC + 0x100u ? NVN_KIND_AT_RUN_TIME
                                                                                                       : 0u;
        }
    }
    nvn_module_origin_spec(m, n, map, vals);
}

bool nvn_span_module_wide(const nvn_module *m)
{
    if (m->pools || m->global_store)
        return true;
    for (uint32_t i = 0; i < m->nrecs; i++)
        if (m->recs[i].kind == NVN_IFACE_BINDLESS || m->recs[i].kind == NVN_IFACE_GLOBAL_MEMORY)
            return true;
    return false;
}

int nvn_affine_range(const nvn_iface_rec *r, uint64_t base, const uint32_t *dims, uint64_t *l, uint64_t *h)
{
    int64_t smin = 0, smax = 0;
    for (uint32_t j = 0; j < 6; j++) {
        const nvn_iface_rec *s = &r[2 + j / 2];
        int64_t stride = (int32_t)(j % 2 ? s->spec : s->offset);
        if (!dims[j])
            return 1;
        int64_t t;
        if (__builtin_mul_overflow(stride, (int64_t)dims[j] - 1, &t) ||
            __builtin_add_overflow(t < 0 ? smin : smax, t, t < 0 ? &smin : &smax))
            return -1;
    }
    int64_t k_lo = (int32_t)r[0].offset, k_hi = (int32_t)r[0].spec;
    int64_t b_lo = (int32_t)r[1].offset, b_hi = (int32_t)r[1].spec;
    /* the 32-bit offset sum(stride * id) + k is that sum exactly only where it stays in [0, 2^32) */
    if (smin + k_lo < 0 || smax + k_hi > (int64_t)UINT32_MAX || b_lo > b_hi)
        return -1;
    int64_t first = smin + b_lo, last = smax + b_hi;
    if ((first < 0 && (uint64_t)-first > base) || base + (uint64_t)last + 1 <= base + (uint64_t)first ||
        (last >= 0 && base + (uint64_t)last + 1 < base))
        return -1;
    *l = base + (uint64_t)first;
    *h = base + (uint64_t)last + 1;
    return 0;
}

/**
 * @brief The range [*l, *h) of the NVN_IFACE_STORE_AFFINE entry whose part 0 is m->recs[i], at a dispatch of c0 and
 * dims (see nvn_store_ranges). 0 with the range, 1 when the dispatch has a zero count (no write), -1 when it cannot be
 * computed.
 */
static int store_affine_range(const nvn_module *m, uint32_t i, const uint8_t *c0, uint32_t c0_size,
                              const uint32_t *dims, uint64_t *l, uint64_t *h)
{
    const nvn_iface_rec *r = &m->recs[i];
    uint32_t at = r->bank & 0xffffu;
    if (i + 5 > m->nrecs || !dims || (uint64_t)at + 8 > c0_size)
        return -1;
    for (uint32_t p = 1; p < 5; p++)
        if (m->recs[i + p].kind != r->kind || m->recs[i + p].bank != (at | p << 16))
            return -1;
    uint64_t base;
    memcpy(&base, c0 + at, 8);
    return nvn_affine_range(r, base, dims, l, h);
}

uint32_t nvn_store_ranges(const nvn_module *m, const uint8_t *c0, uint32_t c0_size, const uint8_t *c1,
                          uint32_t c1_size, const uint32_t *dims, uint64_t *lo, uint64_t *hi, uint32_t max)
{
    if (!m->store_ranged)
        return UINT32_MAX;
    uint32_t n = 0;
    for (uint32_t i = 0; i < m->nrecs; i++) {
        const nvn_iface_rec *r = &m->recs[i];
        if (r->kind == NVN_IFACE_STORE_AFFINE && r->bank >> 16 == 0) {
            uint64_t l, h;
            int got = store_affine_range(m, i, c0, c0_size, dims, &l, &h);
            if (got < 0 || (got == 0 && n == max))
                return UINT32_MAX;
            if (got == 0) {
                lo[n] = l;
                hi[n++] = h;
            }
            continue;
        }
        if (r->kind != NVN_IFACE_STORE_RANGE)
            continue;
        uint32_t at0 = r->bank & 0xffffu, bank = r->bank >> 16 & 0xffu;
        const uint8_t *b = bank == 0 ? c0 : bank == 1 ? c1 : NULL;
        uint32_t size = bank == 0 ? c0_size : c1_size;
        if (n == max || (uint64_t)at0 + 8 > c0_size || !b || (uint64_t)r->offset + 8 > size)
            return UINT32_MAX;
        uint64_t base, add;
        memcpy(&base, c0 + at0, 8);
        memcpy(&add, b + r->offset, 8);
        uint64_t a = base + add;
        int64_t first = (int16_t)(r->spec & 0xffffu), last = (int16_t)(r->spec >> 16);
        uint64_t l = a + (uint64_t)first, h = a + (uint64_t)last + 1;
        if (first > last || (first < 0 && l > a) || h <= l)
            return UINT32_MAX;
        /* first is the lowest store offset less 3 (the word below a sub-word store): the word that store reaches
         * starts at the lowest store address aligned down, not 3 bytes below it, which can lie before the buffer. */
        l = (l + 3) & ~3ull;
        lo[n] = l;
        hi[n++] = h;
    }
    return n;
}

bool nvn_loads_ranged(const nvn_module *m)
{
    for (uint32_t i = 0; i < m->nrecs; i++)
        if (m->recs[i].kind == NVN_IFACE_GLOBAL_MEMORY && m->recs[i].bank != 1)
            return false;
    return true;
}

/** @brief [base + lo, base + hi + 1) into *l, *h; false when it wraps. */
static bool span_of(uint64_t base, int64_t lo, int64_t hi, uint64_t *l, uint64_t *h)
{
    if (lo > hi)
        return false;
    uint64_t a = base + (uint64_t)lo, b = base + (uint64_t)hi + 1;
    if ((lo < 0 && a > base) || (lo >= 0 && a < base) || b <= a)
        return false;
    *l = a;
    *h = b;
    return true;
}

uint32_t nvn_load_ranges(const nvn_module *m, const uint8_t *c0, uint32_t c0_size, const uint32_t *dims, uint64_t *lo,
                         uint64_t *hi, uint32_t max)
{
    if (!nvn_loads_ranged(m))
        return UINT32_MAX;
    uint32_t n = 0;
    for (uint32_t i = 0; i < m->nrecs; i++) {
        const nvn_iface_rec *r = &m->recs[i];
        uint64_t l, h;
        if (r->kind == NVN_IFACE_LOAD_AFFINE && r->bank >> 16 == 0) {
            int got = store_affine_range(m, i, c0, c0_size, dims, &l, &h);
            if (got < 0 || (got == 0 && n == max))
                return UINT32_MAX;
            if (got == 0) {
                lo[n] = l;
                hi[n++] = h;
            }
            continue;
        }
        if (r->kind != NVN_IFACE_LOAD_RANGE)
            continue;
        uint64_t base;
        if (n == max || (uint64_t)r->bank + 8 > c0_size)
            return UINT32_MAX;
        memcpy(&base, c0 + r->bank, 8);
        if (!span_of(base, (int32_t)r->offset, (int32_t)r->spec, &l, &h))
            return UINT32_MAX;
        lo[n] = l;
        hi[n++] = h;
    }
    return n;
}

static bool hits(uint64_t l, uint64_t h, const uint64_t *lo, const uint64_t *hi, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if (l < hi[i] && lo[i] < h)
            return true;
    return false;
}

bool nvn_span_loads_clear(const nvn_span_load *ld, uint32_t nl, const uint64_t *ubo, uint32_t uknown,
                          const uint64_t *ssbo, uint32_t sknown, const uint32_t dims[6], const uint64_t *lo,
                          const uint64_t *hi, uint32_t n)
{
    for (uint32_t i = 0; i < nl; i++) {
        const nvn_span_load *e = &ld[i];
        bool ub = e->from == NVN_SPAN_LOAD_UBO;
        if (ub ? e->slot >= NVN_UBO_SLOTS || !(uknown >> e->slot & 1u)
               : e->slot >= NVN_STORAGE_SLOTS || !(sknown >> e->slot & 1u))
            return false;
        uint64_t base = ub ? ubo[e->slot] : ssbo[e->slot], l, h;
        if (e->affine) {
            if (ub || !dims)
                return false;
            int got = nvn_affine_range(e->recs, base, dims, &l, &h);
            if (got < 0 || (got == 0 && hits(l, h, lo, hi, n)))
                return false;
        } else if (!span_of(base, e->lo, e->hi, &l, &h) || hits(l, h, lo, hi, n)) {
            return false;
        }
    }
    return true;
}

bool nvn_cuda_shared_words(const nvn_module *m, uint32_t dynamic, uint32_t limit, uint32_t *words)
{
    if (!m->has_shared_declared)
        return false;
    uint64_t bytes = (uint64_t)m->shared_declared + dynamic;
    if (bytes > limit)
        return false;
    *words = bytes ? (uint32_t)((bytes + 3u) / 4u) : 1u;
    return true;
}

bool nvn_base_range(const nvn_module *m, const uint8_t *c0, uint32_t c0_size, uint32_t off, uint64_t *start,
                    uint64_t *bytes)
{
    static int on = -1;
    static int8_t is_ab = -1;
    if (!nvn_flag_on("RELIFT_NVN_BASE_RANGE", &on, &is_ab))
        return false;
    const nvn_iface_rec *found = NULL;
    for (uint32_t i = 0; i < m->nrecs; i++) {
        uint32_t k = m->recs[i].kind;
        if (k == NVN_IFACE_GLOBAL_MEMORY || k == NVN_IFACE_GLOBAL_STORE || k == NVN_IFACE_BINDLESS)
            return false;
        if (k == NVN_IFACE_BASE_RANGE && m->recs[i].bank == off)
            found = &m->recs[i];
    }
    if (!found || (uint64_t)off + 8 > c0_size)
        return false;
    uint64_t base;
    memcpy(&base, c0 + off, 8);
    int64_t lo = (int32_t)found->offset, hi = (int32_t)found->spec;
    if (hi < lo)
        return false;
    uint64_t s = base + (uint64_t)lo;
    if ((lo < 0 && s > base) || (lo >= 0 && s < base) || s + (uint64_t)(hi - lo) < s)
        return false;
    *start = s;
    *bytes = (uint64_t)(hi - lo) + 1;
    return true;
}
