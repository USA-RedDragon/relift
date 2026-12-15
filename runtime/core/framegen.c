/**
 * @file framegen.c
 * @brief Frame generation (framegen.h): the timing of a set, the motion field ring written at the upscaler call and
 * the made frames recorded by the presenter.
 */
#include "framegen.h"

#include "core.h"
#include "ffx.h"
#include "ffxfi.h"
#include "post_data.h"
#include "scenein.h"

#include <relift/frame.h>
#include <relift/settings.h>

#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------------------------------ timing */

int64_t rl_fg_display_period(int64_t frame, int64_t refresh, uint32_t shown, bool variable)
{
    if (variable || frame <= 0 || refresh <= 0)
        return 0;
    if (shown > 1 && frame <= refresh * RL_FG_MADE_MAX)
        return refresh;
    return rl_fg_period(frame, refresh, shown);
}

bool rl_fg_tracks_ready(int64_t queued, int64_t shown, int64_t refresh)
{
    if (refresh <= 0 || shown < refresh || shown > 50000000 || llabs(queued - shown) > refresh / 10)
        return false;
    int64_t rem = shown % refresh;
    return rem > refresh / 6 && rem < refresh - refresh / 6;
}

int64_t rl_fg_period(int64_t frame, int64_t refresh, uint32_t shown)
{
    if (frame <= 0 || refresh <= 0 || !shown)
        return 0;
    /* Without interpolation never ask for more pictures than the game delivers. Ignore rounding
     * at integer ratios (including 59.94 vs 60). Otherwise pick the closer output rate. */
    int64_t target = frame / shown;
    int64_t ticks = target / refresh;
    if (!ticks)
        return refresh;
    int64_t rem = target - ticks * refresh;
    /* Within 0.5% of a tie prefer two refreshes over either one or three. */
    int64_t delta = rem * (2 * ticks + 1) - ticks * refresh;
    if (shown == 1 ? rem > target / 200 : delta > (ticks == 1 ? -target : target) / 200)
        ticks++;
    return ticks * refresh;
}

uint32_t rl_fg_grid(int64_t *next, int64_t now, int64_t gap, int64_t period, int64_t *due, float *phase)
{
    if (period <= 0 || gap <= 0)
        return 0;
    int64_t start = now - gap;
    if (!*next || *next <= start)
        *next = start + period;
    /* Don't issue a burst of catch-up work after a stall. */
    if (now - *next >= RL_FG_MADE_MAX * period)
        *next = now;
    uint32_t n = 0;
    while (*next <= now) {
        due[n] = *next;
        phase[n++] = (float)(*next - start) / (float)gap;
        *next += period;
    }
    return n;
}

uint32_t rl_fg_shown(uint32_t choice, int64_t frame_ns, int64_t refresh_ns)
{
    if (choice >= 2 && choice < RL_FG_CHOICES)
        return choice;
    if (choice != RL_FG_AUTO || frame_ns <= 0)
        return 1;
    if (refresh_ns <= 0)
        refresh_ns = 16666667;
    int64_t n = (frame_ns + refresh_ns / 2) / refresh_ns;
    return n < 1 ? 1 : n > (int64_t)RL_FG_MADE_MAX + 1 ? RL_FG_MADE_MAX + 1 : (uint32_t)n;
}

int64_t rl_fg_lead(int64_t frame_ns, uint32_t shown)
{
    return shown > 1 && frame_ns > 0 ? frame_ns * (int64_t)(shown - 1) / (int64_t)shown : 0;
}

void rl_fg_dues(int64_t last, int64_t now, int64_t lead, uint32_t shown, int64_t *due)
{
    for (uint32_t k = 0; k < shown; k++)
        due[k] = last + (now - last) * (int64_t)(k + 1) / (int64_t)shown + lead;
}

int64_t rl_fg_smooth(int64_t avg, int64_t sample)
{
    sample = sample < 2000000 ? 2000000 : sample > 100000000 ? 100000000 : sample;
    return avg <= 0 ? sample : avg + (sample - avg) / 8;
}

/* ------------------------------------------------------------------------------------------------ stats */

#define STATS_NS 5000000000ll
#define INTERVALS 4096u

static struct {
    pthread_mutex_t mu;
    int64_t since, last_queued;
    uint64_t made, game, on_time, skipped;
    const char *skip_why;
    uint32_t n;
    int32_t gap_us[INTERVALS];
} S = { .mu = PTHREAD_MUTEX_INITIALIZER };

static int cmp_i32(const void *a, const void *b)
{
    int32_t x = *(const int32_t *)a, y = *(const int32_t *)b;
    return (x > y) - (x < y);
}

static void stats_flush(int64_t now)
{
    double secs = (double)(now - S.since) / 1e9;
    uint64_t total = S.made + S.game;
    if (total && secs > 0) {
        qsort(S.gap_us, S.n, sizeof S.gap_us[0], cmp_i32);
        double p50 = S.n ? S.gap_us[S.n / 2] / 1000.0 : 0, p90 = S.n ? S.gap_us[S.n * 9 / 10] / 1000.0 : 0,
               p99 = S.n ? S.gap_us[S.n * 99 / 100] / 1000.0 : 0;
        rl_log(RL_LOG_INFO, "present",
               "frame generation: %.1f presents/s (%.1f made, %.1f game), %llu game frames without made frames%s%s, "
               "present interval p50 %.2f p90 %.2f p99 %.2f ms, %.0f%% within 1 ms of due",
               total / secs, S.made / secs, S.game / secs, (unsigned long long)S.skipped, S.skip_why ? ": last " : "",
               S.skip_why ? S.skip_why : "", p50, p90, p99, 100.0 * (double)S.on_time / (double)total);
    }
    S.since = now;
    S.made = S.game = S.on_time = S.skipped = 0;
    S.skip_why = NULL;
    S.n = 0;
}

void rl_fg_note_present(bool made, int64_t due, int64_t queued)
{
    pthread_mutex_lock(&S.mu);
    if (!S.since)
        S.since = queued;
    if (S.last_queued && S.n < INTERVALS) {
        int64_t gap = (queued - S.last_queued) / 1000;
        S.gap_us[S.n++] = gap > INT32_MAX ? INT32_MAX : (int32_t)gap;
    }
    S.last_queued = queued;
    if (made)
        S.made++;
    else
        S.game++;
    if (due > 0 && llabs(queued - due) <= 1000000)
        S.on_time++;
    if (queued - S.since >= STATS_NS)
        stats_flush(queued);
    pthread_mutex_unlock(&S.mu);
}

void rl_fg_note_skip(const char *why)
{
    pthread_mutex_lock(&S.mu);
    S.skipped++;
    S.skip_why = why;
    pthread_mutex_unlock(&S.mu);
}

/* ------------------------------------------------------------------------------------------------ GPU state */

#define RING 6u
#define RECORDS 32u
#define CB_STRIDE 256u
#define GRAVE 16u
#define MUTABLE_EXTENDED 0x108u
/** @brief Guest frames a capture's descriptors live: the presenter never runs further behind than its slots. */
#define CAP_FRAMES 6u

