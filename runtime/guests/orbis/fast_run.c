/** @file fast_run.c
 * @brief Detached consumer of fast_entry, fast_ranges, fast_slots and fast_commit. */
#include "fast_unit_draw_internal.h"
#include "fast_unit_run_internal.h"
#include "fast_unit_resources.h"
#include "compute.h"
#include "orbis_int.h"
#include "unchanged.h"
#include "vkdev.h"
#include "vkg_types.h"
#include <stdlib.h>
#include <string.h>

enum { BANK_BYTES = (8020 + 31464) * 4 + 9077744 + 24149444, PREFIX = 48, ROW = 66 };

typedef struct {
    rlvk_retired retired;
    const rlvk_dev *v;
    rlvk_buf buf[5];
    rl_fast_bindings plan;
    rlvk_handle sets[2], layout, pipeline, descriptors, commands, fence;
} fast_job;

/** @brief Borrow either a point match or the checked unit projection.
 * A non-null group always comes from the unit preflight. */
typedef struct {
    const rl_fast_candidate *candidate;
    const rl_fast_variant *variant;
    const rl_orbis_fast_launch *launch;
    const rl_fast_wave *const *wave;
    const rl_fast_unit_group *unit;
    const rl_fast_unit_pin *pin;
    bool store;
} fast_request;

static const char *publication(const rl_fast_candidate *c, bool store)
{
    uint32_t params = c->link_key[2], clip = c->link_key[1], abi = c->publication_abi;
    const uint32_t zero[9] = { 0 };
    static const struct {
        uint32_t header, first, last;
    } layout[] = {
        [1] = { 901, 0, 0 },
        [2] = { 910, 0, 9 },
        [3] = { 914, 10, 32 }
    };
    if (!abi || abi >= sizeof layout / sizeof layout[0])
        return "FAST publication version";
    if (abi == 1) {
        if (memcmp(c->link_key, zero, sizeof c->link_key))
            return "FAST publication key";
    } else if (params < layout[abi].first || params > layout[abi].last || (!params && !clip) ||
               (clip && clip != 1 && clip != 15) || c->link_key[0] != abi) {
        return "FAST publication version";
    }
    uint32_t words = layout[abi].header + 512 * (params + !!clip);
    if (abi != 3 && memcmp(c->link_extension, zero, sizeof c->link_extension))
        return "FAST publication extension";
    if (store && abi != 1)
        return "FAST store ABI";
    if (words + (store ? RL_FAST_STORE_TAIL : 0) != c->publication_words)
        return "FAST publication size";
    if (c->scratch_words != 16 + 640 * (3 + (params < 9 ? 9 : params)) + (store ? RL_FAST_STORE_SCRATCH : 0))
        return "FAST scratch size";
    return NULL;
}

static const char *shape(fast_job *j, const fast_request *m, const rl_fast_inputs *in)
{
    if (!m || !m->candidate || !m->variant || !in || !in->cancelled)
        return "FAST request";
    if (m->unit)
        return rl_fast_unit_sizes(m->pin, m->variant, in, &j->plan);
    return rl_fast_binding_sizes(m->candidate, m->variant, in, m->launch, false, &j->plan);
}

