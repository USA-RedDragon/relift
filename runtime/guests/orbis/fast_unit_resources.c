/** @file fast_unit_resources.c
 * @brief Size one sealed unit variant without granting a launch. */
#include "fast_unit_resources.h"
#include <string.h>

const char *rl_fast_unit_math(const rl_fast_candidate *c, const rl_fast_inputs *in)
{
    if (c->math_required && (!in->bank.data || !in->bank.count))
        return "FAST unit missing math table";
    if (c->math_abi || c->math_required || c->math_set || c->math_binding || in->bank.data || in->bank.count)
        return "FAST unit unsupported math table";
    return NULL;
}

const char *rl_fast_unit_sizes(const rl_fast_unit_pin *pin, const rl_fast_variant *variant,
                               const rl_fast_inputs *in, rl_fast_bindings *out)
{
    *out = (rl_fast_bindings){ 0 };
    if (!pin || !in || (pin->adapter != 1 && pin->adapter != RL_FAST_UNIT_STORE))
        return "FAST unit pin";
    const rl_fast_candidate *c = &pin->candidate;
    bool store = pin->adapter == RL_FAST_UNIT_STORE;
    if (in->count != 1 || c->ranges)
        return "FAST unit span count";
    const char *why = rl_fast_unit_math(c, in);
    if (why)
        return why;
    if (((c->rsrc1 >> 12) & 255) != 0xc0 || !(c->rsrc1 & (1u << 21)) || (c->rsrc1 & (1u << 23)))
        return "FAST unit float mode";
    rl_fast_bindings plan = { 0 };
    why = rl_fast_binding_sizes(c, variant, in, NULL, store, &plan);
    if (why)
        return why;
    const rl_fast_unit_slots *slots = &pin->slots[variant->waves - 1];
    for (unsigned axis = 0; axis < 2; ++axis) {
        if (!slots->declared[axis] || slots->declared[axis] > 128 ||
            !slots->reserved[axis] || slots->reserved[axis] > 128)
            return "FAST unit slot key";
    }
    if (slots->declared[0] - 1 < plan.max_index)
        plan.max_index = slots->declared[0] - 1;
    if (slots->reserved[0] - 1 < plan.max_index)
        plan.max_index = slots->reserved[0] - 1;
    if (store) {
        uint64_t words = c->scratch_words + (uint64_t)(variant->waves - 1) * RL_FAST_STORE_SCRATCH;
        if (words > UINT32_MAX / 4)
            return "FAST unit scratch overflow";
        plan.bytes[3] = (uint32_t)words * 4;
    }
    *out = plan;
    return NULL;
}

const char *rl_fast_unit_picture(const rl_fast_pair *pair, const rl_fast_target *target, rl_fast_picture_sizes *out)
{
    *out = (rl_fast_picture_sizes){ 0 };
    const rl_fast_candidate *c = pair->candidate;
    uint64_t area = (uint64_t)pair->width * pair->height;
    if (area > UINT32_MAX / 4)
        return "FAST unit target overflow";
    if (!area || !target || !target->seed || target->bytes != area * 4)
        return "FAST target seed";
    if (!pair->reader.data || pair->reader.data != c->reader.data || pair->reader.count != c->reader.count ||
        !c->reader.count || c->reader.count > SIZE_MAX / 4 || pair->count != c->link_key[5] ||
        !c->publication_words || c->publication_words > UINT32_MAX / 4)
        return "FAST unit reader extent";
    *out = (rl_fast_picture_sizes){ c->publication_words * 4, 36 * 4, 4, (uint32_t)area * 4 };
    return NULL;
}

static const char *disjoint(const rlvk_buf *const *buffers, const uint32_t *bytes, unsigned count, unsigned mapped)
{
    for (unsigned i = 0; i < count; ++i) {
        const rlvk_buf *b = buffers[i];
        uintptr_t base = (uintptr_t)b->map;
        if (!b->buffer || !b->memory || !bytes[i] || b->size != bytes[i] || b->capacity < b->size ||
            b->allocation < b->capacity || (i < mapped && !base) || (base & 3) || b->allocation > UINTPTR_MAX - base)
            return "FAST unit buffer extent";
        for (unsigned k = 0; k < i; ++k) {
            const rlvk_buf *a = buffers[k];
            uintptr_t other = (uintptr_t)a->map;
            if (a->buffer == b->buffer || a->memory == b->memory ||
                (base && other && base < other + a->allocation && other < base + b->allocation))
                return "FAST unit buffer alias";
        }
    }
    return NULL;
}

const char *rl_fast_unit_reset(const rl_fast_bindings *plan, const rlvk_buf buffers[4])
{
    if (plan->count != 4)
        return "FAST unit binding count";
    const rlvk_buf *all[] = { buffers, buffers + 1, buffers + 2, buffers + 3 };
    const char *why = disjoint(all, plan->bytes, 4, 4);
    if (why)
        return why;
    for (unsigned i = 0; i < 4; ++i)
        memset(buffers[i].map, 0, plan->bytes[i]);
    return NULL;
}

const char *rl_fast_unit_staging(const rl_fast_picture_sizes *plan, const rlvk_buf *reader, const rlvk_buf *upload,
                                 const rlvk_buf *readback, const rlvk_buf *abi, const rlvk_buf *dummy)
{
    const rlvk_buf *all[] = { reader, upload, readback, abi, dummy };
    const uint32_t bytes[] = { plan->reader, plan->target, plan->target, plan->abi, plan->dummy };
    const char *why = disjoint(all, bytes, 5, 4);
    if (why)
        return why;
    memset(upload->map, 0, plan->target);
    memset(readback->map, 0, plan->target);
    return NULL;
}