/** @brief fg_field.comp's Params, std140. */
typedef struct cb_field {
    int32_t origin[2], size[2];
    float scale[2], unjitter[2];
    int32_t morigin[2], msize[2];
    int32_t flags, pad[3];
} cb_field;

/** @brief fg_splat.comp's Params, std140. */
typedef struct cb_splat {
    int32_t size[2];
    float t;
    int32_t mode;
} cb_splat;

/** @brief fg_resolve.comp's Params, std140. */
typedef struct cb_resolve {
    int32_t size[2], fsize[2];
    float rect[4];
    float t;
    int32_t flags, pad[2];
} cb_resolve;

static const rl_ffx_bind g_field_binds[] = {
    { 0, 0, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    { 0, 1, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    { 0, 2, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
    { 0, 3, RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER },
};
static const rl_ffx_bind g_splat_binds[] = {
    { 0, 0, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    { 0, 1, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
    { 0, 2, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
    { 0, 3, RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER },
};
static const rl_ffx_bind g_resolve_binds[] = {
    { 0, 0, RLVK_DESCRIPTOR_TYPE_SAMPLER },       { 0, 1, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    { 0, 2, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE }, { 0, 3, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    { 0, 4, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE }, { 0, 5, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    { 0, 6, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE }, { 0, 7, RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER },
};

static const rl_ffx_bind g_flow_binds[] = {
    { 0, 0, RLVK_DESCRIPTOR_TYPE_SAMPLER },       { 0, 1, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    { 0, 2, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE }, { 0, 3, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
    { 0, 4, RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER },
};

/** @brief fg_flow.comp's Params, std140. */
typedef struct cb_flow {
    int32_t fsize[2], size[2];
} cb_flow;

/** @brief One motion field of the ring: its image (as large as the largest render size seen), the frame's part. */
typedef struct field {
    rl_ffx_image im;
    uint32_t cap_w, cap_h, w, h;
    uint64_t number;
    float rect[4];
    bool reset, fresh;
    /** @brief The upscaler's output when it was captured (RELIFT_FG_HUDLESS=upscaler): the frame before its UI. */
    rl_ffx_image hudless;
    uint32_t hl_w, hl_h;
    bool has_hudless;
} field;

/** @brief A uniform buffer and descriptor pool used by one side. */
typedef struct side {
    rlvk_handle pool, cb, cb_memory;
    uint32_t used;
} side;

/** @brief A made frame's image: the frame's format, mutable, with a UNORM storage view. */
typedef struct made_image {
    rlvk_handle image, memory, view;
    uint32_t w, h;
    int32_t format;
} made_image;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

static struct {
    bool started, failed;
    rl_post_device dev;
    rl_ffx_vk vk;
    rl_ffx_pipeline field_pipe, splat_pipe, resolve_pipe, flow_pipe;
    /** @brief The optical flow's field (rl_fg_make with RL_FG_FLOW). */
    field flow;
    rlvk_handle sampler;
    field ring[RING];
    uint64_t number;
    float prev_jitter[2];
    /** @brief The capture side's constants and sets, one per guest frame of the last CAP_FRAMES (reset on reuse). */
    side caps[CAP_FRAMES], mk;
    uint64_t cap_frame[CAP_FRAMES];
    /** @brief The camera motion passes for captures made from a detected camera, one per guest frame as caps. */
    rl_scenein *scene[CAP_FRAMES];
    rl_ffx_image key, mid;
    uint32_t key_w, key_h;
    bool key_fresh;
    made_image made[RL_FG_MADE_MAX];
    /**
     * @brief Views the last make read (the game frames, and the field's nearness as depth), destroyed at the next
     * (after the presenter's fence).
     */
    rlvk_handle views[3];
    /** @brief FidelityFX frame interpolation, its output (RGBA16F, blitted into the made frame) and a zero field. */
    rl_ffxfi *fi;
    bool fi_failed;
    rl_ffx_image fi_out, zero;
    uint32_t fi_out_w, fi_out_h, zero_w, zero_h;
    /** @brief The current and previous HUD-less frames in the presented frames' format, as FidelityFX compares them. */
    made_image hl[2];
    /** @brief The game frame the last FidelityFX make ended on, and whether it was made from optical flow alone. */
    uint64_t fi_last_cur;
    bool fi_last_flow;
    /** @brief Field images replaced while captures may still read them, freed GRAVE captures later. */
    rl_ffx_image grave[RING];
    uint64_t grave_at[RING];
} G;

static bool side_new(side *s)
{
    rlvk_descriptor_pool_size ps[4] = {
        { RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, RECORDS * 5 },
        { RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, RECORDS * 2 },
        { RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, RECORDS },
        { RLVK_DESCRIPTOR_TYPE_SAMPLER, RECORDS },
    };
    rlvk_descriptor_pool_create_info dp = {
        .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = RECORDS, .poolSizeCount = 4, .pPoolSizes = ps
    };
    if (G.vk.vkCreateDescriptorPool(G.vk.device, &dp, NULL, &s->pool) != RLVK_SUCCESS)
        return false;
    rlvk_buffer_create_info bi = { .sType = RLVK_ST_BUFFER_CREATE_INFO,
                                   .size = CB_STRIDE * RECORDS,
                                   .usage = RLVK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | RLVK_BUFFER_USAGE_TRANSFER_DST_BIT };
    if (G.vk.vkCreateBuffer(G.vk.device, &bi, NULL, &s->cb) != RLVK_SUCCESS)
        return false;
    rlvk_memory_requirements req;
    G.vk.vkGetBufferMemoryRequirements(G.vk.device, s->cb, &req);
    return rl_ffx_bind_memory(&G.vk, &req, &s->cb_memory) &&
           G.vk.vkBindBufferMemory(G.vk.device, s->cb, s->cb_memory, 0) == RLVK_SUCCESS;
}

static void side_free(side *s)
{
    if (s->cb)
        G.vk.vkDestroyBuffer(G.vk.device, s->cb, NULL);
    if (s->cb_memory)
        G.vk.vkFreeMemory(G.vk.device, s->cb_memory, NULL);
    if (s->pool)
        G.vk.vkDestroyDescriptorPool(G.vk.device, s->pool, NULL);
    memset(s, 0, sizeof *s);
}

/** @brief Brings the pipelines up on d (lock held); false (and off for the run) when they cannot start. */
static bool start(const rl_post_device *d)
{
    if (G.started)
        return G.dev.device == d->device;
    if (G.failed)
        return false;
    G.failed = true;
    G.dev = *d;
    if (!rl_ffx_vk_load(&G.vk, d, "frame generation"))
        return false;
    rlvk_sampler_create_info si = {
        .sType = RLVK_ST_SAMPLER_CREATE_INFO,
        .magFilter = RLVK_FILTER_LINEAR,
        .minFilter = RLVK_FILTER_LINEAR,
        .addressModeU = RLVK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = RLVK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = RLVK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .maxAnisotropy = 1.0f,
    };
    if (G.vk.vkCreateSampler(G.vk.device, &si, NULL, &G.sampler) != RLVK_SUCCESS ||
        !rl_ffx_pipeline_new(&G.vk, rl_post_spv_fg_field, sizeof rl_post_spv_fg_field, g_field_binds, 4, 0, NULL, 0,
                             0, &G.field_pipe) ||
        !rl_ffx_pipeline_new(&G.vk, rl_post_spv_fg_splat, sizeof rl_post_spv_fg_splat, g_splat_binds, 4, 0, NULL, 0,
                             0, &G.splat_pipe) ||
        !rl_ffx_pipeline_new(&G.vk, rl_post_spv_fg_resolve, sizeof rl_post_spv_fg_resolve, g_resolve_binds, 8, 0,
                             NULL, 0, G.sampler, &G.resolve_pipe) ||
        !rl_ffx_pipeline_new(&G.vk, rl_post_spv_fg_flow, sizeof rl_post_spv_fg_flow, g_flow_binds, 5, 0, NULL, 0,
                             G.sampler, &G.flow_pipe) ||
        !side_new(&G.caps[0]) || !side_new(&G.caps[1]) || !side_new(&G.caps[2]) || !side_new(&G.caps[3]) ||
        !side_new(&G.caps[4]) || !side_new(&G.caps[5]) || !side_new(&G.mk)) {
        rl_log(RL_LOG_WARN, "present", "frame generation did not start: its pipelines or buffers failed");
        return false;
    }
    G.failed = false;
    G.started = true;
    rl_log(RL_LOG_INFO, "present", "frame generation: motion fields from the upscaler's inputs");
    return true;
}

/** @brief A descriptor set of p from side s, with n writes (their dstSet filled in here). */
static rlvk_handle set_of(side *s, const rl_ffx_pipeline *p, rlvk_write_descriptor_set *wr, uint32_t n)
{
    rlvk_handle set = 0;
    rlvk_descriptor_set_allocate_info da = { .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
                                             .descriptorPool = s->pool,
                                             .descriptorSetCount = 1,
                                             .pSetLayouts = &p->set_layout };
    if (G.vk.vkAllocateDescriptorSets(G.vk.device, &da, &set) != RLVK_SUCCESS)
        return 0;
    for (uint32_t i = 0; i < n; i++)
        wr[i].dstSet = set;
    G.vk.vkUpdateDescriptorSets(G.vk.device, n, wr, 0, NULL);
    return set;
}

static rlvk_write_descriptor_set img_write(uint32_t binding, int32_t type, const rlvk_descriptor_image_info *ii)
{
    return (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                                        .dstBinding = binding,
                                        .descriptorCount = 1,
                                        .descriptorType = type,
                                        .pImageInfo = ii };
}

static rlvk_write_descriptor_set cb_write(uint32_t binding, const rlvk_descriptor_buffer_info *bi)
{
    return (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                                        .dstBinding = binding,
                                        .descriptorCount = 1,
                                        .descriptorType = RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                        .pBufferInfo = bi };
}

static void to_layout(uint64_t cmd, rlvk_handle image, int32_t from, int32_t to, uint32_t src_access, uint32_t dst_access)
{
    const uint32_t stages = RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | RLVK_PIPELINE_STAGE_TRANSFER_BIT;
    rlvk_image_memory_barrier ib = { .sType = RLVK_ST_IMAGE_MEMORY_BARRIER,
                                     .srcAccessMask = src_access,
                                     .dstAccessMask = dst_access,
                                     .oldLayout = from,
                                     .newLayout = to,
                                     .srcQueueFamilyIndex = (uint32_t)RLVK_QUEUE_FAMILY_IGNORED,
                                     .dstQueueFamilyIndex = (uint32_t)RLVK_QUEUE_FAMILY_IGNORED,
                                     .image = image,
                                     .subresourceRange = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    G.vk.vkCmdPipelineBarrier(cmd, stages, stages, 0, 0, NULL, 0, NULL, 1, &ib);
}

static const uint32_t RW = RLVK_ACCESS_SHADER_READ_BIT | RLVK_ACCESS_SHADER_WRITE_BIT;

/** @brief Writes constants c (n bytes) at the side's next record and barriers them; the offset, or ~0u when full. */
static uint32_t constants(side *s, uint64_t cmd, const void *c, uint32_t n)
{
    if (s->used == RECORDS)
        return ~0u;
    uint32_t off = s->used++ * CB_STRIDE;
    G.vk.vkCmdUpdateBuffer(cmd, s->cb, off, n, c);
    rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_TRANSFER_BIT | RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                   RW | RLVK_ACCESS_TRANSFER_WRITE_BIT, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                   RW | RLVK_ACCESS_UNIFORM_READ_BIT);
    return off;
}

static void dispatch(uint64_t cmd, const rl_ffx_pipeline *p, rlvk_handle set, uint32_t w, uint32_t h)
{
    G.vk.vkCmdBindPipeline(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, p->pipe);
    G.vk.vkCmdBindDescriptorSets(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, p->layout, 0, 1, &set, 0, NULL);
    G.vk.vkCmdDispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
}

static void bury(rl_ffx_image *im)
{
    for (uint32_t i = 0; i < RING; i++)
        if (!G.grave[i].image) {
            G.grave[i] = *im;
            G.grave_at[i] = G.number;
            memset(im, 0, sizeof *im);
            return;
        }
    rl_ffx_image_free(&G.vk, im);
}

static void dig(bool all)
{
    for (uint32_t i = 0; i < RING; i++)
        if (G.grave[i].image && (all || G.number >= G.grave_at[i] + GRAVE))
            rl_ffx_image_free(&G.vk, &G.grave[i]);
}

/* ------------------------------------------------------------------------------------------------ capture */

/**
 * @brief Whether the upscaler's output is kept as the frame without its UI (RELIFT_FG_HUDLESS=upscaler): right for a
 * game that draws only its UI after the upscaler, wrong for one that also runs post effects there (FidelityFX then
 * takes every changed pixel for UI and shows the new frame).
 */
static bool hudless_wanted(void)
{
    const char *e = getenv("RELIFT_FG_HUDLESS");
    return e && !strcmp(e, "upscaler");
}

/** @brief Copies in's output rectangle (the upscaler's output, general layout) into f's HUD-less image (RGBA16F). */
static void keep_hudless(uint64_t cmd, field *f, const rl_upscale_inputs *in)
{
    f->has_hudless = false;
    uint32_t w = in->out_rect.width, h = in->out_rect.height;
    if (!in->out.image || !w || !h)
        return;
    if (!f->hudless.image || f->hl_w != w || f->hl_h != h) {
        if (f->hudless.image)
            bury(&f->hudless);
        f->hl_w = f->hl_h = 0;
        if (!rl_ffx_image_new(&G.vk, RLVK_FORMAT_R16G16B16A16_SFLOAT, w, h, 1, &f->hudless)) {
            rl_ffx_image_free(&G.vk, &f->hudless);
            return;
        }
        f->hl_w = w;
        f->hl_h = h;
        to_layout(cmd, f->hudless.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 0, RW);
    }
    rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | RLVK_PIPELINE_STAGE_TRANSFER_BIT,
                   RW | RLVK_ACCESS_TRANSFER_WRITE_BIT, RLVK_PIPELINE_STAGE_TRANSFER_BIT,
                   RLVK_ACCESS_TRANSFER_READ_BIT | RLVK_ACCESS_TRANSFER_WRITE_BIT);
    rlvk_image_blit b = { .srcSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, in->out.level, in->out.layer, 1 },
                          .srcOffsets = { { (int32_t)in->out_rect.x, (int32_t)in->out_rect.y, 0 },
                                          { (int32_t)(in->out_rect.x + w), (int32_t)(in->out_rect.y + h), 1 } },
                          .dstSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                          .dstOffsets = { { 0, 0, 0 }, { (int32_t)w, (int32_t)h, 1 } } };
    G.vk.vkCmdBlitImage(cmd, in->out.image, RLVK_IMAGE_LAYOUT_GENERAL, f->hudless.image, RLVK_IMAGE_LAYOUT_GENERAL, 1,
                        &b, RLVK_FILTER_NEAREST);
    rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_TRANSFER_BIT, RLVK_ACCESS_TRANSFER_WRITE_BIT,
                   RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | RLVK_PIPELINE_STAGE_TRANSFER_BIT,
                   RW | RLVK_ACCESS_TRANSFER_READ_BIT);
    f->has_hudless = true;
}

/** @brief This guest frame's capture side (lock held, started): the one of CAP_FRAMES frames ago, reset. */
static side *cap_side(void)
{
    uint64_t f = rl_frame_count();
    uint32_t i = (uint32_t)(f % CAP_FRAMES);
    if (G.cap_frame[i] != f + 1) {
        G.vk.vkResetDescriptorPool(G.vk.device, G.caps[i].pool, 0);
        G.caps[i].used = 0;
        rl_scenein_retire(G.scene[i]);
        G.cap_frame[i] = f + 1;
    }
    return &G.caps[i];
}

void rl_fg_capture(const rl_post_device *d, uint64_t cmd, const rl_upscale_inputs *in)
{
    if (!d || !cmd || !in || rl_setting_enum("video.frame_generation") == RL_FG_OFF)
        return;
    bool motion = in->motion.handle != 0, depth = in->depth.handle != 0;
    uint32_t rw = in->in.width, rh = in->in.height;
    if (!motion || !rw || !rh || !in->out.width || !in->out.height)
        return;
    pthread_mutex_lock(&g_mu);
    side *cap = start(d) ? cap_side() : NULL;
    if (!cap || cap->used + 1 > RECORDS) {
        pthread_mutex_unlock(&g_mu);
        return;
    }
    dig(false);
    uint64_t number = G.number + 1;
    field *f = &G.ring[number % RING];
    if (f->cap_w < rw || f->cap_h < rh) {
        if (f->im.image)
            bury(&f->im);
        f->cap_w = f->cap_h = 0;
        if (!rl_ffx_image_new(&G.vk, RLVK_FORMAT_R16G16B16A16_SFLOAT, rw, rh, 1, &f->im)) {
            rl_ffx_image_free(&G.vk, &f->im);
            pthread_mutex_unlock(&g_mu);
            return;
        }
        f->cap_w = rw;
        f->cap_h = rh;
        f->fresh = true;
    }
    if (f->fresh) {
        to_layout(cmd, f->im.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 0, RW);
        f->fresh = false;
    }
    cb_field c = {
        .origin = { (int32_t)in->in.x, (int32_t)in->in.y },
        .size = { (int32_t)rw, (int32_t)rh },
        .scale = { in->motion_scale[0], in->motion_scale[1] },
        .morigin = { (int32_t)in->out_rect.x, (int32_t)in->out_rect.y },
        .msize = { (int32_t)in->out_rect.width, (int32_t)in->out_rect.height },
        .flags = (in->motion_display_size ? 1 : 0) | (in->depth_inverted ? 2 : 0) | (depth ? 4 : 0) | (motion ? 8 : 0),
    };
    if (in->motion_jittered && !in->reset) {
        c.unjitter[0] = G.prev_jitter[0] - in->jitter[0];
        c.unjitter[1] = G.prev_jitter[1] - in->jitter[1];
    }
    G.prev_jitter[0] = in->jitter[0];
    G.prev_jitter[1] = in->jitter[1];
    uint32_t off = constants(cap, cmd, &c, sizeof c);
    rlvk_descriptor_image_info ii[3] = {
        { .imageView = motion ? in->motion.handle : in->depth.handle, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
        { .imageView = depth ? in->depth.handle : in->motion.handle, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
        { .imageView = f->im.view, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
    };
    rlvk_descriptor_buffer_info bi = { .buffer = cap->cb, .offset = off, .range = sizeof c };
    rlvk_write_descriptor_set wr[4] = { img_write(0, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii[0]),
                                        img_write(1, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii[1]),
                                        img_write(2, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii[2]), cb_write(3, &bi) };
    rlvk_handle set = set_of(cap, &G.field_pipe, wr, 4);
    if (!set) {
        pthread_mutex_unlock(&g_mu);
        return;
    }
    dispatch(cmd, &G.field_pipe, set, rw, rh);
    rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RW,
                   RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | RLVK_PIPELINE_STAGE_TRANSFER_BIT,
                   RW | RLVK_ACCESS_TRANSFER_READ_BIT);
    if (hudless_wanted() && !in->camera_motion)
        keep_hudless(cmd, f, in);
    else
        f->has_hudless = false;
    f->w = rw;
    f->h = rh;
    f->reset = in->reset;
    f->rect[0] = (float)in->out_rect.x / (float)in->out.width;
    f->rect[1] = (float)in->out_rect.y / (float)in->out.height;
    f->rect[2] = (float)in->out_rect.width / (float)in->out.width;
    f->rect[3] = (float)in->out_rect.height / (float)in->out.height;
    f->number = number;
    __atomic_store_n(&G.number, number, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_mu);
}

bool rl_fg_capture_camera(const rl_post_device *d, uint64_t cmd, const rl_upscale_inputs *in)
{
    if (!d || !cmd || !in || !in->depth.handle || !in->camera_motion ||
        rl_setting_enum("video.frame_generation") == RL_FG_OFF)
        return false;
    pthread_mutex_lock(&g_mu);
    bool ok = start(d);
    rl_scenein *sc = NULL;
    if (ok) {
        (void)cap_side();
        uint32_t i = (uint32_t)(rl_frame_count() % CAP_FRAMES);
        if (!G.scene[i])
            G.scene[i] = rl_scenein_new(d);
        sc = G.scene[i];
    }
    pthread_mutex_unlock(&g_mu);
    rl_upscale_inputs staged;
    if (!sc || !rl_scenein_before(sc, cmd, in, &staged, false) || !staged.motion.handle)
        return false;
    uint64_t before = rl_fg_latest();
    rl_fg_capture(d, cmd, &staged);
    return rl_fg_latest() != before;
}

void rl_fg_capture_retire(void)
{
    pthread_mutex_lock(&g_mu);
    /* Each guest frame's captures have their own pool, reset when the frame CAP_FRAMES later takes it. */
    pthread_mutex_unlock(&g_mu);
}

bool rl_fg_flow_allowed(void)
{
    const char *e = getenv("RELIFT_FG_FLOW");
    return !(e && !strcmp(e, "0"));
}

/** @brief Whether relift's own interpolator (fg_splat, fg_resolve, fg_flow) makes the frames: RELIFT_FG_LEGACY=1. */
static bool legacy(void)
{
    const char *e = getenv("RELIFT_FG_LEGACY");
    return e && !strcmp(e, "1");
}

uint32_t rl_fg_most(void) { return legacy() ? RL_FG_MADE_MAX + 1 : 2; }

bool rl_fg_wanted(void) { return rl_setting_enum("video.frame_generation") != RL_FG_OFF; }

uint64_t rl_fg_latest(void) { return __atomic_load_n(&G.number, __ATOMIC_ACQUIRE); }

/* ------------------------------------------------------------------------------------------------ make */

static bool made_fit(made_image *m, uint32_t w, uint32_t h, int32_t format)
{
    if (m->image && m->w == w && m->h == h && m->format == format)
        return true;
    if (m->view)
        G.vk.vkDestroyImageView(G.vk.device, m->view, NULL);
    if (m->image)
        G.vk.vkDestroyImage(G.vk.device, m->image, NULL);
    if (m->memory)
        G.vk.vkFreeMemory(G.vk.device, m->memory, NULL);
    memset(m, 0, sizeof *m);
    rlvk_image_create_info ci = {
        .sType = RLVK_ST_IMAGE_CREATE_INFO,
        .flags = MUTABLE_EXTENDED,
        .imageType = RLVK_IMAGE_TYPE_2D,
        .format = format,
        .extent = { w, h, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = RLVK_SAMPLE_COUNT_1_BIT,
        .tiling = RLVK_IMAGE_TILING_OPTIMAL,
        .usage = RLVK_IMAGE_USAGE_STORAGE_BIT | RLVK_IMAGE_USAGE_TRANSFER_SRC_BIT | RLVK_IMAGE_USAGE_SAMPLED_BIT |
                 RLVK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .initialLayout = RLVK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (G.vk.vkCreateImage(G.vk.device, &ci, NULL, &m->image) != RLVK_SUCCESS)
        return false;
    rlvk_memory_requirements req;
    G.vk.vkGetImageMemoryRequirements(G.vk.device, m->image, &req);
    if (!rl_ffx_bind_memory(&G.vk, &req, &m->memory) ||
        G.vk.vkBindImageMemory(G.vk.device, m->image, m->memory, 0) != RLVK_SUCCESS ||
        !(m->view = rl_ffx_view(&G.vk, m->image, RLVK_FORMAT_R8G8B8A8_UNORM, 0, 1)))
        return false;
    m->w = w;
    m->h = h;
    m->format = format;
    return true;
}

static void drop_views(void)
{
    for (uint32_t i = 0; i < 3; i++)
        if (G.views[i]) {
            G.vk.vkDestroyImageView(G.vk.device, G.views[i], NULL);
            G.views[i] = 0;
        }
}

void rl_fg_prepare(const rl_post_device *d)
{
    if (!d)
        return;
    pthread_mutex_lock(&g_mu);
    (void)start(d);
    pthread_mutex_unlock(&g_mu);
}

/** @brief Makes *im w by h (RGBA16F) when its size differs; *fresh when it was made (its layout undefined). */
static bool fit_image(rl_ffx_image *im, uint32_t *iw, uint32_t *ih, uint32_t w, uint32_t h, bool *fresh)
{
    if (im->image && *iw == w && *ih == h)
        return true;
    rl_ffx_image_free(&G.vk, im);
    *iw = *ih = 0;
    if (!rl_ffx_image_new(&G.vk, RLVK_FORMAT_R16G16B16A16_SFLOAT, w, h, 1, im))
        return false;
    *iw = w;
    *ih = h;
    *fresh = true;
    return true;
}

/**
 * @brief Makes *m a sampled image of format, w by h, with a view of it (a transfer destination); keeps it when it fits.
 */
static bool plain_fit(made_image *m, uint32_t w, uint32_t h, int32_t format)
{
    if (m->image && m->w == w && m->h == h && m->format == format)
        return true;
    if (m->view)
        G.vk.vkDestroyImageView(G.vk.device, m->view, NULL);
    if (m->image)
        G.vk.vkDestroyImage(G.vk.device, m->image, NULL);
    if (m->memory)
        G.vk.vkFreeMemory(G.vk.device, m->memory, NULL);
    memset(m, 0, sizeof *m);
    rlvk_image_create_info ci = {
        .sType = RLVK_ST_IMAGE_CREATE_INFO,
        .imageType = RLVK_IMAGE_TYPE_2D,
        .format = format,
        .extent = { w, h, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = RLVK_SAMPLE_COUNT_1_BIT,
        .tiling = RLVK_IMAGE_TILING_OPTIMAL,
        .usage = RLVK_IMAGE_USAGE_SAMPLED_BIT | RLVK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .initialLayout = RLVK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (G.vk.vkCreateImage(G.vk.device, &ci, NULL, &m->image) != RLVK_SUCCESS)
        return false;
    rlvk_memory_requirements req;
    G.vk.vkGetImageMemoryRequirements(G.vk.device, m->image, &req);
    if (!rl_ffx_bind_memory(&G.vk, &req, &m->memory) ||
        G.vk.vkBindImageMemory(G.vk.device, m->image, m->memory, 0) != RLVK_SUCCESS ||
        !(m->view = rl_ffx_view(&G.vk, m->image, format, 0, 1)))
        return false;
    m->w = w;
    m->h = h;
    m->format = format;
    return true;
}

/** @brief Blits src (general layout, w by h) into dst (its own format, left in the general layout). */
static void blit_into(uint64_t cmd, rlvk_handle src, const made_image *dst)
{
    to_layout(cmd, dst->image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 0, RLVK_ACCESS_TRANSFER_WRITE_BIT);
    rlvk_image_blit b = { .srcSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                          .srcOffsets = { { 0, 0, 0 }, { (int32_t)dst->w, (int32_t)dst->h, 1 } },
                          .dstSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                          .dstOffsets = { { 0, 0, 0 }, { (int32_t)dst->w, (int32_t)dst->h, 1 } } };
    G.vk.vkCmdBlitImage(cmd, src, RLVK_IMAGE_LAYOUT_GENERAL, dst->image, RLVK_IMAGE_LAYOUT_GENERAL, 1, &b,
                        RLVK_FILTER_NEAREST);
}

/** @brief A view of the field image whose red is the field's nearness (its blue), as FidelityFX reads depth. */
static rlvk_handle nearness_view(rlvk_handle image)
{
    rlvk_image_view_create_info vi = {
        .sType = RLVK_ST_IMAGE_VIEW_CREATE_INFO,
        .image = image,
        .viewType = RLVK_IMAGE_VIEW_TYPE_2D,
        .format = RLVK_FORMAT_R16G16B16A16_SFLOAT,
        .components = { 5 /* VK_COMPONENT_SWIZZLE_B */, 0, 0, 0 },
        .subresourceRange = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    rlvk_handle v = 0;
    return G.vk.vkCreateImageView(G.vk.device, &vi, NULL, &v) == RLVK_SUCCESS ? v : 0;
}

/**
 * @brief rl_fg_make with FidelityFX frame interpolation (lock held, started, views dropped): the field (or, for optical
 * flow alone, a zero field) as the game's motion and nearness, prev and cur bound as they are; the frame half-way is
 * blitted into the first made image (the blit encodes sRGB), and each out[k] is the nearest of prev, it and cur.
 */
static bool ffx_make(uint64_t cmd, const field *f, bool flow, const rl_fg_frame *prev, const rl_fg_frame *cur,
                     uint32_t made, const float *phase, uint64_t out[RL_FG_MADE_MAX])
{
    if (!G.fi && !G.fi_failed) {
        G.fi = rl_ffxfi_new(&G.dev);
        G.fi_failed = !G.fi;
        if (G.fi)
            rl_log(RL_LOG_INFO, "present", "frame generation: FidelityFX frame interpolation, motion from %s",
                   rl_ffxfi_has_optical_flow(G.fi) ? "the game or relift's camera search, and FidelityFX optical flow"
                                                   : "the game or relift's camera search only (no optical flow: "
                                                     "this GPU's subgroups are not 32 or 64 wide)");
    }
    if (!G.fi)
        return false;
    rl_ffxfi_retire(G.fi);
    bool out_fresh = false, zero_fresh = false;
    if (!fit_image(&G.fi_out, &G.fi_out_w, &G.fi_out_h, cur->width, cur->height, &out_fresh) ||
        (flow && !fit_image(&G.zero, &G.zero_w, &G.zero_h, cur->width, cur->height, &zero_fresh)) ||
        !made_fit(&G.made[0], cur->width, cur->height, cur->format))
        return false;
    const rl_ffx_image *motion = flow ? &G.zero : &f->im;
    uint32_t rw = flow ? cur->width : f->w, rh = flow ? cur->height : f->h;
    G.views[0] = rl_ffx_view(&G.vk, prev->image, prev->format, 0, 1);
    G.views[1] = rl_ffx_view(&G.vk, cur->image, cur->format, 0, 1);
    G.views[2] = nearness_view(motion->image);
    if (!G.views[0] || !G.views[1] || !G.views[2])
        return false;
    if (out_fresh)
        to_layout(cmd, G.fi_out.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 0, RW);
    if (zero_fresh) {
        to_layout(cmd, G.zero.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 0,
                  RLVK_ACCESS_TRANSFER_WRITE_BIT);
        rl_ffx_clear(&G.vk, cmd, G.zero.image, 0.0f, 0.0f);
        rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_TRANSFER_BIT, RLVK_ACCESS_TRANSFER_WRITE_BIT,
                       RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RW);
    }
    const uint32_t rd = RLVK_ACCESS_TRANSFER_READ_BIT;
    to_layout(cmd, prev->image, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, RLVK_IMAGE_LAYOUT_GENERAL, rd,
              RLVK_ACCESS_SHADER_READ_BIT);
    to_layout(cmd, cur->image, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, RLVK_IMAGE_LAYOUT_GENERAL, rd,
              RLVK_ACCESS_SHADER_READ_BIT);
    rl_ffxfi_prepare_in pin = {
        .depth = { .handle = G.views[2], .width = rw, .height = rh },
        .motion = { .handle = motion->view, .width = rw, .height = rh },
        .render_w = rw,
        .render_h = rh,
        .display_w = cur->width,
        .display_h = cur->height,
        .motion_scale = { (float)rw, (float)rh },
        .depth_inverted = true,
    };
    /* The frames without their UI, where the upscaler's output was kept for this field and the one before. */
    const field *pf = flow ? NULL : &G.ring[(f->number - 1) % RING];
    bool hudless = !flow && f->has_hudless && pf->number + 1 == f->number && pf->has_hudless &&
                   f->hl_w == cur->width && f->hl_h == cur->height && pf->hl_w == cur->width && pf->hl_h == cur->height;
    bool continuous = G.fi_last_cur == prev->image && G.fi_last_flow == flow;
    rl_ffxfi_frame_in fin = {
        .color = { .handle = G.views[1], .width = cur->width, .height = cur->height, .image = cur->image,
                   .format = cur->format },
        .previous = { .handle = G.views[0], .width = prev->width, .height = prev->height },
        .out = { .handle = G.fi_out.view, .width = cur->width, .height = cur->height, .image = G.fi_out.image,
                 .format = RLVK_FORMAT_R16G16B16A16_SFLOAT },
        .rect_x = flow ? 0 : (uint32_t)lroundf(f->rect[0] * (float)cur->width),
        .rect_y = flow ? 0 : (uint32_t)lroundf(f->rect[1] * (float)cur->height),
        .rect_w = flow ? 0 : (uint32_t)lroundf(f->rect[2] * (float)cur->width),
        .rect_h = flow ? 0 : (uint32_t)lroundf(f->rect[3] * (float)cur->height),
        .camera_near = 0.1f,
        .camera_far = 10000.0f,
        .fov_y = 1.0471976f,
        .frame_ms = 1000.0f / 60.0f,
        .reset = !continuous,
    };
    /* FidelityFX keeps the present frame wherever it differs at all from the HUD-less one, and judges each channel
     * alone (a channel at 0 in both counts as fully changed): both must be in one format, as its API asks. */
    if (hudless && plain_fit(&G.hl[0], cur->width, cur->height, cur->format) &&
        plain_fit(&G.hl[1], cur->width, cur->height, cur->format)) {
        blit_into(cmd, f->hudless.image, &G.hl[0]);
        blit_into(cmd, pf->hudless.image, &G.hl[1]);
        rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_TRANSFER_BIT, RLVK_ACCESS_TRANSFER_WRITE_BIT,
                       RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | RLVK_PIPELINE_STAGE_TRANSFER_BIT,
                       RLVK_ACCESS_SHADER_READ_BIT | RLVK_ACCESS_TRANSFER_READ_BIT);
        fin.hudless = (rl_upscale_image){ .handle = G.hl[0].view, .width = cur->width, .height = cur->height,
                                          .image = G.hl[0].image, .format = cur->format };
        fin.previous = (rl_upscale_image){ .handle = G.hl[1].view, .width = cur->width, .height = cur->height };
    }
    hudless = fin.hudless.handle != 0;
    /* FidelityFX keeps the frame before as history (its optical flow's luminance among it) and makes nothing on a
     * reset dispatch: when the chain is broken, a reset dispatch on prev first gives it that history. */
    bool ok = true;
    if (!continuous) {
        rl_ffxfi_frame_in prime = fin;
        prime.color = (rl_upscale_image){ .handle = G.views[0], .width = prev->width, .height = prev->height };
        prime.hudless = hudless ? fin.previous : (rl_upscale_image){ 0 };
        prime.previous = hudless ? fin.previous : prime.color;
        prime.reset = true;
        ok = rl_ffxfi_prepare(G.fi, cmd, &pin) && rl_ffxfi_dispatch(G.fi, cmd, &prime);
        fin.reset = false;
    }
    ok = ok && rl_ffxfi_prepare(G.fi, cmd, &pin) && rl_ffxfi_dispatch(G.fi, cmd, &fin);
    to_layout(cmd, prev->image, RLVK_IMAGE_LAYOUT_GENERAL, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              RLVK_ACCESS_SHADER_READ_BIT, rd);
    to_layout(cmd, cur->image, RLVK_IMAGE_LAYOUT_GENERAL, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              RLVK_ACCESS_SHADER_READ_BIT, rd);
    G.fi_last_cur = ok ? cur->image : 0;
    G.fi_last_flow = flow;
    if (!ok)
        return false;
    made_image *m = &G.made[0];
    rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RW, RLVK_PIPELINE_STAGE_TRANSFER_BIT, rd);
    to_layout(cmd, m->image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
              RLVK_ACCESS_TRANSFER_WRITE_BIT);
    rlvk_image_blit b = { .srcSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                          .srcOffsets = { { 0, 0, 0 }, { (int32_t)cur->width, (int32_t)cur->height, 1 } },
                          .dstSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                          .dstOffsets = { { 0, 0, 0 }, { (int32_t)cur->width, (int32_t)cur->height, 1 } } };
    G.vk.vkCmdBlitImage(cmd, G.fi_out.image, RLVK_IMAGE_LAYOUT_GENERAL, m->image, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        1, &b, RLVK_FILTER_NEAREST);
    to_layout(cmd, m->image, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              RLVK_ACCESS_TRANSFER_WRITE_BIT, rd);
    to_layout(cmd, G.fi_out.image, RLVK_IMAGE_LAYOUT_GENERAL, RLVK_IMAGE_LAYOUT_GENERAL, rd, RW);
    /* FidelityFX makes the frame at 1/2 only: a sample at another phase shows the nearest of the frame before, that
     * one and the new frame. */
    for (uint32_t k = 0; k < made; k++) {
        float t = phase ? phase[k] : (float)(k + 1) / (float)(made + 1);
        out[k] = t < 0.25f ? prev->image : t >= 0.75f ? cur->image : m->image;
    }
    return true;
}

bool rl_fg_make(const rl_post_device *dev, uint64_t cmd, uint64_t number, const rl_fg_frame *prev,
                const rl_fg_frame *cur, uint32_t made, const float *phase, uint64_t out[RL_FG_MADE_MAX])
{
    if (!dev || !cmd || !prev || !cur || !made || made > RL_FG_MADE_MAX || !number)
        return false;
    uint64_t device = dev->device;
    pthread_mutex_lock(&g_mu);
    bool ok = false, flow = number == RL_FG_FLOW;
    if (flow && !G.started)
        (void)start(dev);
    field *f = flow ? &G.flow : &G.ring[number % RING];
    if (!legacy()) {
        if (G.started && G.dev.device == device && (flow || (f->number == number && !f->reset && f->w)) &&
            prev->width == cur->width && prev->height == cur->height && prev->format == cur->format) {
            drop_views();
            ok = ffx_make(cmd, f, flow, prev, cur, made, phase, out);
        }
        pthread_mutex_unlock(&g_mu);
        return ok;
    }
    if (flow && G.started && G.dev.device == device) {
        uint32_t fw = (cur->width + 31) / 32, fh = (cur->height + 31) / 32;
        if (f->cap_w != fw || f->cap_h != fh) {
            rl_ffx_image_free(&G.vk, &f->im);
            f->cap_w = f->cap_h = 0;
            if (!rl_ffx_image_new(&G.vk, RLVK_FORMAT_R16G16B16A16_SFLOAT, fw, fh, 1, &f->im))
                goto out;
            f->cap_w = fw;
            f->cap_h = fh;
            f->fresh = true;
        }
        f->w = fw;
        f->h = fh;
        f->number = number;
        f->reset = false;
        f->rect[0] = f->rect[1] = 0;
        f->rect[2] = f->rect[3] = 1;
    }
    if (!G.started || G.dev.device != device || f->number != number || f->reset || !f->w ||
        prev->width != cur->width || prev->height != cur->height || prev->format != cur->format)
        goto out;
    drop_views();
    G.vk.vkResetDescriptorPool(G.vk.device, G.mk.pool, 0);
    G.mk.used = 0;
    /* The key has a row past the field: its texel (0, field height) counts the field's unknown texels (fg_splat). */
    if (G.key_w < f->w || G.key_h < f->h + 1) {
        rl_ffx_image_free(&G.vk, &G.key);
        rl_ffx_image_free(&G.vk, &G.mid);
        G.key_w = G.key_h = 0;
        if (!rl_ffx_image_new(&G.vk, RLVK_FORMAT_R32_UINT, f->w, f->h + 1, 1, &G.key) ||
            !rl_ffx_image_new(&G.vk, RLVK_FORMAT_R16G16_SFLOAT, f->w, f->h, 1, &G.mid))
            goto out;
        G.key_w = f->w;
        G.key_h = f->h + 1;
        G.key_fresh = true;
    }
    for (uint32_t k = 0; k < made; k++)
        if (!made_fit(&G.made[k], cur->width, cur->height, cur->format))
            goto out;
    G.views[0] = rl_ffx_view(&G.vk, prev->image, prev->format, 0, 1);
    G.views[1] = rl_ffx_view(&G.vk, cur->image, cur->format, 0, 1);
    if (!G.views[0] || !G.views[1])
        goto out;
    if (G.key_fresh) {
        to_layout(cmd, G.key.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 0, RW);
        to_layout(cmd, G.mid.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 0, RW);
        G.key_fresh = false;
    }
    const uint32_t rd = RLVK_ACCESS_TRANSFER_READ_BIT;
    to_layout(cmd, prev->image, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, RLVK_IMAGE_LAYOUT_GENERAL, rd,
              RLVK_ACCESS_SHADER_READ_BIT);
    to_layout(cmd, cur->image, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, RLVK_IMAGE_LAYOUT_GENERAL, rd,
              RLVK_ACCESS_SHADER_READ_BIT);
    if (flow) {
        if (f->fresh) {
            to_layout(cmd, f->im.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 0, RW);
            f->fresh = false;
        }
        cb_flow c = { .fsize = { (int32_t)f->w, (int32_t)f->h }, .size = { (int32_t)cur->width, (int32_t)cur->height } };
        uint32_t off = constants(&G.mk, cmd, &c, sizeof c);
        if (off == ~0u)
            goto out;
        rlvk_descriptor_image_info ii[3] = {
            { .imageView = G.views[0], .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
            { .imageView = G.views[1], .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
            { .imageView = f->im.view, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
        };
        rlvk_descriptor_buffer_info bi = { .buffer = G.mk.cb, .offset = off, .range = sizeof c };
        rlvk_write_descriptor_set wr[4] = { img_write(1, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii[0]),
                                            img_write(2, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii[1]),
                                            img_write(3, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii[2]), cb_write(4, &bi) };
        rlvk_handle set = set_of(&G.mk, &G.flow_pipe, wr, 4);
        if (!set)
            goto out;
        dispatch(cmd, &G.flow_pipe, set, f->w, f->h);
        rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RW, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       RW);
    }
    bool srgb = cur->format == RLVK_FORMAT_R8G8B8A8_SRGB || cur->format == 50 /* B8G8R8A8_SRGB */;
    for (uint32_t k = 0; k < made; k++) {
        float t = phase ? phase[k] : (float)(k + 1) / (float)(made + 1);
        made_image *m = &G.made[k];
        to_layout(cmd, m->image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 0, RW);
        G.vk.vkCmdClearColorImage(cmd, G.key.image, RLVK_IMAGE_LAYOUT_GENERAL, (uint32_t[4]){ 0 }, 1,
                                  &(rlvk_image_subresource_range){ RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });
        rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_TRANSFER_BIT, RLVK_ACCESS_TRANSFER_WRITE_BIT,
                       RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RW);
        rlvk_descriptor_image_info fi = { .imageView = f->im.view, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL };
        rlvk_descriptor_image_info ki = { .imageView = G.key.view, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL };
        rlvk_descriptor_image_info mi = { .imageView = G.mid.view, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL };
        for (int32_t mode = 0; mode < 2; mode++) {
            cb_splat c = { .size = { (int32_t)f->w, (int32_t)f->h }, .t = t, .mode = mode };
            uint32_t off = constants(&G.mk, cmd, &c, sizeof c);
            if (off == ~0u)
                goto out;
            rlvk_descriptor_buffer_info bi = { .buffer = G.mk.cb, .offset = off, .range = sizeof c };
            rlvk_write_descriptor_set wr[4] = { img_write(0, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &fi),
                                                img_write(1, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ki),
                                                img_write(2, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &mi), cb_write(3, &bi) };
            rlvk_handle set = set_of(&G.mk, &G.splat_pipe, wr, 4);
            if (!set)
                goto out;
            dispatch(cmd, &G.splat_pipe, set, f->w, f->h);
            rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RW, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           RW);
        }
        cb_resolve c = { .size = { (int32_t)cur->width, (int32_t)cur->height },
                         .fsize = { (int32_t)f->w, (int32_t)f->h },
                         .rect = { f->rect[0], f->rect[1], f->rect[2], f->rect[3] },
                         .t = t,
                         .flags = srgb ? 1 : 0 };
        uint32_t off = constants(&G.mk, cmd, &c, sizeof c);
        if (off == ~0u)
            goto out;
        rlvk_descriptor_image_info ii[6] = {
            { .imageView = G.views[0], .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
            { .imageView = G.views[1], .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
            fi,
            ki,
            mi,
            { .imageView = m->view, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
        };
        rlvk_descriptor_buffer_info bi = { .buffer = G.mk.cb, .offset = off, .range = sizeof c };
        rlvk_write_descriptor_set wr[7] = {
            img_write(1, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii[0]), img_write(2, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii[1]),
            img_write(3, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii[2]), img_write(4, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii[3]),
            img_write(5, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii[4]), img_write(6, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii[5]),
            cb_write(7, &bi),
        };
        rlvk_handle set = set_of(&G.mk, &G.resolve_pipe, wr, 7);
        if (!set)
            goto out;
        dispatch(cmd, &G.resolve_pipe, set, cur->width, cur->height);
        rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RW,
                       RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | RLVK_PIPELINE_STAGE_TRANSFER_BIT,
                       RW | RLVK_ACCESS_TRANSFER_WRITE_BIT);
        to_layout(cmd, m->image, RLVK_IMAGE_LAYOUT_GENERAL, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  RLVK_ACCESS_SHADER_WRITE_BIT, rd);
        out[k] = m->image;
    }
    to_layout(cmd, prev->image, RLVK_IMAGE_LAYOUT_GENERAL, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              RLVK_ACCESS_SHADER_READ_BIT, rd);
    to_layout(cmd, cur->image, RLVK_IMAGE_LAYOUT_GENERAL, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              RLVK_ACCESS_SHADER_READ_BIT, rd);
    ok = true;
out:
    pthread_mutex_unlock(&g_mu);
    return ok;
}

void rl_fg_reset(void)
{
    pthread_mutex_lock(&g_mu);
    if (G.started) {
        drop_views();
        for (uint32_t i = 0; i < RING; i++)
            rl_ffx_image_free(&G.vk, &G.ring[i].im), rl_ffx_image_free(&G.vk, &G.ring[i].hudless);
        dig(true);
        rl_ffx_image_free(&G.vk, &G.key);
        rl_ffx_image_free(&G.vk, &G.mid);
        for (uint32_t k = 0; k < RL_FG_MADE_MAX; k++) {
            made_image *m = &G.made[k];
            if (m->view)
                G.vk.vkDestroyImageView(G.vk.device, m->view, NULL);
            if (m->image)
                G.vk.vkDestroyImage(G.vk.device, m->image, NULL);
            if (m->memory)
                G.vk.vkFreeMemory(G.vk.device, m->memory, NULL);
        }
        for (uint32_t i = 0; i < CAP_FRAMES; i++) {
            side_free(&G.caps[i]);
            rl_scenein_free(G.scene[i]);
        }
        side_free(&G.mk);
        rl_ffx_pipeline_free(&G.vk, &G.field_pipe);
        rl_ffx_pipeline_free(&G.vk, &G.splat_pipe);
        rl_ffx_pipeline_free(&G.vk, &G.resolve_pipe);
        rl_ffx_pipeline_free(&G.vk, &G.flow_pipe);
        rl_ffx_image_free(&G.vk, &G.flow.im);
        rl_ffxfi_free(G.fi);
        rl_ffx_image_free(&G.vk, &G.fi_out);
        rl_ffx_image_free(&G.vk, &G.zero);
        for (uint32_t i = 0; i < 2; i++) {
            if (G.hl[i].view)
                G.vk.vkDestroyImageView(G.vk.device, G.hl[i].view, NULL);
            if (G.hl[i].image)
                G.vk.vkDestroyImage(G.vk.device, G.hl[i].image, NULL);
            if (G.hl[i].memory)
                G.vk.vkFreeMemory(G.vk.device, G.hl[i].memory, NULL);
        }
        if (G.sampler)
            G.vk.vkDestroySampler(G.vk.device, G.sampler, NULL);
    }
    memset(&G, 0, sizeof G);
    pthread_mutex_unlock(&g_mu);
}