const char *rl_fast_binding_sizes(const rl_fast_candidate *c, const rl_fast_variant *variant,
                                  const rl_fast_inputs *in, const rl_orbis_fast_launch *point,
                                  bool store, rl_fast_bindings *j)
{
    *j = (rl_fast_bindings){ 0 };
    if (variant != &c->variants[0] && variant != &c->variants[1])
        return "FAST variant";
    uint32_t waves = variant->waves;
    if (!waves || waves > 2 || variant != &c->variants[waves - 1] || c->version != 1 || c->stage != 2 ||
        c->wave_size != 64 || (point && (point->wave_size != 64 || point->count != 1 || point->instances != 1)))
        return "FAST variant";
    if (c->images || c->image_capacity)
        return "FAST image bindings";
    if (c->user_count > 32 || (point && c->user_count != point->user_count) || c->entry_count > c->user_count ||
        c->omitted_count != c->user_count - c->entry_count || !c->rows || !c->row_count || c->row_count > 256)
        return "FAST entry counts";
    if (c->ranges > 64 || !in->count || in->count > (c->ranges ? c->ranges : 1))
        return "FAST range count";
    const rl_fast_layout *e = &variant->entry;
    uint32_t slots = c->entry_count > 11 ? 32 : 11, stride = 10 + slots * 2 + ROW * c->row_count;
    uint32_t end = PREFIX + stride * waves;
    if (e->version != 1u + 2u * (slots == 32) + !!c->ranges || e->indices != 10 || e->values != 10 + slots ||
        e->vectors != 10 + 2 * slots || e->stride != stride || e->ranges != end || e->images != end ||
        e->words != end + 5 * c->ranges)
        return "FAST entry layout";
    if (c->math_abi ? c->math_abi != 3 || c->math_set != 1 || c->math_binding != 2 ||
                          !in->bank.data || in->bank.count != BANK_BYTES / 4
                    : c->math_required || c->math_set || c->math_binding || in->bank.count || in->bank.data)
        return "FAST math bank";
    uint64_t previous = 0;
    for (uint32_t i = 0; i < in->count; ++i) {
        rl_fast_span s = in->span[i];
        if (s.bytes < 4 || s.bytes > 64 || (s.bytes & (s.bytes - 1)) || (s.addr & 3) ||
            s.addr < previous || s.addr > (UINT64_C(1) << 48) - s.bytes)
            return "FAST span";
        previous = s.addr + s.bytes;
        j->bytes[1] += s.bytes;
    }
    const char *why = publication(c, store);
    if (why)
        return why;
    j->count = c->math_abi ? 5 : 4;
    j->variant = variant;
    j->max_index = 64 * waves - 1;
    j->bytes[0] = e->words * 4;
    j->bytes[2] = c->publication_words * 4;
    j->bytes[3] = c->scratch_words * 4;
    j->bytes[4] = BANK_BYTES;
    return NULL;
}

static const char *pack(uint32_t *p, const fast_request *m, const rl_fast_inputs *in)
{
    const rl_fast_candidate *c = m->candidate;
    const rl_fast_layout *e = &m->variant->entry;
    uint32_t n = c->entry_count;
    uint32_t valid = n == 32 ? UINT32_MAX : (1u << n) - 1;
    uint32_t header[] = { e->version, e->words, m->variant->waves, n, 0xc0, c->row_count };
    memcpy(p + 42, header, sizeof header);
    if (c->ranges) {
        p[34] = in->count;
        p[35] = c->ranges;
        p[36] = e->ranges;
    }
    uint32_t offset = 0;
    for (uint32_t i = 0; i < in->count; ++i) {
        rl_fast_span s = in->span[i];
        uint32_t *d = p + (c->ranges ? e->ranges + 5 * i : 34);
        d[0] = (uint32_t)s.addr;
        d[1] = (uint32_t)(s.addr >> 32);
        d[2] = s.bytes;
        d[3] = 7;
        if (c->ranges)
            d[4] = offset;
        offset += s.bytes;
    }
    for (uint32_t i = 0; i < m->variant->waves; ++i) {
        const rl_fast_wave *w = m->wave[i];
        if (!w || w->index != i || w->valid != 127 || ((w->s3 >> 24) & 15) != i || w->scc > 1 ||
            !w->vectors || w->row_count != c->row_count)
            return "FAST wave";
        uint32_t *base = p + PREFIX + i * e->stride;
        uint32_t initial[] = { w->valid, i, w->s3, w->exec_lo, w->exec_hi, w->scc, w->vcc_lo, w->vcc_hi, valid, valid };
        memcpy(base, initial, sizeof initial);
        uint32_t used = 0, omitted = 0;
        bool seen[106] = { false };
        for (uint32_t k = 0; k < c->user_count; ++k) {
            uint32_t reg = c->users[k];
            if (reg > 105 || reg == 3 || seen[reg])
                return "FAST user placement";
            seen[reg] = true;
            if (used < n && reg == c->entry_users[used]) {
                base[e->indices + used] = reg;
                base[e->values + used++] = m->launch->user[k];
            } else if (omitted >= c->omitted_count || c->omitted_users[omitted++] != reg) {
                return "FAST user placement";
            }
        }
        for (uint32_t k = 0; k < c->row_count; ++k) {
            const rl_fast_vector *v = &w->vectors[k];
            rl_fast_row row = c->rows[k];
            if (row.reg > 255 || (k && row.reg <= c->rows[k - 1].reg) || !row.mask ||
                v->row.reg != row.reg || v->row.mask != row.mask)
                return "FAST vector mask";
            uint32_t *d = base + e->vectors + k * ROW;
            d[0] = (uint32_t)row.mask;
            d[1] = (uint32_t)(row.mask >> 32);
            for (unsigned lane = 0; lane < 64; ++lane)
                if (m->unit || (row.mask & (UINT64_C(1) << lane)))
                    d[2 + lane] = v->value[lane];
        }
    }
    return NULL;
}

