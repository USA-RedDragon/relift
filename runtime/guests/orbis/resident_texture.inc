/** @file resident_texture.inc
 * @brief Retain only the inputs of successful sampled-image uploads. Read
 * records include the original guest spans, including mip tails and DCC
 * pages, before any detiling or expansion. No mapped guest pointer escapes.
 */

typedef struct texture_read {
    uint64_t address, size;
} texture_read;

typedef struct texture_capture {
    bool (*read)(uint64_t, void *, size_t);
    resident_texture *entry;
    size_t limit;
} texture_capture;

/** @brief PM4 read callbacks have no opaque argument. The synchronous
 * walker owns the processor and performs all guest reads on its thread. */
static _Thread_local texture_capture *capturing;

static void drop_texture(const rlvk_dev *v, resident_texture *t)
{
    if (!t)
        return;
    if (t->image) {
        t->destroy_view((VkDevice)(uintptr_t)v->device, t->view, NULL);
        v->vkDestroyImage(v->device, (rlvk_handle)t->image, NULL);
        v->vkFreeMemory(v->device, (rlvk_handle)t->memory, NULL);
    }
    free(t->source);
    free(t);
}

static void evict_texture(draw_spare *s)
{
    resident_texture *t = s->textures[--s->texture_count];
    s->texture_charge -= t->charge;
    drop_texture(s->v, t);
}

static void clear_textures(draw_spare *s)
{
    while (s->texture_count)
        evict_texture(s);
}

static void save_textures(draw_spare *s, draw_job *j)
{
    for (unsigned i = 0; i < j->sampler_count; i++) {
        resident_texture *t = j->textures[i];
        if (!t)
            continue;
        if (!t->image) {
            unsigned image = SAMPLED + i;
            t->image = j->image[image];
            t->view = j->view[image];
            t->memory = j->memory[image];
            t->destroy_view = j->DestroyImageView;
            j->image[image] = 0;
            j->view[image] = 0;
            j->memory[image] = 0;
        }
        j->textures[i] = NULL;
        while (s->texture_count == TEXTURE_SLOTS || s->texture_charge > TEXTURE_BUDGET - t->charge)
            evict_texture(s);
        memmove(s->textures + 1, s->textures, s->texture_count * sizeof *s->textures);
        s->textures[0] = t;
        s->texture_count++;
        s->texture_charge += t->charge;
    }
}

static bool capture_read(uint64_t address, void *dst, size_t size)
{
    texture_capture *c = capturing;
    if (!c)
        return false;
    bool ok = c->read(address, dst, size);
    resident_texture *t = c->entry;
    if (!t)
        return ok;
    texture_read r = { address, size };
    size_t need = t->used + sizeof r + size;
    if (ok && size && size <= 65536 && need <= c->limit) {
        if (need > t->capacity) {
            size_t capacity = need + need / 2;
            if (capacity > c->limit)
                capacity = c->limit;
            uint8_t *bytes = realloc(t->source, capacity);
            if (bytes) {
                t->source = bytes;
                t->capacity = capacity;
            }
        }
        if (need <= t->capacity) {
            memcpy(t->source + t->used, &r, sizeof r);
            memcpy(t->source + t->used + sizeof r, dst, size);
            t->used = need;
            return true;
        }
    }
    drop_texture(NULL, t);
    c->entry = NULL;
    return ok;
}

static void begin_capture(texture_capture *c, rl_orbis_pm4 *p, draw_job *j, const rl_orbis_texture *sample)
{
    if (capturing || !sample->combined || sample->internal_zero || !p->read ||
        j->capture_bytes >= TEXTURE_BUDGET - sizeof(resident_texture))
        return;
    c->entry = calloc(1, sizeof *c->entry);
    if (!c->entry)
        return;
    memcpy(&c->entry->key, sample, sizeof *sample);
    c->limit = TEXTURE_BUDGET - j->capture_bytes - sizeof *c->entry;
    c->read = p->read;
    capturing = c;
    p->read = capture_read;
}

static void end_capture(texture_capture *c, rl_orbis_pm4 *p, draw_job *j, unsigned slot)
{
    if (capturing != c)
        return;
    p->read = c->read;
    capturing = NULL;
    resident_texture *t = c->entry;
    if (!t || !t->used) {
        drop_texture(j->v, t);
        return;
    }
    t->charge = sizeof *t + t->capacity;
    j->capture_bytes += t->charge;
    j->textures[slot] = t;
}

static bool matches_source(const rl_orbis_pm4 *p, const resident_texture *t)
{
    uint8_t *scratch = malloc(65536);
    if (!scratch)
        return false;
    size_t at = 0;
    while (at < t->used) {
        texture_read r;
        memcpy(&r, t->source + at, sizeof r);
        at += sizeof r;
        if (!p->read(r.address, scratch, r.size) || memcmp(scratch, t->source + at, r.size))
            break;
        at += r.size;
    }
    free(scratch);
    return at == t->used;
}

static bool take_texture(const rl_orbis_pm4 *p, draw_job *j, unsigned slot, const rl_orbis_texture *sample)
{
    draw_spare *s = p->draw_spare;
    if (!s || j->v != s->v || !sample->combined || !p->read)
        return false;
    for (unsigned i = 0; i < s->texture_count; i++) {
        resident_texture *t = s->textures[i];
        if (memcmp(&t->key, sample, sizeof *sample))
            continue;
        s->texture_count--;
        memmove(s->textures + i, s->textures + i + 1, (s->texture_count - i) * sizeof *s->textures);
        s->texture_charge -= t->charge;
        if (!matches_source(p, t)) {
            drop_texture(s->v, t);
            return false;
        }
        j->textures[slot] = t;
        return true;
    }
    return false;
}
