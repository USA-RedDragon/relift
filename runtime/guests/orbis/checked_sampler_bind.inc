typedef struct sampler_reader {
    const rl_ps_sampler_frame *frame;
    uint32_t issued;
} sampler_reader;

static bool sampler_read_word(const void *data, uint32_t id, uint32_t *out)
{
    const sampler_reader *reader = data;
    const rl_ps_sampler_frame *f = reader->frame;
    if (id < 33)
        return false;
    unsigned site = (id - 33) / RL_PS_WORD_LIMIT, word = (id - 33) % RL_PS_WORD_LIMIT;
    if (site >= f->program->site_count || !rl_ps_has_site(f->answered, site))
        return false;
    const rl_ps_answer *answer = &f->answers[site];
    if (answer->request.attempt >= reader->issued || word >= answer->request.words ||
        answer->request.version != f->version)
        return false;
    *out = answer->data[word];
    return true;
}

static const char *sampler_frame(const rl_ps_sampler_table *table, const rl_ps_sampler_frame *f, unsigned slot)
{
    if (!table || !f || !f->program || !f->program->recipes || !f->program->sites || !f->answers ||
        !f->epoch || !f->attempt || f->attempt > RL_PS_REPEATS || !f->program->site_count ||
        f->program->site_count > RL_PS_BATCH_SITES)
        return "PS sampler inputs";
    if (f->program->count > RL_PS_DESC_LIMIT || f->program->count > f->capacity || slot >= f->program->count)
        return "PS sampler table full";
    if (table->program && (table->program != f->program || table->epoch != f->epoch ||
                           table->version != f->version || table->attempt > f->attempt))
        return "PS sampler stale frame";
    const rl_ps_sampler_recipe *recipe = &f->program->recipes[slot];
    if (!recipe->eval || !rl_ps_desc_valid_op(recipe->op) || rl_ps_desc_load(recipe->op) ||
        recipe->binding != image_binding(slot) || recipe->image.site >= f->program->site_count ||
        recipe->image.first > RL_PS_WORD_LIMIT - 8)
        return "PS sampler recipe";
    for (unsigned i = 1; i < f->program->count; ++i)
        if (f->program->recipes[i].node <= f->program->recipes[i - 1].node)
            return "PS sampler node order";
    return NULL;
}

static bool sampler_answers(const rl_ps_sampler_frame *f)
{
    /** @brief Empty v2 report checks all resident issue records without granting a new demand. */
    static const uint32_t empty[1 + 12 * RL_PS_BATCH_SITES] = { 2 };
    const rl_ps_sampler_program *p = f->program;
    size_t n = rl_ps_batch_sizes(p->site_count).request_words;
    rl_ps_batch batch = p->math ?
        rl_ps_batch_math(empty, n, p->sites, p->site_count, f->epoch, f->attempt, f->answered, f->attempt,
                         f->answers, p->math) :
        rl_ps_batch_roots(empty, n, p->sites, p->site_count, f->epoch, f->attempt, f->answered, f->attempt, f->answers);
    return rl_ps_batch_complete(&batch);
}

const char *rl_ps_sampler_prepare(rl_ps_sampler_table *table, const rl_ps_sampler_frame *f, unsigned slot,
                                  const rl_ps_request *q, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                                  const rl_orbis_pm4_draw *d, rl_ps_desc_image *out)
{
    const char *stop = sampler_frame(table, f, slot);
    if (stop)
        return stop;
    if (!out || !p || !k || !d || p->error[0] || p->profile != &rl_orbis_pm4_gfx10 || !p->ordered_memory)
        return "PS sampler requires ordered GFX10 targets";
    const rl_ps_sampler_recipe *recipe = &f->program->recipes[slot];
    rl_ps_sampler_slot *entry = &table->slots[slot];
    if (!q || q->claimed != 1 || q->kind != RL_PS_NEED_DESCRIPTOR || q->site != recipe->node ||
        (((uint64_t)q->epoch_hi << 32) | q->epoch_lo) != f->epoch || q->attempt >= f->attempt ||
        (entry->source.epoch ? q->attempt != entry->demand : q->attempt + 1 != f->attempt) ||
        q->root || q->version || q->offset || q->lo || q->hi || q->words)
        return "PS sampler demand";
    if (!sampler_answers(f))
        return "PS sampler stale answer";
    sampler_reader reader = { f, q->attempt };
    rl_ps_desc_image image = { .source = { .epoch = f->epoch, .attempt = f->attempt,
                                          .version = f->version, .op = recipe->op } };
    uint32_t id = 33 + RL_PS_WORD_LIMIT * recipe->image.site + recipe->image.first;
    for (unsigned i = 0; i < 8; ++i)
        if (!sampler_read_word(&reader, id + i, image.source.words + i))
            return "PS sampler missing image";
    if (!recipe->eval(&reader, sampler_read_word, image.source.words + 8))
        return "PS sampler missing word";
    if (entry->source.epoch && memcmp(entry->source.words, image.source.words, sizeof image.source.words))
        return "PS sampler changed result";
    if (!prepare_descriptor_image(p, k, d, image, out))
        return p->error[0] ? p->error : "PS sampler unsupported image";
    table->program = f->program;
    table->epoch = f->epoch;
    table->version = f->version;
    table->attempt = f->attempt;
    entry->source = image.source;
    entry->image = out;
    entry->demand = q->attempt;
    return NULL;
}