static const char *snapshot(fast_job *j, const rl_fast_inputs *in, rl_fast_token *token)
{
    if (!rl_ps_versions_lock())
        return "FAST versions unavailable";
    const char *why = NULL;
    for (unsigned i = 0; i < in->count; ++i) {
        rl_fast_span s = in->span[i];
        token->version[i] = rl_ps_read_record_locked(s.addr, s.bytes);
        if (!token->version[i]) {
            why = "FAST span denied";
            break;
        }
    }
    uint8_t *dst = j->buf[1].map;
    for (unsigned i = 0; !why && i < in->count; ++i) {
        rl_fast_span s = in->span[i];
        if (!rl_orbis_compute_view_read_locked(s.addr, dst, s.bytes))
            why = "FAST span copy";
        dst += s.bytes;
    }
    rl_ps_versions_unlock();
    return why;
}

static const char *accept_inputs(const rl_fast_inputs *in, const rl_fast_token *token, rl_fast_token *out)
{
    if (!rl_ps_versions_lock())
        return "FAST versions unavailable";
    const char *why = NULL;
    for (unsigned i = 0; i < in->count; ++i) {
        rl_fast_span s = in->span[i];
        if (!rl_ps_read_match_locked(s.addr, s.bytes, token->version[i])) {
            why = "FAST input changed";
            break;
        }
    }
    if (atomic_load(in->cancelled))
        why = "FAST cancelled";
    if (rl_vkdev_lost())
        why = "FAST device lost";
    if (!why && out)
        *out = *token;
    rl_ps_versions_unlock();
    return why;
}

const char *rl_fast_recheck(const rl_fast_inputs *in, const rl_fast_token *token)
{
    return accept_inputs(in, token, NULL);
}

/** @brief Sanity-check the exact emitter's declarations, not arbitrary SPIR-V. */
const char *rl_fast_reflect(const rl_fast_variant *variant, unsigned count, bool unit,
                           const VkPhysicalDeviceFloatControlsProperties *fp)
{
    if (count != 4 && (count != 5 || unit))
        return "FAST binding count";
    rl_fast_words spv = variant->compute;
    if (!spv.data || spv.count < 5 || spv.count > SIZE_MAX / 4 || spv.data[0] != 0x07230203)
        return "FAST SPIR-V";
    struct {
        uint32_t id, set, binding;
        bool has_set, has_binding, storage;
    } desc[5] = { 0 };
    unsigned n = 0, mask = 0, caps = 0, modes = 0;
    uint32_t controls = 0;
    uint32_t entry = 0, local = 0;
    for (size_t i = 5; i < spv.count;) {
        const uint32_t *p = spv.data + i;
        uint32_t words = p[0] >> 16, op = p[0] & 65535;
        if (!words || words > spv.count - i)
            return "FAST SPIR-V length";
        if (op == 54)
            break;
        if (op == 17) {
            if (words != 2)
                return "FAST capability";
            if (unit && p[1] == 12)
                return "FAST unit Int64Atomics";
            if (unit && p[1] >= 4464 && p[1] <= 4467)
                caps |= 1u << (p[1] - 4464);
            switch (p[1]) {
            case 1: case 11: break;
            case 4464: if (!fp->shaderDenormPreserveFloat32) return "FAST shaderDenormPreserveFloat32"; break;
            case 4465: if (!fp->shaderDenormFlushToZeroFloat32) return "FAST shaderDenormFlushToZeroFloat32"; break;
            case 4466: if (!fp->shaderSignedZeroInfNanPreserveFloat32) return "FAST shaderSignedZeroInfNanPreserveFloat32"; break;
            case 4467: if (!fp->shaderRoundingModeRTEFloat32) return "FAST shaderRoundingModeRTEFloat32"; break;
            default: return "FAST unsupported capability";
            }
        }
        if (op == 15) {
            if (entry || words < 5 || p[1] != 5 || p[3] != 0x6e69616d || p[4] != 0)
                return "FAST compute main";
            entry = p[2];
        }
        if (unit && op == 16 && (words < 3 || p[2] != 17)) {
            if (words != 4 || p[2] < 4460 || p[2] > 4462 || p[3] != 32 || !p[1] ||
                (controls && controls != p[1]) || (modes & (1u << (p[2] - 4459))))
                return "FAST unit float controls";
            controls = p[1];
            modes |= 1u << (p[2] - 4459);
        }
        if (unit && op == 59 && words >= 4 && p[3] == 4)
            return "FAST unit shared memory";
        if (op == 16 && words >= 3 && p[2] == 17) {
            if (local || words != 6 || p[3] != variant->waves || p[4] != 1 || p[5] != 1)
                return "FAST LocalSize";
            local = p[1];
        }
        if (op == 71 && words == 4 && (p[2] == 33 || p[2] == 34)) {
            unsigned k = 0;
            while (k < n && desc[k].id != p[1])
                ++k;
            if (k == n) {
                if (n == count)
                    return "FAST extra descriptor";
                desc[n++].id = p[1];
            }
            if (p[2] == 34) {
                if (desc[k].has_set)
                    return "FAST duplicate set";
                desc[k].has_set = true;
                desc[k].set = p[3];
            } else {
                if (desc[k].has_binding)
                    return "FAST duplicate binding";
                desc[k].has_binding = true;
                desc[k].binding = p[3];
            }
        }
        if (op == 59 && words >= 4 && p[3] == 12) {
            unsigned k = 0;
            while (k < n && desc[k].id != p[2])
                ++k;
            if (k == n || desc[k].storage)
                return "FAST storage variable";
            desc[k].storage = true;
        }
        i += words;
    }
    if (unit && (caps != modes || (controls && (controls != entry || (modes & 12) != 12))))
        return "FAST unit float controls";
    if (!entry || entry != local)
        return "FAST LocalSize";
    for (unsigned i = 0; i < n; ++i) {
        if (!desc[i].storage || !desc[i].has_set || !desc[i].has_binding || desc[i].set > 1 ||
            (desc[i].set ? desc[i].binding != 2 : desc[i].binding > 3))
            return "FAST storage binding";
        mask |= 1u << (desc[i].set ? 4 : desc[i].binding);
    }
    return mask == (1u << count) - 1 ? NULL : "FAST descriptor set";
}

const char *rl_fast_compute_support(const rlvk_dev *v, const rl_fast_bindings *plan,
                                    const rl_fast_variant *variant, bool unit)
{
    if (!v || rl_vkdev_lost())
        return "FAST device";
    if (!v->gipa || !v->checked_QueueSubmit || !v->checked_WaitForFences || !v->vkCmdDispatch ||
        !v->vkCmdPipelineBarrier || !v->vkCreateComputePipelines || !v->vkCreateShaderModule ||
        !v->vkUpdateDescriptorSets || !v->vkFlushMappedMemoryRanges || !v->vkInvalidateMappedMemoryRanges)
        return "FAST device procedure";
    PFN_vkGetPhysicalDeviceProperties2 props = (PFN_vkGetPhysicalDeviceProperties2)v->gipa(v->instance, "vkGetPhysicalDeviceProperties2");
    PFN_vkGetPhysicalDeviceFeatures features = (PFN_vkGetPhysicalDeviceFeatures)v->gipa(v->instance, "vkGetPhysicalDeviceFeatures");
    if (!props || !features)
        return "FAST device queries";
    VkPhysicalDeviceFloatControlsProperties fp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FLOAT_CONTROLS_PROPERTIES };
    VkPhysicalDeviceProperties2 info = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &fp };
    VkPhysicalDeviceFeatures have = { 0 };
    props((VkPhysicalDevice)(uintptr_t)v->phys, &info);
    features((VkPhysicalDevice)(uintptr_t)v->phys, &have);
    if (info.properties.apiVersion < RLVK_API_VERSION_1_2)
        return "FAST Vulkan 1.2";
    if (!have.shaderInt64)
        return "FAST shaderInt64";
    return rl_fast_compute_limits(plan, variant, unit, &info.properties.limits, &fp);
}