static const char *sampler_create(rl_ps_sampler_table *table, rl_ps_sampler_slot *entry, const rlvk_dev *v)
{
    const rl_orbis_texture *t = &entry->image->texture;
    if (t->anisotropy > 1) {
        VkPhysicalDeviceProperties props;
        PFN_vkGetPhysicalDeviceProperties get = (PFN_vkGetPhysicalDeviceProperties)(uintptr_t)
            v->gipa(v->instance, "vkGetPhysicalDeviceProperties");
        if (!get || !sampler_anisotropy)
            return "PS sampler anisotropy unavailable";
        get((VkPhysicalDevice)(uintptr_t)v->phys, &props);
        if (t->anisotropy > props.limits.maxSamplerAnisotropy)
            return "PS sampler maxSamplerAnisotropy";
    }
    PFN_vkCreateSampler create = (PFN_vkCreateSampler)DRAW_PROC(v, CreateSampler);
    if (!create || !DRAW_PROC(v, DestroySampler))
        return "PS sampler Vulkan procedures";
    VkSamplerCreateInfo info = draw_sampler_info(t);
    VkSampler sampler = 0;
    if (rl_vkdev_result(create((VkDevice)(uintptr_t)v->device, &info, NULL, &sampler)) || !sampler)
        return "PS sampler Vulkan creation";
    table->device = v;
    entry->sampler = (rlvk_handle)sampler;
    ++table->created;
    return NULL;
}

const char *rl_ps_sampler_bind(rl_ps_sampler_table *table, const rl_ps_sampler_frame *f, unsigned slot,
                               const rl_ps_desc_pin *pin, const rlvk_dev *v, rlvk_handle set, rl_ps_desc_row *out)
{
    const char *stop = sampler_frame(table, f, slot);
    if (stop)
        return stop;
    rl_ps_sampler_slot *entry = &table->slots[slot];
    const rl_ps_sampler_recipe *recipe = &f->program->recipes[slot];
    if (!out || !pin || !pin->pair.view || pin->pair.sampler || pin->image != entry->image ||
        !rl_ps_desc_prepared(pin) || pin->epoch != f->epoch || pin->attempt != f->attempt ||
        pin->version != f->version || pin->op != recipe->op || entry->source.attempt != f->attempt ||
        memcmp(entry->source.words, pin->words, sizeof pin->words))
        return "PS sampler stale view";
    if (!set || !v || !v->device || !v->vkUpdateDescriptorSets || !v->vkGetDeviceProcAddr || !v->gipa ||
        (table->device && table->device != v) || rl_vkdev_lost())
        return "PS sampler device";
    if (!entry->sampler) {
        stop = sampler_create(table, entry, v);
        if (stop)
            return stop;
    }
    rlvk_descriptor_image_info info = { .sampler = entry->sampler, .imageView = pin->pair.view,
        .imageLayout = RLVK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    rlvk_write_descriptor_set write = { .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = set,
        .dstBinding = recipe->binding, .descriptorType = RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = 1, .pImageInfo = &info };
    v->vkUpdateDescriptorSets(v->device, 1, &write, 0, NULL);
    *out = (rl_ps_desc_row){ .binding = recipe->binding, .pair = { pin->pair.view, entry->sampler }, .image = pin->image };
    rl_ps_desc_write(out->record, RL_PS_DESC_READY, f->epoch, f->attempt, recipe->node, f->version);
    memcpy(out->record + 6, pin->words, sizeof pin->words);
    return NULL;
}

void rl_ps_sampler_end(rl_ps_sampler_table *table)
{
    const rlvk_dev *v = table->device;
    if (v) {
        PFN_vkDestroySampler release = (PFN_vkDestroySampler)DRAW_PROC(v, DestroySampler);
        for (unsigned i = 0; i < RL_PS_DESC_LIMIT; ++i)
            if (table->slots[i].sampler)
                release((VkDevice)(uintptr_t)v->device, (VkSampler)table->slots[i].sampler, NULL);
    }
    *table = (rl_ps_sampler_table){ 0 };
}