const char *rl_fast_compute_limits(const rl_fast_bindings *j, const rl_fast_variant *variant, bool unit,
                                   const VkPhysicalDeviceLimits *l, const VkPhysicalDeviceFloatControlsProperties *fp)
{
    if (!variant || j->variant != variant)
        return "FAST resource variant";
    if (j->count != 4 && (unit || j->count != 5))
        return "FAST binding count";
    for (unsigned i = 0; i < 3; ++i) {
        if (!l->maxComputeWorkGroupCount[i])
            return "FAST maxComputeWorkGroupCount";
        if (l->maxComputeWorkGroupSize[i] < (i ? 1 : variant->waves))
            return "FAST maxComputeWorkGroupSize";
    }
    if (l->maxComputeWorkGroupInvocations < variant->waves)
        return "FAST maxComputeWorkGroupInvocations";
    if (!unit && l->maxComputeSharedMemorySize < 512)
        return "FAST maxComputeSharedMemorySize";
    if (!l->maxDrawIndirectCount)
        return "FAST maxDrawIndirectCount";
    if (l->maxDrawIndexedIndexValue < j->max_index)
        return "FAST maxDrawIndexedIndexValue";
    if (l->maxBoundDescriptorSets < j->count - 3)
        return "FAST maxBoundDescriptorSets";
    if (l->maxPerStageResources < j->count)
        return "FAST maxPerStageResources";
    if (l->maxPerStageDescriptorStorageBuffers < j->count)
        return "FAST maxPerStageDescriptorStorageBuffers";
    if (l->maxDescriptorSetStorageBuffers < j->count)
        return "FAST maxDescriptorSetStorageBuffers";
    for (unsigned i = 0; i < j->count; ++i)
        if (l->maxStorageBufferRange < j->bytes[i])
            return "FAST maxStorageBufferRange";
    return rl_fast_reflect(variant, j->count, unit, fp);
}

static void release_job(rlvk_retired *entry)
{
    fast_job *j = (fast_job *)entry;
    const rlvk_dev *v = j->v;
    rlvk_handle dev = v->device;
    v->vkDestroyFence(dev, j->fence, NULL);
    v->vkDestroyCommandPool(dev, j->commands, NULL);
    v->vkDestroyDescriptorPool(dev, j->descriptors, NULL);
    v->vkDestroyPipeline(dev, j->pipeline, NULL);
    v->vkDestroyPipelineLayout(dev, j->layout, NULL);
    for (unsigned i = 0; i < 2; ++i)
        v->vkDestroyDescriptorSetLayout(dev, j->sets[i], NULL);
    for (unsigned i = 0; i < j->plan.count; ++i)
        rl_vkdev_buf_free(v, &j->buf[i]);
    free(j);
}

static const char *prepare(fast_job *j, const fast_request *m, const rl_fast_inputs *in, rl_fast_token *token)
{
    const rlvk_dev *v = j->v;
    for (unsigned i = 0; i < j->plan.count; ++i) {
        uint32_t usage = RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        if (i == 2)
            usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT | RLVK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
        if (!rl_vkdev_buf_make(v, &j->buf[i], j->plan.bytes[i], usage, true, true))
            return "FAST allocation";
        if (!m->unit)
            memset(j->buf[i].map, 0, j->plan.bytes[i]);
    }
    const char *why = m->unit ? rl_fast_unit_reset(&j->plan, j->buf) : NULL;
    if (!why)
        why = pack(j->buf[0].map, m, in);
    if (why)
        return why;
    if (j->plan.count == 5)
        memcpy(j->buf[4].map, in->bank.data, BANK_BYTES);
    why = snapshot(j, in, token);
    if (why)
        return why;
    for (unsigned i = 0; i < j->plan.count; ++i) {
        if (j->buf[i].coherent)
            continue;
        rlvk_mapped_memory_range range = { .sType = RLVK_ST_MAPPED_MEMORY_RANGE,
                                           .memory = j->buf[i].memory, .size = UINT64_MAX };
        if (rl_vkdev_result(v->vkFlushMappedMemoryRanges(v->device, 1, &range)))
            return "FAST flush";
    }
    return NULL;
}

static const char *pipeline(fast_job *j, rl_fast_words spv, rlvk_handle *sets)
{
    const rlvk_dev *v = j->v;
    rlvk_handle dev = v->device, shader;
    unsigned n = j->plan.count - 3;
    rlvk_descriptor_set_layout_binding bindings[4];
    for (unsigned i = 0; i < 4; ++i)
        bindings[i] = (rlvk_descriptor_set_layout_binding){ .binding = i, .descriptorCount = 1,
            .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .stageFlags = RLVK_SHADER_STAGE_COMPUTE_BIT };
    for (unsigned i = 0; i < n; ++i) {
        rlvk_descriptor_set_layout_create_info sl = { .sType = RLVK_ST_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = i ? 1 : 4, .pBindings = i ? &bindings[2] : bindings };
        if (rl_vkdev_result(v->vkCreateDescriptorSetLayout(dev, &sl, NULL, &j->sets[i])))
            return "FAST descriptor layout";
    }
    rlvk_pipeline_layout_create_info pl = { .sType = RLVK_ST_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = n, .pSetLayouts = j->sets };
    rlvk_shader_module_create_info sm = { .sType = RLVK_ST_SHADER_MODULE_CREATE_INFO,
        .codeSize = spv.count * 4, .pCode = spv.data };
    if (rl_vkdev_result(v->vkCreatePipelineLayout(dev, &pl, NULL, &j->layout)) ||
        rl_vkdev_result(v->vkCreateShaderModule(dev, &sm, NULL, &shader)))
        return "FAST shader layout";
    rlvk_compute_pipeline_create_info cp = { .sType = RLVK_ST_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = RLVK_ST_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = RLVK_SHADER_STAGE_COMPUTE_BIT,
                   .module = shader, .pName = "main" }, .layout = j->layout, .basePipelineIndex = -1 };
    rlvk_result rc = rl_vkdev_result(v->vkCreateComputePipelines(dev, 0, 1, &cp, NULL, &j->pipeline));
    v->vkDestroyShaderModule(dev, shader, NULL);
    if (rc)
        return "FAST pipeline";
    rlvk_descriptor_pool_size ps = { .type = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = j->plan.count };
    rlvk_descriptor_pool_create_info dp = { .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = n, .poolSizeCount = 1, .pPoolSizes = &ps };
    if (rl_vkdev_result(v->vkCreateDescriptorPool(dev, &dp, NULL, &j->descriptors)))
        return "FAST descriptor pool";
    rlvk_descriptor_set_allocate_info da = { .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = j->descriptors, .descriptorSetCount = n, .pSetLayouts = j->sets };
    if (rl_vkdev_result(v->vkAllocateDescriptorSets(dev, &da, sets)))
        return "FAST descriptor allocation";
    for (unsigned i = 0; i < j->plan.count; ++i) {
        rlvk_descriptor_buffer_info info = { .buffer = j->buf[i].buffer, .range = j->plan.bytes[i] };
        rlvk_write_descriptor_set w = { .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = sets[i == 4],
            .dstBinding = i == 4 ? 2 : i, .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount = 1, .pBufferInfo = &info };
        v->vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
    }
    return NULL;
}

static const char *submit(fast_job *j, rl_fast_words spv, const atomic_bool *cancelled)
{
    const rlvk_dev *v = j->v;
    rlvk_handle dev = v->device, cmd, sets[2];
    const char *why = pipeline(j, spv, sets);
    if (why)
        return why;
    rlvk_command_pool_create_info pool = { .sType = RLVK_ST_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = v->family };
    rlvk_fence_create_info fi = { .sType = RLVK_ST_FENCE_CREATE_INFO };
    if (rl_vkdev_result(v->vkCreateCommandPool(dev, &pool, NULL, &j->commands)) ||
        rl_vkdev_result(v->vkCreateFence(dev, &fi, NULL, &j->fence)))
        return "FAST command resources";
    rlvk_command_buffer_allocate_info alloc = { .sType = RLVK_ST_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = j->commands, .level = RLVK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    rlvk_command_buffer_begin_info begin = { .sType = RLVK_ST_COMMAND_BUFFER_BEGIN_INFO,
        .flags = RLVK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (rl_vkdev_result(v->vkAllocateCommandBuffers(dev, &alloc, &cmd)) || rl_vkdev_result(v->vkBeginCommandBuffer(cmd, &begin)))
        return "FAST command begin";
    rlvk_memory_barrier barrier = { .sType = RLVK_ST_MEMORY_BARRIER, .srcAccessMask = RLVK_ACCESS_HOST_WRITE_BIT,
        .dstAccessMask = RLVK_ACCESS_SHADER_READ_BIT | RLVK_ACCESS_SHADER_WRITE_BIT };
    v->vkCmdPipelineBarrier(cmd, RLVK_PIPELINE_STAGE_HOST_BIT, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                            0, 1, &barrier, 0, NULL, 0, NULL);
    v->vkCmdBindPipeline(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, j->pipeline);
    v->vkCmdBindDescriptorSets(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, j->layout, 0, j->plan.count - 3, sets, 0, NULL);
    v->vkCmdDispatch(cmd, 1, 1, 1);
    barrier.srcAccessMask = RLVK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask = RLVK_ACCESS_HOST_READ_BIT;
    v->vkCmdPipelineBarrier(cmd, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RLVK_PIPELINE_STAGE_HOST_BIT,
                            0, 1, &barrier, 0, NULL, 0, NULL);
    if (rl_vkdev_result(v->vkEndCommandBuffer(cmd)))
        return "FAST command end";
    if (atomic_load(cancelled))
        return "FAST cancelled";
    rlvk_submit_info sub = { .sType = RLVK_ST_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    rl_vkdev_guest_queue_lock();
    rlvk_result rc = rl_vkdev_result(v->checked_QueueSubmit(v->guest_queue, 1, &sub, j->fence));
    rl_vkdev_guest_queue_unlock();
    return rc ? "FAST submit" : NULL;
}

const char *rl_fast_check_command(rl_fast_words record, uint32_t vertices, uint32_t triangles, uint32_t limit)
{
    if ((limit != 64 && limit != 128) || vertices > limit || triangles > limit || !!vertices != !!triangles)
        return "FAST allocation counts";
    const uint32_t draw[] = { triangles * 3, 1, 0, 0, 0 };
    if (!record.data || record.count < 901 || memcmp(record.data + 896, draw, sizeof draw))
        return "FAST indirect record";
    for (unsigned i = 0; i < triangles * 3; ++i)
        if (record.data[512 + i] >= vertices)
            return "FAST index";
    return NULL;
}

static const char *collect(const fast_job *j, rl_fast_token *token, rl_fast_geometry *geometry,
                           const fast_request *request)
{
    const rl_fast_unit_group *unit = request->unit;
    uint32_t h[12], issue[9] = { 0 };
    if (rl_vkdev_read_begin(j->v, &j->buf[3]))
        return "FAST scratch read";
    memcpy(h, j->buf[3].map, sizeof h);
    uint32_t position[12], param[12];
    uint32_t mask = unit ? token->candidate->link_key[3] : 0;
    const char *unit_stop = unit ? rl_fast_unit_scratch(unit, mask, param, j->buf[3].map, position) : NULL;
    if (request->store && !unit_stop) {
        const uint32_t *slots = (const uint32_t *)j->buf[3].map + 7696;
        memcpy(issue, slots, sizeof issue);
        if (issue[0] != 1)
            unit_stop = "FAST store lane zero";
        for (unsigned i = 9; i < RL_FAST_STORE_SCRATCH; ++i)
            if (slots[i])
                unit_stop = "FAST store stray lane";
    }
    rl_vkdev_read_end();
    uint32_t waves = token->variant->waves, limit = 64 * waves;
    uint32_t sent = 0, vertices = 0, triangles = 0;
    for (unsigned w = 0; w < waves; ++w) {
        if (unit && (h[w] & (1u << 11)))
            return "FAST unit arithmetic NaN";
        if (h[w])
            return w ? "FAST worker 1 fault" : "FAST worker 0 fault";
        if (h[2 + w] != 1)
            return "FAST worker END";
        if (h[4 + w] > 1 || (!h[4 + w] && (h[6 + w] || h[8 + w])))
            return "FAST allocation";
        sent += h[4 + w];
        vertices |= h[6 + w];
        triangles |= h[8 + w];
    }
    if (h[10] || h[11] != 1)
        return "FAST group status";
    if (sent != 1 || vertices > limit || triangles > limit || !!vertices != !!triangles)
        return "FAST allocation counts";
    if (unit_stop)
        return unit_stop;
    token->data = malloc(j->plan.bytes[2]);
    if (!token->data)
        return "FAST private copy";
    if (rl_vkdev_read_begin(j->v, &j->buf[2]))
        return "FAST publication read";
    memcpy(token->data, j->buf[2].map, j->plan.bytes[2]);
    rl_vkdev_read_end();
    const uint32_t *p = token->data;
    const char *why = rl_fast_check_command((rl_fast_words){ p, j->plan.bytes[2] / 4 }, vertices, triangles, limit);
    if (!why && unit)
        why = rl_fast_unit_record(unit, position, mask ? param : NULL, p);
    if (why)
        return why;
    if (request->store && (p[901] != 1 || memcmp(p + 902, issue, sizeof issue) || p[911] || p[912]))
        return "FAST store private record";
    const rl_fast_candidate *c = token->candidate;
    if ((c->publication_abi != 1 && memcmp(p + 901, c->link_key, sizeof c->link_key)) ||
        (c->publication_abi == 3 && memcmp(p + 910, c->link_extension, sizeof c->link_extension)))
        return "FAST publication key";
    if (geometry) {
        geometry->vertices = vertices;
        geometry->triangles = triangles;
    }
    token->words = c->publication_words;
    return NULL;
}

static const char *compute(const fast_request *match, const rl_fast_inputs *in, rl_fast_token *out,
                           rl_fast_geometry *geometry)
{
    if (!out)
        return "FAST result";
    *out = (rl_fast_token){ 0 };
    fast_job *j = calloc(1, sizeof *j);
    if (!j)
        return "FAST job";
    const char *why = shape(j, match, in);
    if (!why && atomic_load(in->cancelled))
        why = "FAST cancelled";
    if (!why && !rl_orbis_compute_require())
        why = "FAST compute registration";
    if (!why) {
        j->v = rl_vkdev();
        why = rl_fast_compute_support(j->v, &j->plan, match->variant, match->unit != NULL);
    }
    if (why) {
        free(j);
        return why;
    }
    rl_fast_token pending = { .candidate = match->candidate, .variant = match->variant };
    why = prepare(j, match, in, &pending);
    if (!why)
        why = submit(j, pending.variant->compute, in->cancelled);
    if (!why) {
        const rlvk_dev *v = j->v;
        if (rl_vkdev_result(v->checked_WaitForFences(v->device, 1, &j->fence, 1, UINT64_MAX))) {
            rl_vkdev_retire(&j->retired, release_job);
            return "FAST fence";
        }
        why = collect(j, &pending, geometry, match);
    }
    const rlvk_dev *device = j->v;
    rlvk_buf output = { 0 };
    if (!why && geometry) {
        output = j->buf[2];
        j->buf[2] = (rlvk_buf){ 0 };
    }
    release_job(&j->retired);
    if (!why)
        why = accept_inputs(in, &pending, out);
    if (why) {
        if (output.buffer)
            rl_vkdev_buf_free(device, &output);
        free(pending.data);
    } else if (geometry) {
        geometry->device = device;
        geometry->buffer = output;
    }
    return why;
}

const char *rl_fast_compute(const rl_fast_match *match, const rl_fast_inputs *in, rl_fast_token *out,
                            rl_fast_geometry *geometry)
{
    if (!match || !out)
        return compute(NULL, in, out, geometry);
    const fast_request request = { .candidate = match->candidate, .variant = match->variant,
        .launch = &match->launch, .wave = match->wave };
    return compute(&request, in, out, geometry);
}

const char *rl_fast_unit_compute(const rl_fast_unit_match *match, const rl_fast_unit_linked_match *linked,
                                 const rl_fast_inputs *in,
                                 rl_fast_token *out, rl_fast_geometry *geometry)
{
    if (geometry)
        *geometry = (rl_fast_geometry){ 0 };
    if (!out)
        return "FAST result";
    *out = (rl_fast_token){ 0 };
    rl_fast_wave wave;
    const char *why = rl_fast_unit_preflight(match, linked, in, &wave);
    if (why)
        return why;
    const rl_fast_wave *waves[] = { &wave };
    const fast_request request = { .candidate = &match->pin->candidate, .variant = match->variant,
        .launch = &match->snapshot.launch, .wave = waves, .unit = &match->snapshot.group,
        .pin = match->pin, .store = match->pin->adapter == RL_FAST_UNIT_STORE };
    if (request.store && !geometry)
        return "FAST store requires picture";
    rl_fast_geometry pending = { 0 };
    why = compute(&request, in, out, geometry ? &pending : NULL);
    if (!why && geometry)
        *geometry = pending;
    return why;
}

const char *rl_fast_unit_run(const rl_fast_unit_match *match, const rl_fast_inputs *in, rl_fast_token *out)
{
    return rl_fast_unit_compute(match, NULL, in, out, NULL);
}

const char *rl_fast_run(const rl_fast_match *match, const rl_fast_inputs *in, rl_fast_token *out)
{
    return rl_fast_compute(match, in, out, NULL);
}
