#include "nvn_memory.h"
/**
 * @file nvn_motion.c
 * @brief The scene's camera found in the game's own constants (relift/camfind.h), for motion without a mod: each
 * frame the scene target (the largest colour target drawn with depth) and the vertex stage's uniform banks its draws
 * share are noted; at the present those banks are kept and a grid of depth samples is read back. Two frames later,
 * every perspective 4x4 in the shared banks is checked by reprojecting the depth samples into the frame before; one
 * that holds while the camera moves is the camera. With frame generation on, each present then gets a motion field
 * from depth and that camera (rl_fg_capture_camera), unless the frame's upscaler call made one. Replay thread only.
 * RELIFT_NVN_MOTION_LOG=1 logs every check.
 */
#include "nvn_vk.h"
#include "nvn_module.h"
#include "nvn_rec.h"

#include <relift/camfind.h>
#include <relift/drawpair.h>
#include <relift/frame.h>
#include <relift/framegen.h>
#include <relift/upscale.h>

#include <relift/jitter.h>
#include <relift/sceneup.h>

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define BANK_BYTES 1024u
#define ROWS (BANK_BYTES / 16u)
#define RECORDS 3u
#define SAMPLES (RL_CAMFIND_W * RL_CAMFIND_H)
#define MIN_DRAWS 8u
#define MAX_CANDIDATES 128u
#define TOL 2e-5f
#define COPY_BYTES 512u

/** @brief One frame's scene: its banks as at its first draw, which ones its draws shared, and its depth samples. */
typedef struct record {
    bool valid;
    uint64_t frame;
    uint64_t program;
    bool banks_taken;
    /** @brief nvn_objmotion_gen while the record was the open frame's (its object motion captures' frame). */
    uint64_t om_gen;
    /** @brief The scene's render rectangle in its depth image (the viewport of its draws: a game with dynamic
     * resolution draws only part of its targets): origin x, y and size w, h. The depth samples cover it. */
    uint32_t x, y, w, h;
    /** @brief The scene's depth test keeps the greater value (reversed depth: 1 near, 0 far). */
    bool inverted;
    /** @brief How many draws made the scene (the camera snapshot is the first one's banks). */
    uint32_t scene_draws;
    /** @brief The 16-byte rows of each bank most of the scene's draws read unchanged (bit per row). */
    uint64_t shared[NVN_UBO_SLOTS];
    uint8_t bank[NVN_UBO_SLOTS][BANK_BYTES];
    uint32_t len[NVN_UBO_SLOTS];
    /** @brief Each bank's GPU address, and whether guest memory there still held the snapshot when the scene's
     * draws ended (false: the game wrote the bank while the frame replayed). */
    uint64_t addr[NVN_UBO_SLOTS];
    bool held_to_end[NVN_UBO_SLOTS];
    staging st;
    uint64_t value;
    VkFormat format;
    bool packed_d16;
    float depth[SAMPLES];
    bool have_depth;
    /** @brief The depth samples' copy is recorded: at the end of the scene's draws (a game may clear or reuse its
     * depth image for later passes before the present). */
    bool sampled;
} record;

static struct {
    /* the frame being drawn */
    vimg *color, *depth;
    float frame_ms;
    uint64_t area;
    uint32_t w, h, draws, camera_draws, compared;
    /** @brief The largest viewport the scene's draws used, in the depth image (x0, y0, x1, y1), and its area. */
    uint32_t vp[4];
    uint64_t vp_area;
    /** @brief The scene's draws are going on (the next draw elsewhere ends them), and their depth tests: greater or
     * less. */
    bool in_scene;
    uint32_t greater, less;
    uint64_t addr[NVN_UBO_SLOTS];
    /** @brief Per bank and row: draws that read the row as at the snapshot, and draws that did not. */
    uint16_t same[NVN_UBO_SLOTS][ROWS], differ[NVN_UBO_SLOTS][ROWS];
    /** @brief Rows still worth comparing (a row that differed in 8 draws and a third of them stops). */
    uint64_t live[NVN_UBO_SLOTS];
    record *cur;
    /* the frames before */
    record rec[RECORDS];
    uint64_t frames;
    /* the camera found: bank, offset, flags; votes for and against */
    bool found;
    uint32_t bank, off, flags;
    uint64_t program, last_program;
    /** @brief The camera's matrix when it was found: the kind it must keep (rl_camfind_same_kind). */
    float ref[16];
    nvn_camera_votes votes;
    double spent_ns, worker_ns, last_score, last_still;
    uint64_t search_epoch, busy_skips;
    /** @brief The best candidate of the last check (bank, offset, flags). */
    uint32_t last_bank, last_off, last_flags;
    uint64_t candidate_frame;
    /** @brief RELIFT_NVN_MOTION_DUMP: the folder each check is written to, or empty. */
    char dump[512];
    uint64_t checks, since_log;
    /** @brief rl_fg_latest at the last present: a newer one means the frame's upscaler call made a field. */
    uint64_t field_seen;
    /** @brief Fields this file made in the frame being drawn, and whether the frame before had one from its upscaler
     * call (then the game's own motion serves, and this file makes none). */
    uint64_t own_fields;
    bool upscaler_fields;
    /** @brief A late resolve, its pre-UI snapshot, and the following full-screen copy into the display target. */
    const vimg *resolve, *ui_target, *final_copy;
    const vimg *hud_copy;
    uint64_t ui_token;
    uint64_t hud_field;
    bool ui_failed, ui_closed, hud_refused;
    rl_upscale_image ui_layer;
    uint32_t crop[4];
    /* the scene whose motion field waits for the present (object motion on), and its frame before */
    record *deferred, *deferred_before;
    /** @brief RELIFT_NVN_MOTION_LOG was read (log_read) and its level (nvn_motion_log_level: 0 off). */
    bool log_read;
    int log;
    /* Per-object motion (step 1, measuring): each depth-tested draw keyed (relift/drawpair.h) with a hash of its own
     * vertex-stage inputs (its banks other than the scene's shared one, its storage buffers), paired with the frame
     * before's; per log period: draws paired with the same inputs, paired with changed inputs (moved: a second vertex
     * pass would give them their own motion), and with no pair (camera motion). */
    rl_drawpair *pairs;
    uint64_t *in_hash[2];
    uint32_t in_cap[2], in_cur;
    uint64_t obj_draws, obj_same, obj_moved, obj_new, obj_bytes;
    /** @brief Of the moved: banks changed, storage changed; draws reading storage; bytes of storage hashed. */
    uint64_t obj_bank_moved, obj_storage_moved, obj_storage_draws, obj_storage_bytes;
    /** @brief The found camera's 64 bytes as the frame's draws saw them (hash; 0 none), this frame's and the frame
     * before's; frames whose camera was unchanged, and their draws with changed banks and their draws. */
    uint64_t cam_hash[2];
    uint64_t still_frames, still_bank_moved, still_draws, moving_frames, moving_bank_moved, moving_draws;
    /** @brief Copies of each draw's own banks (up to COPY_BYTES each): blob, and per draw and bank its offset in the
     * blob and its length (0: none); per (bank, row) how often a paired draw's row changed on still-camera frames, a
     * histogram of changed rows per changed draw (1, 2-4, 5-8, 9+), and one example of the most changed row. */
    uint8_t *blob[2];
    uint32_t blob_len[2], blob_cap[2];
    uint32_t *copy_off[2];
    uint16_t *copy_len[2];
    uint32_t row_changed[NVN_UBO_SLOTS][COPY_BYTES / 16];
    uint64_t rows_hist[4];
    double obj_ns;
    uint64_t obj_variant, obj_no_variant;
    /* nvn_motion_poscap's cache: vertex program key -> its variant module, or none */
    struct poscap_seen {
        char key[65];
        nvn_module *m;
        bool used;
    } *seen;
    uint32_t seen_cap, seen_n;
    uint64_t programs_variant, programs_no_variant;
} M;

static uint32_t key_hash(const char *k)
{
    uint32_t h = 2166136261u;
    for (; *k; k++)
        h = (h ^ (uint8_t)*k) * 16777619u;
    return h;
}

struct nvn_module *nvn_motion_poscap(const char *vs_key)
{
    if (!vs_key || strlen(vs_key) != 64)
        return NULL;
    if (M.seen_n * 2 >= M.seen_cap) {
        uint32_t cap = M.seen_cap ? M.seen_cap * 2 : 256;
        struct poscap_seen *t = calloc(cap, sizeof *t);
        if (!t)
            return NULL;
        for (uint32_t i = 0; i < M.seen_cap; i++)
            if (M.seen[i].used)
                for (uint32_t j = key_hash(M.seen[i].key) & (cap - 1);; j = (j + 1) & (cap - 1))
                    if (!t[j].used) {
                        t[j] = M.seen[i];
                        break;
                    }
        free(M.seen);
        M.seen = t;
        M.seen_cap = cap;
    }
    uint32_t j = key_hash(vs_key) & (M.seen_cap - 1);
    for (; M.seen[j].used; j = (j + 1) & (M.seen_cap - 1))
        if (!strcmp(M.seen[j].key, vs_key))
            return M.seen[j].m;
    char hkey[65], why[200];
    nvn_shader_helper_key("poscap", vs_key, hkey);
    nvn_module *m = nvn_module_get(hkey, NVN_STAGE_VERTEX, why, sizeof why);
    /* never one that writes guest memory: the variant sends every store to its scratch sink */
    if (m && (m->global_store || m->bound_store))
        m = NULL;
    memcpy(M.seen[j].key, vs_key, 65);
    M.seen[j].m = m;
    M.seen[j].used = true;
    M.seen_n++;
    if (m)
        M.programs_variant++;
    else
        M.programs_no_variant++;
    return m;
}

int nvn_motion_log_level(const char *env)
{
    if (env && !strcmp(env, "objects"))
        return 2;
    return env && *env && strcmp(env, "0") ? 1 : 0;
}

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

/** @brief Widens the scene's render rectangle to the draw's viewport 0 if it is larger (clamped to the image). */
static void note_viewport(const nvn_gfx *gs)
{
    const float *v = gs->viewports[0];
    double x0 = 0, y0 = 0, x1 = M.w, y1 = M.h;
    if (v[2] != 0 && v[3] != 0) {
        double vx = v[0], vw = v[2], vy = v[1], vh = v[3];
        if (vw < 0) {
            vx += vw;
            vw = -vw;
        }
        if (vh < 0) {
            vy += vh;
            vh = -vh;
        }
        x0 = vx;
        x1 = vx + vw;
        y0 = (double)nvn_window_top(nvn_device_origin_mode(), M.h, (int64_t)vy, (int64_t)vh);
        y1 = y0 + vh;
    }
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > M.w ? M.w : x1;
    y1 = y1 > M.h ? M.h : y1;
    if (x1 - x0 < 1 || y1 - y0 < 1)
        return;
    uint64_t area = (uint64_t)(x1 - x0) * (uint64_t)(y1 - y0);
    if (area <= M.vp_area)
        return;
    M.vp_area = area;
    M.vp[0] = (uint32_t)x0;
    M.vp[1] = (uint32_t)y0;
    M.vp[2] = (uint32_t)x1;
    M.vp[3] = (uint32_t)y1;
}


uint64_t nvn_motion_shared_bank(uint32_t b)
{
    return M.found && M.cur && M.cur->banks_taken && M.cur->program == M.program && b < NVN_UBO_SLOTS ? M.addr[b] : 0;
}

bool nvn_motion_scene_depth(const void *depth)
{
    return M.found && depth && depth == (const void *)M.depth;
}

bool nvn_motion_capture_depth(nvn_motion_candidate *c, const rt *target, uint64_t frame, const uint32_t viewport[4],
                              const uint32_t crop[4])
{
    const vimg *v = target->v;
    *c = (nvn_motion_candidate){ 0 };
    if (!v || !v->image || v->d.samples > 1 || target->level || target->layer || target->layers != 1 ||
        !viewport[2] || !viewport[3] || !crop[2] || !crop[3] || (uint64_t)viewport[0] + viewport[2] > v->d.width ||
        (uint64_t)viewport[1] + viewport[3] > v->d.height)
        return false;
    c->depth = v;
    c->image = v->image;
    c->format = v->format;
    c->frame = frame;
    c->pool_serial = v->pool_serial;
    c->storage = v->storage;
    c->width = v->d.width;
    c->height = v->d.height;
    memcpy(c->viewport, viewport, sizeof c->viewport);
    memcpy(c->crop, crop, sizeof c->crop);
    return true;
}

bool nvn_motion_confirm_depth(const nvn_motion_candidate *c, const vimg *depth, uint64_t frame,
                              const uint32_t viewport[4], const uint32_t crop[4])
{
    return depth && c->depth == depth && c->frame == frame && c->image == depth->image &&
           c->pool_serial == depth->pool_serial && c->storage == depth->storage && c->format == depth->format &&
           c->width == depth->d.width && c->height == depth->d.height && depth->d.samples <= 1 &&
           !memcmp(c->viewport, viewport, sizeof c->viewport) && !memcmp(c->crop, crop, sizeof c->crop);
}

bool nvn_motion_clear_geometry(replay *r, VkImage image)
{
    if (!nvn_vk_begin(r))
        return false;
    nvn_vk_end_rendering();
    nvn_rec_external(g.cb);
    nvn_vk_barrier(g.cb);
    VkImageMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                     .image = image,
                                     .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                     .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
                                     .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT };
    VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
                             NULL, 1, &barrier);
    VK(vkCmdClearColorImage)(g.cb, image, VK_IMAGE_LAYOUT_GENERAL, &(VkClearColorValue){ 0 }, 1,
                            &barrier.subresourceRange);
    nvn_vk_barrier(g.cb);
    return true;
}

bool nvn_motion_camera_raw(replay *r, float out[16])
{
    if (!nvn_motion_shared_bank(M.bank))
        return false;
    uint64_t a = M.addr[M.bank] + M.off;
    if (!nvn_gpu_mapped(a, 64))
        return false;
    memcpy(out, r->mem + nvn_gpu_guest(a), 64);
    return true;
}

uint64_t nvn_motion_live_rows(uint32_t rows, bool found, uint32_t bank, uint32_t held_bank, uint32_t held_offset)
{
    if (rows > ROWS)
        rows = ROWS;
    if (!found)
        return rows == ROWS ? UINT64_MAX : (UINT64_C(1) << rows) - 1;
    uint32_t row = held_offset / 16;
    if (bank != held_bank || held_offset % 16 || row + 4 > rows)
        return 0;
    return UINT64_C(15) << row;
}

static void snapshot(replay *r, record *rc)
{
    nvn_gfx *gs = r->st;
    rc->program = gs->code[NVN_STAGE_VERTEX];
    rc->banks_taken = true;
    for (uint32_t b = 0; b < NVN_UBO_SLOTS; b++) {
        uint64_t gpu = gs->ubo[NVN_STAGE_VERTEX][b].addr, size = gs->ubo[NVN_STAGE_VERTEX][b].size;
        uint32_t n = size > BANK_BYTES ? BANK_BYTES : (uint32_t)size;
        rc->len[b] = 0;
        M.addr[b] = gpu;
        M.live[b] = 0;
        memset(M.same[b], 0, sizeof M.same[b]);
        memset(M.differ[b], 0, sizeof M.differ[b]);
        if (!gpu || n < 64 || !nvn_gpu_mapped(gpu, n))
            continue;
        memcpy(rc->bank[b], r->mem + nvn_gpu_guest(gpu), n);
        rc->len[b] = n;
        rc->addr[b] = gpu;
        uint32_t rows = n / 16;
        M.live[b] = nvn_motion_live_rows(rows, M.found, b, M.bank, M.off);
        for (uint64_t bits = M.live[b]; bits; bits &= bits - 1)
            M.same[b][__builtin_ctzll(bits)] = 1;
    }
}

static bool sample_depth(replay *r, record *rc, vimg *d);
static void field(replay *r, const record *now, const record *before);
static void jitter_of_frame(float out[2]);
static bool jitter_off(void);

/** @brief Fills rc's render rectangle and depth convention from the scene's draws so far. */
static void scene_rect(record *rc)
{
    if (!M.vp_area) {
        M.vp[0] = M.vp[1] = 0;
        M.vp[2] = M.w;
        M.vp[3] = M.h;
    }
    rc->x = M.vp[0];
    rc->y = M.vp[1];
    rc->w = M.vp[2] - M.vp[0];
    rc->h = M.vp[3] - M.vp[1];
    rc->inverted = M.greater > M.less;
}

/** @brief The draws left the scene's targets: records the copy of its depth samples as they are now. */
static void end_scene(replay *r)
{
    M.in_scene = false;
    record *rc = M.cur;
    if (!rc || !(M.draws >= MIN_DRAWS || (M.found && rc->banks_taken)) || !M.depth)
        return;
    for (uint32_t b = 0; b < NVN_UBO_SLOTS; b++) {
        rc->shared[b] = 0;
        for (uint64_t live = rc->banks_taken ? M.live[b] : 0; live; live &= live - 1) {
            uint32_t row = (uint32_t)__builtin_ctzll(live);
            if (M.same[b][row] * 4u >= M.compared * 3u)
                rc->shared[b] |= UINT64_C(1) << row;
        }
    }
    scene_rect(rc);
    rc->scene_draws = M.draws;
    for (uint32_t b = 0; b < NVN_UBO_SLOTS; b++)
        rc->held_to_end[b] = rc->banks_taken && rc->len[b] && nvn_gpu_mapped(rc->addr[b], rc->len[b]) &&
                             !memcmp(rc->bank[b], r->mem + nvn_gpu_guest(rc->addr[b]), rc->len[b]);
    bool first = !rc->sampled;
    rc->sampled = sample_depth(r, rc, M.depth);
    /* The motion field from the depth as the scene left it, once a frame, unless the frame's upscaler call made one. */
    record *before = &M.rec[(M.frames + RECORDS - 1) % RECORDS];
    /* The last completed check saw the pair ending two frames ago. Never reuse an old scene's winner. */
    bool estimate = M.frames >= 3 && M.candidate_frame + 3 == M.frames && M.last_score > M.last_still;
    if (first && rc->sampled && (M.found || estimate) && !M.upscaler_fields && before->valid &&
        before->frame + 1 == M.frames) {
        /* With object motion the field waits for the present: the frame's captures against this depth may come
         * after its scene ends (Scarlet draws its characters into another colour target over the same depth). */
        if (M.found && nvn_objmotion_on() && nvn_objmotion_field_defer(rc->om_gen)) {
            M.deferred = rc;
            M.deferred_before = before;
            return;
        }
        uint64_t had = rl_fg_latest();
        field(r, rc, before);
        M.own_fields += rl_fg_latest() - had;
    }
}

/** @brief rl_fg_wanted as of the last present (RELIFT_NVN_LEAN): a draw reads this, not the setting. */
static bool want_now;

bool nvn_motion_ui_boundary(bool same_resolve, bool depth, bool blend, uint32_t count, uint32_t targets)
{
    return same_resolve && !depth && blend && (count == 6 || count == 30) && targets == 1;
}

bool nvn_motion_watch_ui(bool sampled, bool upscaler_fields)
{
    return sampled || upscaler_fields;
}

bool nvn_motion_ui_blend(VkPipelineColorBlendAttachmentState *b)
{
    uint32_t rgb = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    if ((b->colorWriteMask & rgb) != rgb || !b->blendEnable || b->colorBlendOp != VK_BLEND_OP_ADD ||
        (b->srcColorBlendFactor != VK_BLEND_FACTOR_SRC_ALPHA && b->srcColorBlendFactor != VK_BLEND_FACTOR_ONE) ||
        (b->dstColorBlendFactor != VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA && b->dstColorBlendFactor != VK_BLEND_FACTOR_ONE))
        return false;
    /* Preserve straight or premultiplied RGB. Additive light does not occlude the scene. */
    b->srcAlphaBlendFactor = b->dstColorBlendFactor == VK_BLEND_FACTOR_ONE ? VK_BLEND_FACTOR_ZERO : VK_BLEND_FACTOR_ONE;
    b->dstAlphaBlendFactor = b->dstColorBlendFactor;
    b->alphaBlendOp = VK_BLEND_OP_ADD;
    b->colorWriteMask |= VK_COLOR_COMPONENT_A_BIT;
    return true;
}

bool nvn_motion_ui_active(const vimg *v)
{
    return M.ui_token && !M.ui_failed && !M.ui_closed && v && v == M.ui_target && !M.crop[0] && !M.crop[1];
}

void nvn_motion_ui_missed(const vimg *v)
{
    if (v && v == M.ui_target)
        M.ui_failed = true;
}

void nvn_motion_ui_written(const vimg *v)
{
    nvn_motion_ui_missed(v);
    if (v && v == M.hud_copy)
        M.hud_copy = NULL;
}

void nvn_motion_ui_copy(const vimg *v, bool full_copy)
{
    if (v && v == M.hud_copy)
        M.hud_copy = NULL;
    if (!M.ui_layer.handle || M.ui_failed || !v || v == M.ui_target)
        return;
    if (full_copy && v == M.final_copy && nvn_texset_draw_reads(M.ui_target, true)) {
        M.hud_copy = v;
        M.ui_closed = true;
    } else if (nvn_texset_draw_reads(M.ui_target, false)) {
        M.ui_failed = true;
    }
}

bool nvn_motion_hud_refused(uint64_t *field)
{
    *field = M.hud_field;
    return M.hud_refused;
}

bool nvn_motion_ui_begin(void)
{
    bool first = !M.ui_layer.handle;
    nvn_vk_end_rendering();
    if (first) {
        nvn_rec_external(g.cb);
        if (!rl_fg_ui_target(M.ui_token, (uint64_t)(uintptr_t)g.cb, &M.ui_layer))
            return false;
        if (M.log)
            rl_log(RL_LOG_INFO, "nvn", "motion: replaying UI into the premultiplied layer");
    }
    nvn_vk_barrier(g.cb);
    VkRenderingAttachmentInfo ca = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = (VkImageView)(uintptr_t)M.ui_layer.handle, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = first ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .layerCount = 1,
        .renderArea.extent = { M.ui_layer.width, M.ui_layer.height }, .colorAttachmentCount = 1,
        .pColorAttachments = &ca };
    VK(vkCmdBeginRendering)(g.cb, &ri);
    return true;
}

void nvn_motion_resolve(const vimg *v)
{
    if (nvn_motion_watch_ui(M.cur && M.cur->sampled, M.upscaler_fields) && v->d.width == M.crop[2] &&
        v->d.height == M.crop[3])
        M.resolve = v;
}

static rl_post_device device(void);

void nvn_motion_retarget_scale(const uint32_t crop[4], uint32_t nw, uint32_t nh, VkViewport *vp, VkRect2D *sc,
                               uint32_t n)
{
    double sx = (double)nw / crop[2], sy = (double)nh / crop[3];
    for (uint32_t i = 0; i < n; i++) {
        vp[i].x = (float)((vp[i].x - (double)crop[0]) * sx);
        vp[i].y = (float)((vp[i].y - (double)crop[1]) * sy);
        vp[i].width = (float)(vp[i].width * sx);
        vp[i].height = (float)(vp[i].height * sy);
        double x0 = floor(((double)sc[i].offset.x - crop[0]) * sx), y0 = floor(((double)sc[i].offset.y - crop[1]) * sy);
        double x1 = ceil(((double)sc[i].offset.x + sc[i].extent.width - crop[0]) * sx);
        double y1 = ceil(((double)sc[i].offset.y + sc[i].extent.height - crop[1]) * sy);
        x0 = x0 < 0 ? 0 : x0;
        y0 = y0 < 0 ? 0 : y0;
        x1 = x1 > nw ? nw : x1;
        y1 = y1 > nh ? nh : y1;
        sc[i] = x1 > x0 && y1 > y0 ? (VkRect2D){ { (int32_t)x0, (int32_t)y0 }, { (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) } }
                                   : (VkRect2D){ { 0, 0 }, { 0, 0 } };
    }
}

bool nvn_motion_retargets(const vimg *scene, const rt *color, uint32_t ncolor)
{
    return scene && ncolor == 1 && color[0].v == scene && !color[0].level;
}

static void field(replay *r, const record *now, const record *before);

/**
 * @brief The scene upscale stage (sceneup.h): the scene's upscaler, its native-size image (an sRGB colour target the
 * UI is then drawn into, with a UNORM storage view the upscaler writes), and this frame's state.
 */
static struct {
    rl_upscaler *u;
    uint32_t choice;
    VkImage image, old_image[4];
    VkDeviceMemory memory, old_memory[4];
    VkImageView store, attach, old_views[8];
    uint64_t old_at[4];
    uint32_t w, h;
    /** @brief The resolve target's UNORM view the upscaler reads (made for each new target), and its image. */
    VkImageView src;
    const vimg *src_of;
    /** @brief This frame's camera motion field (field()) and its frame number. */
    rl_upscale_inputs staged;
    bool staged_ok;
    uint64_t staged_frame;
    /** @brief This frame: UI draws go to the native image (from the UI boundary on); it was presented. */
    const vimg *scene;
    bool active, shown;
    /** @brief From the first UI draw that cannot move, keep the rest together and composite their difference. */
    bool diff, diff_logged, force_diff;
    rl_upscale_image guest;
    /** @brief The last frame was upscaled (else the next resets the history). */
    bool last;
    /** @brief A draw into the scene that could not move (depth bound, more targets), this frame. */
    uint32_t stuck;
    const char *why;
    uint64_t ups, falls, stuck_sum, fields_at;
    uint32_t passes_at;
    /** @brief The pass now open draws into the native image: dynamic_state scales its viewports. */
    bool pass_native;
} U;

static const char *const g_fall_why[] = { "no camera found", "no motion field this frame", "the upscaler did not start",
                                          "the native image could not be made", "the upscaler recorded nothing",
                                          "the final colour conversion failed", "the UI snapshot failed" };

/** @brief Logs why the scene was not upscaled when the reason changes; the window then runs FSR 1 on the picture. */
static void sceneup_fall(int why)
{
    U.falls++;
    if (U.why == g_fall_why[why])
        return;
    U.why = g_fall_why[why];
    rl_log(RL_LOG_INFO, "nvn", "scene upscale: %s; the window upscales the whole picture with FSR 1 instead", U.why);
}

static void native_bury(void)
{
    for (uint32_t i = 0; i < 4; i++)
        if (!U.old_image[i]) {
            U.old_image[i] = U.image;
            U.old_memory[i] = U.memory;
            U.old_views[2 * i] = U.store;
            U.old_views[2 * i + 1] = U.attach;
            U.old_at[i] = M.frames;
            U.image = NULL;
            U.memory = NULL;
            U.store = U.attach = NULL;
            return;
        }
}

static void native_dig(void)
{
    for (uint32_t i = 0; i < 4; i++)
        if (U.old_image[i] && M.frames >= U.old_at[i] + 8) {
            VK(vkDestroyImageView)(g.dev, U.old_views[2 * i], NULL);
            VK(vkDestroyImageView)(g.dev, U.old_views[2 * i + 1], NULL);
            VK(vkDestroyImage)(g.dev, U.old_image[i], NULL);
            VK(vkFreeMemory)(g.dev, U.old_memory[i], NULL);
            U.old_image[i] = NULL;
        }
}

static VkImageView view_as(VkImage image, VkFormat f)
{
    VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = f,
                                 .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkImageView v = NULL;
    return VK(vkCreateImageView)(g.dev, &vi, NULL, &v) == VK_SUCCESS ? v : NULL;
}

/** @brief The native image at w by h (sRGB target, UNORM storage), made again on a new size; false when it cannot. */
static bool native_fit(uint32_t w, uint32_t h)
{
    if (U.image && U.w == w && U.h == h)
        return true;
    if (U.image)
        native_bury();
    VkFormat views[2] = { VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R8G8B8A8_UNORM };
    VkImageFormatListCreateInfo fl = { .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
                                       .viewFormatCount = 2, .pViewFormats = views };
    VkImageCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = &fl,
        .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_SRGB,
        .extent = { w, h, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    VkMemoryRequirements req;
    if (VK(vkCreateImage)(g.dev, &ci, NULL, &U.image) != VK_SUCCESS) {
        U.image = NULL;
        return false;
    }
    VK(vkGetImageMemoryRequirements)(g.dev, U.image, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    if (t < 0 || VK(vkAllocateMemory)(g.dev, &mai, NULL, &U.memory) != VK_SUCCESS ||
        VK(vkBindImageMemory)(g.dev, U.image, U.memory, 0) != VK_SUCCESS ||
        !(U.store = view_as(U.image, VK_FORMAT_R8G8B8A8_UNORM)) ||
        !(U.attach = view_as(U.image, VK_FORMAT_R8G8B8A8_SRGB))) {
        if (U.store)
            VK(vkDestroyImageView)(g.dev, U.store, NULL);
        if (U.image)
            VK(vkDestroyImage)(g.dev, U.image, NULL);
        if (U.memory)
            VK(vkFreeMemory)(g.dev, U.memory, NULL);
        U.image = NULL;
        U.memory = NULL;
        U.store = U.attach = NULL;
        return false;
    }
    U.w = w;
    U.h = h;
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .image = U.image,
                                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL,
                             0, NULL, 1, &ib);
    rl_log(RL_LOG_INFO, "nvn", "scene upscale: the scene is drawn at %ux%u for the window", w, h);
    return true;
}

/**
 * @brief At the UI boundary over resolve target v (g.cb open, no pass): the scene upscaler on the crop of v, its depth
 * and the frame's camera motion field into the native image, which the UI draws go to from here. False when it does
 * not run this frame (the log says why once).
 */
static bool sceneup_run(replay *r, vimg *v)
{
    uint32_t choice = rl_sceneup_choice();
    if (choice == RL_UPSCALE_OFF)
        return false;
    uint32_t tw = 0, th = 0, nw, nh;
    rl_sceneup_window(&tw, &th);
    if (!rl_sceneup_size(M.crop[2], M.crop[3], tw, th, &nw, &nh))
        return false;
    if (!U.staged_ok || U.staged_frame != M.frames) {
        sceneup_fall(1);
        return false;
    }
    rl_post_device d = device();
    if (!U.u || U.choice != choice) {
        rl_upscaler_free(U.u);
        U.u = rl_upscaler_new(&d, choice, RL_UPSCALE_IMAGES);
        rl_upscaler_slot(U.u, g.slot);
        U.choice = choice;
        const char *mode = getenv("RELIFT_NVN_UI_DIFF");
        U.force_diff = mode && !strcmp(mode, "1");
        if (U.u)
            rl_log(RL_LOG_INFO, "nvn", "scene upscale: relift's %s upscaler on the scene before its UI (%s)",
                   rl_upscale_name(rl_upscaler_choice(U.u)),
                   jitter_off() ? "no jitter: RELIFT_NVN_JITTER=0" : "relift jitters scene viewports");
    }
    if (!U.u) {
        sceneup_fall(2);
        return false;
    }
    if (!native_fit(nw, nh)) {
        sceneup_fall(3);
        return false;
    }
    if (U.src_of != v) {
        if (U.src)
            VK(vkDestroyImageView)(g.dev, U.src, NULL);
        U.src = view_as(v->image, VK_FORMAT_R8G8B8A8_UNORM);
        U.src_of = U.src ? v : NULL;
    }
    if (!U.src) {
        sceneup_fall(2);
        return false;
    }
    rl_upscale_inputs in = U.staged;
    in.color = (rl_upscale_image){ .handle = (uint64_t)(uintptr_t)U.src, .width = v->d.width, .height = v->d.height,
                                   .image = (uint64_t)(uintptr_t)v->image, .format = VK_FORMAT_R8G8B8A8_UNORM };
    in.in = (rl_upscale_rect){ M.crop[0], M.crop[1], M.crop[2], M.crop[3] };
    in.out = (rl_upscale_image){ .handle = (uint64_t)(uintptr_t)U.store, .width = nw, .height = nh,
                                 .image = (uint64_t)(uintptr_t)U.image, .format = VK_FORMAT_R8G8B8A8_UNORM };
    in.out_rect = (rl_upscale_rect){ 0, 0, nw, nh };
    /* note_ui selected an sRGB resolve. Both storage and sampled UNORM aliases expose the encoded bytes.
     * Linear providers need the inverse transfer on input and the forward transfer before the UI draws. */
    uint32_t provider = rl_upscaler_choice(U.u);
    if (v->format == VK_FORMAT_R8G8B8A8_SRGB && (provider == RL_UPSCALE_FSR4 || provider == RL_UPSCALE_XESS))
        in.color_transfer = RL_UPSCALE_TRANSFER_SRGB;
    in.pre_exposure = 1.0f;
    jitter_of_frame(in.jitter);
    in.reset = in.reset || !U.last;
    /* The shared field already exists. Keep its camera provenance so the upscaler can detect missing object motion. */
    in.camera_motion = true;
    if (in.depth_rect.width) {
        /* field() made no resampled depth: the crop is the scene's own size. */
        in.depth_rect = (rl_upscale_rect){ 0 };
    }
    nvn_vk_barrier(g.cb);
    nvn_gpuprof_mark_kinds();
    bool ok = rl_upscaler_record(U.u, (uint64_t)(uintptr_t)g.cb, &in);
    nvn_vk_command_note();
    nvn_gpuprof_mark("scene upscale");
    nvn_vk_barrier(g.cb);
    if (!ok) {
        sceneup_fall(4);
        return false;
    }
    U.why = NULL;
    U.guest = in.color;
    U.ups++;
    (void)r;
    return true;
}

/**
 * @brief With the scene upscaler on, makes the frame's deferred field (object motion on) at the UI boundary instead of
 * at the present, so the upscaler has it: the frame's scene draws, captures included, are all in by then.
 */
static bool deferred_now(replay *r)
{
    if (rl_sceneup_choice() == RL_UPSCALE_OFF)
        return false;
    record *now = M.cur;
    uint64_t due;
    if (M.deferred && M.deferred == now && nvn_objmotion_field_due(&due)) {
        if (now->om_gen == due && rl_fg_latest() - M.field_seen == M.own_fields) {
            uint64_t had = rl_fg_latest();
            field(r, now, M.deferred_before);
            M.own_fields += rl_fg_latest() - had;
        }
        M.deferred = M.deferred_before = NULL;
    }
    return true;
}

VkImageView nvn_motion_native_target(replay *r, uint32_t layers, bool partial, uint32_t *w, uint32_t *h)
{
    U.pass_native = false;
    if (!U.active)
        return NULL;
    const nvn_gfx *st = r->st;
    uint32_t i = 0;
    while (i < st->ncolor && (st->color[i].v != U.scene || st->color[i].level || st->color[i].layer))
        i++;
    if (i == st->ncolor)
        return NULL;
    if (U.diff || U.force_diff || partial || st->depth.v || layers > 1 ||
        !nvn_motion_retargets(U.scene, st->color, st->ncolor)) {
        U.stuck++;
        if (!U.diff) {
            /* The native UI drawn so far did not touch the guest target. Save that target before the first
             * incompatible draw, then keep subsequent UI on it too so its draw order is preserved. */
            rl_upscale_rect crop = { M.crop[0], M.crop[1], M.crop[2], M.crop[3] };
            if (nvn_vk_begin(r)) {
                nvn_vk_barrier(g.cb);
                nvn_rec_external(g.cb);
                U.diff = rl_sceneup_save_ui(U.u, (uint64_t)(uintptr_t)g.cb, &U.guest, crop);
                nvn_vk_command_note();
                nvn_vk_barrier(g.cb);
            }
            if (!U.diff) {
                sceneup_fall(6);
                U.active = false;
            } else if (!U.diff_logged) {
                rl_log(RL_LOG_INFO, "nvn", "scene upscale: UI diff composite fallback (%s)",
                       U.force_diff ? "RELIFT_NVN_UI_DIFF=1" : "UI needs the original attachments");
                U.diff_logged = true;
            }
        }
        return NULL;
    }
    U.pass_native = true;
    *w = U.w;
    *h = U.h;
    return U.attach;
}

_Static_assert(NVN_SLOTS <= RL_UPSCALE_SLOTS, "each batch slot needs its own descriptor pools in the scene upscaler");

void nvn_motion_slot(uint32_t slot)
{
    rl_fg_slot(slot);
    rl_upscaler_slot(U.u, slot);
}

void nvn_motion_reset(uint32_t slot)
{
    rl_upscaler_retire_slot(U.u, slot);
    rl_fg_capture_retire_slot(slot);
}

bool nvn_motion_native_area(VkRect2D *guest)
{
    if (!U.pass_native || !U.scene)
        return false;
    *guest = (VkRect2D){ { 0, 0 }, { U.scene->d.width, U.scene->d.height } };
    return true;
}

void nvn_motion_native_scale(VkViewport *vp, VkRect2D *sc, uint32_t n)
{
    nvn_motion_retarget_scale(M.crop, U.w, U.h, vp, sc, n);
}

bool nvn_motion_native_shown(VkImage *image, uint32_t rect[4])
{
    if (!U.shown)
        return false;
    *image = U.image;
    rect[0] = rect[1] = 0;
    rect[2] = U.w;
    rect[3] = U.h;
    return true;
}

int nvn_motion_ui_decide(replay *r, bool same_resolve, bool depth, bool blend, bool track_copy,
                         bool *bytecount, uint32_t *count, bool *boundary)
{
    if (*bytecount && !depth && (blend ? same_resolve && r->st->ncolor == 1 : track_copy)) {
        int rc = nvn_xfb_read_count(r, r->st->xfb.bc.control, count);
        if (rc != RL_OK)
            return rc;
        nvn_xfb_auto_demoted(NVN_XFB_AUTO_DEMOTE_UI);
        *bytecount = false;
    }
    *boundary = nvn_motion_ui_boundary(same_resolve, depth, blend, *count, r->st->ncolor);
    return RL_OK;
}

/** @brief A fullscreen triangle can resolve into sRGB or a compute pass can write a linear scene.
 * UI quads follow on that same target, then a triangle or quad samples it into the UNORM display image.
 * Keep the resolve just before the first HUD quad, not the G-buffer or the final composite. Only the active
 * display crop is populated (handheld can be a subrectangle of a docked-size allocation). */
static int note_ui(replay *r, bool depth, bool blend, bool *bytecount, uint32_t *count)
{
    nvn_gfx *gs = r->st;
    vimg *v = gs->ncolor ? gs->color[0].v : NULL;
    bool same_resolve = v && v == M.resolve && !M.ui_target && !U.active;
    if (!v || gs->color[0].level || v->d.samples > 1 || !M.crop[2] || !M.crop[3] ||
        v->d.width < M.crop[0] + M.crop[2] || v->d.height < M.crop[1] + M.crop[3]) {
        M.resolve = NULL;
        return RL_OK;
    }
    bool quad;
    bool track_copy = v->format == VK_FORMAT_R8G8B8A8_SRGB ||
                      ((M.ui_token || U.active) && v->format == VK_FORMAT_R8G8B8A8_UNORM);
    int rc = nvn_motion_ui_decide(r, same_resolve, depth, blend, track_copy, bytecount, count, &quad);
    if (rc != RL_OK)
        return rc;
    M.resolve = NULL;
    if ((*count == 3 || *count == 6) && !depth && !blend) {
        if (*count == 3 && v->format == VK_FORMAT_R8G8B8A8_SRGB)
            M.resolve = v;
        if ((M.ui_token || U.active) && v->format == VK_FORMAT_R8G8B8A8_UNORM)
            M.final_copy = v;
    }
    if (!quad)
        return RL_OK;
    M.ui_target = v;
    if (!nvn_vk_begin(r))
        return RL_OK;
    rl_post_device d = device();
    rl_upscale_image image = { .image = (uint64_t)(uintptr_t)v->image, .width = v->d.width, .height = v->d.height,
                               .format = (int32_t)v->format };
    rl_upscale_rect crop = { M.crop[0], M.crop[1], M.crop[2], M.crop[3] };
    nvn_vk_end_rendering();
    nvn_vk_barrier(g.cb);
    nvn_rec_external(g.cb);
    if (deferred_now(r) && sceneup_run(r, v)) {
        U.active = true;
        U.scene = v;
        /* Frame generation's scene before the UI is the upscaled one, at the size it then shows. */
        image = (rl_upscale_image){ .image = (uint64_t)(uintptr_t)U.image, .width = U.w, .height = U.h,
                                    .format = VK_FORMAT_R8G8B8A8_SRGB };
        crop = (rl_upscale_rect){ 0, 0, U.w, U.h };
    }
    M.ui_token = rl_fg_scene_capture(&d, (uint64_t)(uintptr_t)g.cb, &image, crop);
    VkMemoryBarrier b = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                          .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT };
    VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             0, 1, &b, 0, NULL, 0, NULL);
    return RL_OK;
}

/* Offset at rasterization, not in the camera bank: the vertex program may use a precomposed transform instead. */
static struct {
    bool on;
    const vimg *depth;
    uint32_t w, h;
    float px[2];
    uint64_t applied, frames;
} J;

/** @brief RELIFT_NVN_JITTER=0: no jitter (a scene upscale with the game's own still camera), for A/B runs. */
static bool jitter_off(void)
{
    static int off = -1;
    if (off < 0) {
        const char *e = getenv("RELIFT_NVN_JITTER");
        off = e && !strcmp(e, "0");
    }
    return off;
}

/** @brief This frame's jitter (at the present before it): on while the scene upscaler ran last frame on the camera. */
static void jitter_next(void)
{
    J.w = M.w;
    J.h = M.h;
    J.depth = M.depth;
    J.on = U.last && M.found && rl_sceneup_choice() != RL_UPSCALE_OFF && M.crop[2] && M.crop[3] && U.w && U.h &&
           !jitter_off();
    J.px[0] = J.px[1] = 0.0f;
    if (!J.on)
        return;
    rl_jitter_pixels(M.frames + 1, rl_jitter_phases(M.crop[2], M.crop[3], U.w, U.h), J.px);
    J.frames++;
}

static void jitter_of_frame(float out[2])
{
    out[0] = J.on ? J.px[0] : 0.0f;
    out[1] = J.on ? J.px[1] : 0.0f;
}

void nvn_motion_shift_viewports(VkViewport *vp, uint32_t n, const float px[2], bool scene)
{
    if (!scene)
        return;
    for (uint32_t i = 0; i < n; i++) {
        vp[i].x += px[0];
        vp[i].y += px[1];
    }
}

bool nvn_motion_jitter_depth(const nvn_gfx *st, const vimg *last, const vimg *current)
{
    /* A depth prepass has no colour, and a G-buffer may leave slot zero empty. Both must rasterize at the
     * same sample positions as later passes that test this depth. */
    return st->depth.v && (st->depth.v == last || st->depth.v == current);
}

void nvn_motion_jitter_viewports(const nvn_gfx *st, VkViewport *vp, uint32_t n, bool depth_test)
{
    if (!J.on || !depth_test || U.active)
        return;
    /* The first candidate for M.depth can be a shadow pass. Match last frame's target, or its replacement
     * at the same allocation size. The viewport can be smaller when the game lowers its resolution. */
    bool scene = nvn_motion_jitter_depth(st, J.depth, M.w == J.w && M.h == J.h ? M.depth : NULL);
    float px[2] = { J.px[0] * fabsf(vp[0].width) / (float)M.crop[2],
                    J.px[1] * fabsf(vp[0].height) / (float)M.crop[3] };
    nvn_motion_shift_viewports(vp, n, px, scene);
    if (scene)
        nvn_stat_add(&J.applied, 1);
}

bool nvn_motion_active(void)
{
    /* Object capture uses the live choice even in lean mode. Include the latched choice
     * and unfinished frame too: changing settings does not retire those mid-frame. */
    return rl_motion_wanted() || want_now || M.in_scene || M.ui_token || U.active || U.pass_native || J.on;
}

nvn_camera_draw nvn_camera_draw_action(bool found, uint64_t held, bool taken, uint64_t snapshot_program, uint64_t draw)
{
    if ((found && held != draw) || (taken && snapshot_program != draw))
        return NVN_CAMERA_IGNORE;
    return taken ? NVN_CAMERA_COMPARE : NVN_CAMERA_SNAPSHOT;
}

bool nvn_camera_compare_draw(bool found, uint32_t draw)
{
    return found || draw < 16 || draw % 8 == 0;
}

int nvn_motion_draw(replay *r, bool depth_test, uint32_t vk_compare, bool blend, bool *bytecount, uint32_t *count)
{
    if (nvn_lean_on() ? !want_now : !rl_motion_wanted())
        return RL_OK;
    double t0 = now_s();
    nvn_gfx *gs = r->st;
    if (M.in_scene && gs->depth.v != M.depth)
        end_scene(r);
    if (nvn_motion_watch_ui(M.cur && M.cur->sampled, M.upscaler_fields)) {
        int rc = note_ui(r, depth_test, blend, bytecount, count);
        if (rc != RL_OK)
            return rc;
    }
    if (!gs->ncolor || !gs->color[0].v || !gs->depth.v || gs->depth.v->aspect == VK_IMAGE_ASPECT_COLOR_BIT)
        return RL_OK;
    /* Only draws that test depth make the scene: a HUD or 2D pass drawn over a target with a depth image bound (its
     * test off) is not the camera's, however large its target. */
    if (!depth_test)
        return RL_OK;
    if (vk_compare == VK_COMPARE_OP_GREATER || vk_compare == VK_COMPARE_OP_GREATER_OR_EQUAL)
        M.greater++;
    else if (vk_compare == VK_COMPARE_OP_LESS || vk_compare == VK_COMPARE_OP_LESS_OR_EQUAL)
        M.less++;
    vimg *c = gs->color[0].v;
    if (M.cur && !M.draws)
        M.cur->om_gen = nvn_objmotion_gen();
    if (c == M.color && gs->depth.v == M.depth) {
        ++M.draws;
        M.in_scene = true;
        note_viewport(gs);
        record *rc = M.cur;
        nvn_camera_draw action = nvn_camera_draw_action(M.found, M.program, rc->banks_taken, rc->program,
                                                        gs->code[NVN_STAGE_VERTEX]);
        if (action == NVN_CAMERA_SNAPSHOT) {
            snapshot(r, rc);
            M.camera_draws = M.compared = 1;
        }
        if (action != NVN_CAMERA_COMPARE || !nvn_camera_compare_draw(M.found, M.camera_draws++)) {
            M.spent_ns += (now_s() - t0) * 1e9;
            return RL_OK;
        }
        ++M.compared;
        for (uint32_t b = 0; b < NVN_UBO_SLOTS; b++) {
            uint64_t live = M.live[b];
            if (!live)
                continue;
            uint64_t gpu = gs->ubo[NVN_STAGE_VERTEX][b].addr;
            if (gpu == M.addr[b]) {
                /* The same memory: the rows are the snapshot's (written in the frame's own order) */
                for (uint64_t m = live; m; m &= m - 1)
                    M.same[b][__builtin_ctzll(m)]++;
                continue;
            }
            uint32_t n = rc->len[b];
            const uint8_t *now = gpu && nvn_gpu_mapped(gpu, n) ? r->mem + nvn_gpu_guest(gpu) : NULL;
            for (uint64_t m = live; m; m &= m - 1) {
                uint32_t i = (uint32_t)__builtin_ctzll(m);
                if (now && gs->ubo[NVN_STAGE_VERTEX][b].size >= (i + 1) * 16u && !memcmp(now + i * 16, rc->bank[b] + i * 16, 16)) {
                    M.same[b][i]++;
                } else if (++M.differ[b][i] >= 8 && M.differ[b][i] * 3 > M.same[b][i]) {
                    M.live[b] &= ~(1ull << i);
                }
            }
        }
    } else {
        uint32_t w = c->d.width >> gs->color[0].level, h = c->d.height >> gs->color[0].level;
        uint64_t area = (uint64_t)w * h;
        /* The largest target wins; one as large replaces a pass of too few draws to be the scene. */
        if (area < M.area || (area == M.area && M.draws >= MIN_DRAWS))
            return RL_OK;
        if (!M.cur) {
            M.cur = &M.rec[M.frames % RECORDS];
            M.cur->om_gen = nvn_objmotion_gen();
        }
        M.color = c;
        M.depth = gs->depth.v;
        M.area = area;
        M.w = w;
        M.h = h;
        M.draws = 1;
        M.camera_draws = M.compared = 0;
        M.cur->banks_taken = false;
        memset(M.cur->len, 0, sizeof M.cur->len);
        M.in_scene = true;
        M.cur->sampled = false;
        M.vp_area = 0;
        M.greater = vk_compare == VK_COMPARE_OP_GREATER || vk_compare == VK_COMPARE_OP_GREATER_OR_EQUAL;
        M.less = vk_compare == VK_COMPARE_OP_LESS || vk_compare == VK_COMPARE_OP_LESS_OR_EQUAL;
        note_viewport(gs);
        if (nvn_camera_draw_action(M.found, M.program, false, 0, gs->code[NVN_STAGE_VERTEX]) == NVN_CAMERA_SNAPSHOT) {
            snapshot(r, M.cur);
            M.camera_draws = M.compared = 1;
        }
    }
    M.spent_ns += (now_s() - t0) * 1e9;
    return RL_OK;
}

static uint64_t hash_words(uint64_t h, const uint8_t *p, uint64_t n)
{
    uint64_t w;
    for (; n >= 8; n -= 8, p += 8) {
        memcpy(&w, p, 8);
        h = (h ^ w) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    for (; n; n--, p++)
        h = (h ^ *p) * 0x100000001b3ull;
    return h;
}

/** @brief A range of guest GPU memory a draw reads, into its input hash (at most cap bytes of it). */
static uint64_t hash_range(replay *r, uint64_t h, uint64_t gpu, uint64_t size, uint64_t cap)
{
    if (!gpu || !size)
        return h;
    if (size > cap)
        size = cap;
    if (!nvn_gpu_mapped(gpu, size))
        return h ^ gpu;
    M.obj_bytes += size;
    return hash_words(h, r->mem + nvn_gpu_guest(gpu), size);
}

void nvn_motion_draw_shape(replay *r, const char *vs_key, uint64_t iaddr, uint32_t count, int32_t base)
{
    /* Measuring only (about 2 ms a frame in Scarlet): with RELIFT_NVN_MOTION_LOG=objects. */
    if (M.log != 2 || !rl_fg_wanted())
        return;
    nvn_gfx *gs = r->st;
    if (!gs->ncolor || !gs->color[0].v)
        return;
    double t0 = now_s();
    if (nvn_motion_poscap(vs_key))
        M.obj_variant++;
    else
        M.obj_no_variant++;
    if (!M.pairs) {
        M.pairs = rl_drawpair_new(1.0f);
        if (!M.pairs)
            return;
        rl_drawpair_begin(M.pairs);
    }
    rl_drawkey k = { .vbuf = gs->vb[0].addr, .ibuf = iaddr, .program = gs->code[NVN_STAGE_VERTEX], .count = count,
                     .base_vertex = base };
    const float place[3] = { 0, 0, 0 };
    uint32_t i = rl_drawpair_add(M.pairs, &k, place);
    if (i == RL_DRAWPAIR_NONE)
        return;
    uint32_t c = M.in_cur;
    if (i >= M.in_cap[c]) {
        uint32_t cap = M.in_cap[c] ? M.in_cap[c] * 2 : 1024;
        uint64_t *h = realloc(M.in_hash[c], 2 * cap * sizeof *h);
        if (!h)
            return;
        M.in_hash[c] = h;
        uint32_t *o = realloc(M.copy_off[c], (size_t)cap * NVN_UBO_SLOTS * sizeof *o);
        if (o)
            M.copy_off[c] = o;
        uint16_t *l = realloc(M.copy_len[c], (size_t)cap * NVN_UBO_SLOTS * sizeof *l);
        if (l)
            M.copy_len[c] = l;
        if (!o || !l)
            return;
        M.in_cap[c] = cap;
    }
    if (M.found && !M.cam_hash[c]) {
        uint64_t a = gs->ubo[NVN_STAGE_VERTEX][M.bank].addr + M.off;
        if (gs->ubo[NVN_STAGE_VERTEX][M.bank].addr && nvn_gpu_mapped(a, 64))
            M.cam_hash[c] = hash_words(1, r->mem + nvn_gpu_guest(a), 64);
    }
    uint64_t h = 0xcbf29ce484222325ull;
    if (i == 0)
        M.blob_len[c] = 0;
    for (uint32_t b = 0; b < NVN_UBO_SLOTS; b++) {
        uint64_t a = gs->ubo[NVN_STAGE_VERTEX][b].addr;
        M.copy_len[c][i * NVN_UBO_SLOTS + b] = 0;
        if (!a || a == M.addr[b])
            continue;
        h = hash_range(r, h, a, gs->ubo[NVN_STAGE_VERTEX][b].size, 4096);
        uint32_t n = (uint32_t)(gs->ubo[NVN_STAGE_VERTEX][b].size < COPY_BYTES ? gs->ubo[NVN_STAGE_VERTEX][b].size
                                                                                 : COPY_BYTES);
        if (!n || !nvn_gpu_mapped(a, n))
            continue;
        if (M.blob_len[c] + n > M.blob_cap[c]) {
            uint32_t cap = M.blob_cap[c] ? M.blob_cap[c] * 2 : 1u << 20;
            uint8_t *nb = realloc(M.blob[c], cap);
            if (!nb)
                continue;
            M.blob[c] = nb;
            M.blob_cap[c] = cap;
        }
        memcpy(M.blob[c] + M.blob_len[c], r->mem + nvn_gpu_guest(a), n);
        M.copy_off[c][i * NVN_UBO_SLOTS + b] = M.blob_len[c];
        M.copy_len[c][i * NVN_UBO_SLOTS + b] = (uint16_t)n;
        M.blob_len[c] += n;
    }
    uint64_t hs = 0xcbf29ce484222325ull, before = M.obj_bytes;
    for (uint32_t s = 0; s < NVN_STORAGE_SLOTS; s++)
        hs = hash_range(r, hs, gs->gstorage[NVN_STAGE_VERTEX][s].addr, gs->gstorage[NVN_STAGE_VERTEX][s].size, 65536);
    if (M.obj_bytes != before) {
        M.obj_storage_draws++;
        M.obj_storage_bytes += M.obj_bytes - before;
    }
    M.in_hash[c][2 * i] = h;
    M.in_hash[c][2 * i + 1] = hs;
    M.obj_ns += (now_s() - t0) * 1e9;
}

/** @brief Pairs the frame's draws with the frame before's and counts the moved ones; starts the next frame. */
static void objects_end_frame(void)
{
    if (!M.pairs)
        return;
    double t0 = now_s();
    uint32_t n = rl_drawpair_count(M.pairs), c = M.in_cur;
    uint32_t *before = n ? malloc(n * sizeof *before) : NULL;
    bool known = M.cam_hash[c] && M.cam_hash[c ^ 1], still = known && M.cam_hash[c] == M.cam_hash[c ^ 1];
    uint64_t bank_before = M.obj_bank_moved;
    if (before) {
        rl_drawpair_pair(M.pairs, before);
        for (uint32_t i = 0; i < n; i++) {
            if (before[i] == RL_DRAWPAIR_NONE)
                M.obj_new++;
            else {
                bool bank = M.in_hash[c][2 * i] != M.in_hash[c ^ 1][2 * before[i]];
                if (still && bank) {
                    uint32_t changed = 0;
                    for (uint32_t b = 0; b < NVN_UBO_SLOTS; b++) {
                        uint32_t la = M.copy_len[c][i * NVN_UBO_SLOTS + b];
                        uint32_t lb = M.copy_len[c ^ 1][before[i] * NVN_UBO_SLOTS + b];
                        const uint8_t *pa = M.blob[c] + M.copy_off[c][i * NVN_UBO_SLOTS + b];
                        const uint8_t *pb = M.blob[c ^ 1] + M.copy_off[c ^ 1][before[i] * NVN_UBO_SLOTS + b];
                        for (uint32_t w = 0; w < (la < lb ? la : lb) / 16; w++)
                            if (memcmp(pa + 16 * w, pb + 16 * w, 16)) {
                                M.row_changed[b][w]++;
                                changed++;
                            }
                    }
                    M.rows_hist[changed <= 1 ? 0 : changed <= 4 ? 1 : changed <= 8 ? 2 : 3]++;
                }
                bool storage = M.in_hash[c][2 * i + 1] != M.in_hash[c ^ 1][2 * before[i] + 1];
                M.obj_bank_moved += bank;
                M.obj_storage_moved += storage;
                if (bank || storage)
                    M.obj_moved++;
                else
                    M.obj_same++;
            }
        }
        M.obj_draws += n;
        free(before);
        if (known) {
            *(still ? &M.still_frames : &M.moving_frames) += 1;
            *(still ? &M.still_bank_moved : &M.moving_bank_moved) += M.obj_bank_moved - bank_before;
            *(still ? &M.still_draws : &M.moving_draws) += n;
        }
    }
    M.cam_hash[c ^ 1] = 0;
    rl_drawpair_begin(M.pairs);
    M.in_cur ^= 1;
    M.obj_ns += (now_s() - t0) * 1e9;
}

typedef struct depth_grid {
    VkFormat format;
    VkImage image;
    VkDeviceMemory memory;
} depth_grid;

static depth_grid depth_grids[] = {
    { .format = VK_FORMAT_D16_UNORM },
    { .format = VK_FORMAT_D32_SFLOAT },
    { .format = VK_FORMAT_D32_SFLOAT_S8_UINT },
};

static VkImage depth_grid_image(const vimg *depth)
{
    depth_grid *grid = NULL;
    for (size_t i = 0; i < sizeof depth_grids / sizeof depth_grids[0]; ++i)
        if (depth_grids[i].format == depth->format) {
            grid = &depth_grids[i];
            break;
        }
    if (!grid)
        return 0;
    if (grid->image)
        return grid->image;
    VkFormatProperties props;
    VK(vkGetPhysicalDeviceFormatProperties)(g.phys, depth->format, &props);
    const VkFormatFeatureFlags usage = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    if ((props.optimalTilingFeatures & usage) != usage)
        return 0;
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                             .imageType = VK_IMAGE_TYPE_2D,
                             .format = depth->format,
                             .extent = { RL_CAMFIND_W, RL_CAMFIND_H, 1 },
                             .mipLevels = 1,
                             .arrayLayers = 1,
                             .samples = VK_SAMPLE_COUNT_1_BIT,
                             .tiling = VK_IMAGE_TILING_OPTIMAL,
                             .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    VkImage image;
    if (VK(vkCreateImage)(g.dev, &ci, NULL, &image) != VK_SUCCESS)
        return 0;
    VkMemoryRequirements req;
    VK(vkGetImageMemoryRequirements)(g.dev, image, &req);
    int32_t type = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)type };
    VkDeviceMemory memory = 0;
    VkResult allocated = type >= 0 ? VK(vkAllocateMemory)(g.dev, &ai, NULL, &memory) : VK_ERROR_FEATURE_NOT_PRESENT;
    if (allocated != VK_SUCCESS || VK(vkBindImageMemory)(g.dev, image, memory, 0) != VK_SUCCESS) {
        VK(vkDestroyImage)(g.dev, image, NULL);
        if (allocated == VK_SUCCESS)
            VK(vkFreeMemory)(g.dev, memory, NULL);
        return 0;
    }
    grid->image = image;
    grid->memory = memory;
    return image;
}

static bool exact_depth_scale(uint32_t span, uint32_t grid)
{
    return span % grid == 0 && (span / grid & 1u);
}

static void blit_depth_grid(const record *rc, const vimg *depth, VkImage grid)
{
    VkImageAspectFlags depth_aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
    VkImageAspectFlags layout_aspects = depth_aspect;
    if (depth->format == VK_FORMAT_D32_SFLOAT_S8_UINT)
        layout_aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;
    VkImageMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                     .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                                     .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                     .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                     .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                     .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .image = grid,
                                     .subresourceRange = { layout_aspects, 0, 1, 0, 1 } };
    VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                             0, NULL, 0, NULL, 1, &barrier);
    VkImageBlit blit = { .srcSubresource = { depth_aspect, 0, 0, 1 },
                         .srcOffsets = { { (int32_t)rc->x, (int32_t)rc->y, 0 },
                                         { (int32_t)(rc->x + rc->w), (int32_t)(rc->y + rc->h), 1 } },
                         .dstSubresource = { depth_aspect, 0, 0, 1 },
                         .dstOffsets = { { 0, 0, 0 }, { RL_CAMFIND_W, RL_CAMFIND_H, 1 } } };
    VK(vkCmdBlitImage)(g.cb, depth->image, VK_IMAGE_LAYOUT_GENERAL, grid, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       1, &blit, VK_FILTER_NEAREST);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                             0, NULL, 0, NULL, 1, &barrier);
    VkBufferImageCopy out = { .imageSubresource = { depth_aspect, 0, 0, 1 },
                              .imageExtent = { RL_CAMFIND_W, RL_CAMFIND_H, 1 } };
    VK(vkCmdCopyImageToBuffer)(g.cb, grid, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rc->st.buf, 1, &out);
}

static bool sample_depth(replay *r, record *rc, vimg *d)
{
    rc->value = 0;
    if (!d->image || d->ci.samples != VK_SAMPLE_COUNT_1_BIT || !(d->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
        !rc->w || !rc->h || rc->x > d->ci.extent.width || rc->w > d->ci.extent.width - rc->x ||
        rc->y > d->ci.extent.height || rc->h > d->ci.extent.height - rc->y)
        return false;
    if (!rc->st.buf && !nvn_vk_readback_new(&rc->st, SAMPLES * 4))
        return false;
    if (!nvn_vk_begin(r))
        return false;
    VkImage grid = 0;
    if (d->ci.tiling == VK_IMAGE_TILING_OPTIMAL && d->ci.imageType == VK_IMAGE_TYPE_2D &&
        exact_depth_scale(rc->w, RL_CAMFIND_W) && exact_depth_scale(rc->h, RL_CAMFIND_H))
        grid = depth_grid_image(d);
    nvn_vk_barrier(g.cb);
    if (grid) {
        blit_depth_grid(rc, d, grid);
    } else {
        static VkBufferImageCopy regions[SAMPLES];
        for (uint32_t y = 0; y < RL_CAMFIND_H; y++)
            for (uint32_t x = 0; x < RL_CAMFIND_W; x++) {
                VkBufferImageCopy *b = &regions[y * RL_CAMFIND_W + x];
                *b = (VkBufferImageCopy){
                    .bufferOffset = (VkDeviceSize)(y * RL_CAMFIND_W + x) * 4,
                    .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 },
                    .imageOffset = { (int32_t)(rc->x + (2 * x + 1) * rc->w / (2 * RL_CAMFIND_W)),
                                     (int32_t)(rc->y + (2 * y + 1) * rc->h / (2 * RL_CAMFIND_H)), 0 },
                    .imageExtent = { 1, 1, 1 },
                };
            }
        VK(vkCmdCopyImageToBuffer)(g.cb, d->image, VK_IMAGE_LAYOUT_GENERAL, rc->st.buf, SAMPLES, regions);
    }
    nvn_vk_barrier(g.cb);
    rc->format = d->format;
    rc->packed_d16 = grid && d->format == VK_FORMAT_D16_UNORM;
    if (g.timeline_ok)
        rc->value = g.timeline_value + 1;
    return true;
}

/** @brief Reads rc's samples once the device has finished them; false while it has not. */
static bool samples_ready(record *rc)
{
    if (rc->have_depth)
        return true;
    if (!rc->value || !g.timeline_ok)
        return false;
    uint64_t v = 0;
    VK(vkGetSemaphoreCounterValue)(g.dev, g.timeline, &v);
    if (v < rc->value)
        return false;
    uint32_t w[SAMPLES];
    size_t bytes = rc->packed_d16 ? sizeof w / 2 : sizeof w;
    if (!nvn_vk_read_bytes(w, rc->st.map, bytes))
        return false;
    for (uint32_t i = 0; i < SAMPLES; i++) {
        if (rc->format == VK_FORMAT_D24_UNORM_S8_UINT || rc->format == VK_FORMAT_X8_D24_UNORM_PACK32)
            rc->depth[i] = (float)(w[i] & 0xffffffu) / 16777215.0f;
        else if (rc->format == VK_FORMAT_D16_UNORM) {
            uint16_t value;
            memcpy(&value, (const uint8_t *)w + i * (rc->packed_d16 ? 2u : 4u), sizeof value);
            rc->depth[i] = (float)value / 65535.0f;
        } else
            memcpy(&rc->depth[i], &w[i], 4);
    }
    rc->have_depth = true;
    return true;
}

bool nvn_motion_depth_for_test(replay *r, vimg *d, const uint32_t rect[4], float *out)
{
    record rc = { .x = rect[0], .y = rect[1], .w = rect[2], .h = rect[3] };
    uint64_t submitted = nvn_vk_submitted();
    bool recorded = sample_depth(r, &rc, d);
    bool pending = recorded && rc.value == g.timeline_value + 1 && nvn_vk_submitted() == submitted &&
                   !samples_ready(&rc);
    VkSemaphoreWaitInfo wait = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
                                 .semaphoreCount = 1, .pSemaphores = &g.timeline, .pValues = &rc.value };
    bool ok = nvn_vk_flush(r) && pending && VK(vkWaitSemaphores)(g.dev, &wait, UINT64_C(1000000000)) == VK_SUCCESS;
    if (ok && samples_ready(&rc))
        memcpy(out, rc.depth, sizeof rc.depth);
    else
        ok = false;
    if (rc.st.buf)
        nvn_vk_staging_free(&rc.st);
    return ok;
}

/** @brief The 16 floats at off of bank b of rc, or NULL. */
static const float *mat_at(const record *rc, uint32_t b, uint32_t off)
{
    if (b >= NVN_UBO_SLOTS || off + 64 > rc->len[b] || off % 16)
        return NULL;
    uint64_t rows = 0xfull << (off / 16);
    return (rc->shared[b] & rows) == rows ? (const float *)(rc->bank[b] + off) : NULL;
}

typedef struct camera_lock {
    bool found;
    uint64_t program;
    uint32_t bank, off, flags;
} camera_lock;

typedef struct camera_finalist {
    double sparse, full;
    uint32_t bank, off, flags;
} camera_finalist;

typedef struct camera_verdict {
    double best, still;
    uint32_t bank, off, flags, candidates, finalist_count;
    bool moved, comparable;
    camera_finalist finalists[3];
} camera_verdict;

static void search(const record *a, const record *b, camera_lock held, camera_verdict *v)
{
    *v = (camera_verdict){ .best = -1, .still = -1 };
    if (!a->banks_taken || !b->banks_taken || a->program != b->program || (held.found && a->program != held.program))
        return;
    v->comparable = true;
    v->still = rl_camfind_score(NULL, NULL, RL_CAMFIND_Y_UP | RL_CAMFIND_DEPTH_MINUS_ONE, a->depth, b->depth, TOL);
    uint32_t n = 0, scan = 0;
    struct topc {
        double s;
        uint32_t k, off, f, order;
        const float *cur, *prev;
    } top[3];
    uint32_t ntop = 0;
    for (uint32_t k = 0; k < NVN_UBO_SLOTS && n < MAX_CANDIDATES; k++)
        for (uint32_t off = 0; off + 64 <= a->len[k] && n < MAX_CANDIDATES; off += 16) {
            /* Once a camera holds, only it is scored: the search runs again when it stops holding. */
            if (held.found && (k != held.bank || off != held.off))
                continue;
            const float *cur = mat_at(a, k, off), *prev = mat_at(b, k, off);
            if (!cur || !prev)
                continue;
            for (uint32_t layout = 0; layout < 2; layout++) {
                uint32_t lf = layout ? RL_CAMFIND_COLUMN_MAJOR : 0;
                if (held.found && lf != (held.flags & RL_CAMFIND_COLUMN_MAJOR))
                    continue;
                /* Only candidates that changed count against the limit: a bank of unchanged perspective-looking
                 * constants before the camera's bank must not use it up. */
                if (!memcmp(cur, prev, 64) || !rl_camfind_perspective(cur, lf) || !rl_camfind_perspective(prev, lf))
                    continue;
                /* A world-to-view matrix scores perfectly on depth too (P10: bank 2 +0x1e0); only a projection whose
                 * x and y focal lengths fit the scene's rectangle is a camera. */
                if (!rl_camfind_fits_image(cur, lf, a->w, a->h))
                    continue;
                n++;
                v->moved = true;
                for (uint32_t conv = 0; conv < 4; conv++) {
                    uint32_t f = lf | conv;
                    if (held.found && f != held.flags)
                        continue;
                    double s = held.found ? 2 : rl_camfind_score_sparse(cur, prev, f, a->depth, b->depth, TOL);
                    uint32_t order = scan++;
                    uint32_t at = ntop;
                    while (at && s > top[at - 1].s)
                        --at;
                    if (at == 3)
                        continue;
                    if (ntop < 3)
                        ++ntop;
                    for (uint32_t i = ntop - 1; i > at; --i)
                        top[i] = top[i - 1];
                    top[at] = (struct topc){ s, k, off, f, order, cur, prev };
                }
            }
        }
    uint32_t winning_order = UINT32_MAX;
    for (uint32_t i = 0; i < ntop; ++i) {
        const struct topc *t = &top[i];
        double s = rl_camfind_score(t->cur, t->prev, t->f, a->depth, b->depth, TOL);
        if (s > v->best || (s >= 0 && s == v->best && t->order < winning_order)) {
            winning_order = t->order;
            v->best = s;
            v->bank = t->k;
            v->off = t->off;
            v->flags = t->f;
        }
        v->finalists[i] = (camera_finalist){ t->s, s, t->k, t->off, t->f };
    }
    v->candidates = n;
    v->finalist_count = ntop;
}

bool nvn_camera_vote(nvn_camera_votes *window, nvn_camera_key key, bool moved, double best, double still)
{
    if (!moved || !(still >= 0 && still <= 0.90))
        return false;
    uint32_t at = window->next++ % 8;
    window->keys[at] = key;
    window->good[at] = rl_camfind_accepts(best, still) ||
                       (best > 0.75 && 1.0 - best <= 0.5 * (1.0 - still));
    if (!window->good[at])
        return false;
    unsigned votes = 0;
    for (uint32_t i = 0; i < 8; ++i) {
        nvn_camera_key k = window->keys[i];
        votes += window->good[i] && k.program == key.program && k.bank == key.bank && k.off == key.off &&
                 k.flags == key.flags;
    }
    return votes >= 3;
}

static void judge(const record *a, const record *b, const camera_verdict *v)
{
    if (!v->comparable)
        return;
    double best = v->best, still = v->still;
    uint32_t bb = v->bank, bo = v->off, bf = v->flags, n = v->candidates;
    bool moved = v->moved;
    if (M.log > 0)
        for (uint32_t i = 0; i < v->finalist_count; ++i) {
            const camera_finalist *t = &v->finalists[i];
            rl_log(RL_LOG_INFO, "nvn", "motion finalist: bank %u +0x%x f%u sparse %.3f full %.3f", t->bank, t->off,
                   t->flags, t->sparse, t->full);
        }
    M.checks++;
    if (M.log > 0) {
        uint32_t zero = 0, one = 0, inside = 0;
        float lo = 2, hi = -1;
        for (uint32_t i = 0; i < SAMPLES; i++) {
            float d = a->depth[i];
            zero += d <= 0.0f;
            one += d >= 1.0f;
            if (d > 0.0f && d < 1.0f) {
                inside++;
                lo = d < lo ? d : lo;
                hi = d > hi ? d : hi;
            }
        }
        rl_log(RL_LOG_INFO, "nvn",
               "motion check: scene %ux%u at %u,%u of %ux%u, depth format %d%s: %u samples at 0, %u at 1, %u between "
               "(%.6f to %.6f)",
               a->w, a->h, a->x, a->y, M.depth ? M.depth->d.width : 0, M.depth ? M.depth->d.height : 0, (int)a->format,
               a->inverted ? " reversed" : "", zero, one, inside, (double)lo, (double)hi);
    }
    if (M.log > 0 && !moved) {
        uint32_t shared = 0;
        for (uint32_t k = 0; k < NVN_UBO_SLOTS; k++)
            shared += (uint32_t)__builtin_popcountll(a->shared[k]);
        rl_log(RL_LOG_INFO, "nvn", "motion check: frames %llu and %llu, %u shared rows, bank 0 +0x30 %s",
               (unsigned long long)b->frame, (unsigned long long)a->frame, shared,
               mat_at(a, 0, 0x30) && mat_at(b, 0, 0x30) ? (memcmp(mat_at(a, 0, 0x30), mat_at(b, 0, 0x30), 64) ? "moved" : "same") : "not shared");
    }
    /* A camera found stays while the bank slot the scene's draws read still carries the same kind of camera
     * (rl_camfind_same_kind: a finite perspective with a rigid view, the projection's aspect, centre and depth row as
     * when it was found; a zoom keeps it). Anything else written there is a cut: the search runs again. A frame whose
     * draws did not read the slot (not shared) says nothing. Never judged from depth scores: while the player walks,
     * the player, other characters and grass moving on their own pull a right camera's score under a still one's. */
    if (M.found) {
        const float *cur = mat_at(a, M.bank, M.off);
        const char *why = cur ? rl_camfind_kind_why(cur, M.ref, M.flags) : NULL;
        if (why) {
            rl_log(RL_LOG_INFO, "nvn", "motion: the camera at vertex bank %u +0x%x is no longer the camera it was found "
                   "as (another kind of matrix written there: %s); frame %llu scene %ux%u from %u draws, bank %u at 0x%llx "
                   "len %u, %u of its rows shared, held to end %d, row +0x%x: %g %g %g %g",
                   M.bank, M.off, why, (unsigned long long)a->frame, a->w, a->h, a->scene_draws, M.bank,
                   (unsigned long long)a->addr[M.bank], a->len[M.bank],
                   (uint32_t)__builtin_popcountll(a->shared[M.bank]), a->held_to_end[M.bank], M.off, (double)cur[0],
                   (double)cur[1], (double)cur[2], (double)cur[3]);
            char ms[2][16 * 16];
            for (int k = 0; k < 2; k++) {
                const float *mm = k ? cur : M.ref;
                char *o = ms[k];
                o += snprintf(o, sizeof ms[k], "0x");
                for (int i = 0; i < 16; i++) {
                    uint32_t w;
                    memcpy(&w, mm + i, 4);
                    o += snprintf(o, sizeof ms[k] - (size_t)(o - ms[k]), "%08x", w);
                }
            }
            rl_log(RL_LOG_INFO, "nvn", "motion: dropped camera words: found %s, now %s, flags %u", ms[0], ms[1], M.flags);
            M.found = false;
            M.votes = (nvn_camera_votes){ 0 };
        }
    }
    M.candidate_frame = a->frame;
    M.last_score = best;
    M.last_still = still;
    M.last_program = a->program;
    M.last_bank = bb;
    M.last_off = bo;
    M.last_flags = bf;
    if (M.log > 0)
        rl_log(RL_LOG_INFO, "nvn", "motion check: %u candidates, best bank %u +0x%x flags %u scores %.3f, still camera %.3f%s", n, bb, bo,
               bf, best, still, moved ? "" : " (no candidate moved)");
    if (!M.found && nvn_camera_vote(&M.votes, (nvn_camera_key){ a->program, bb, bo, bf }, moved, best, still)) {
        M.found = true;
        M.program = a->program;
        memcpy(M.ref, mat_at(a, bb, bo), sizeof M.ref);
        M.bank = bb;
        M.off = bo;
        M.flags = bf;
        {
            char hx[16 * 8 + 3] = "0x";
            for (int i = 0; i < 16; i++) {
                uint32_t w32;
                memcpy(&w32, M.ref + i, 4);
                snprintf(hx + 2 + i * 8, 9, "%08x", w32);
            }
            rl_log(RL_LOG_INFO, "nvn", "motion: found camera words %s flags %u scene %ux%u", hx, bf, a->w, a->h);
        }
        rl_log(RL_LOG_INFO, "nvn",
               "motion: the scene's camera is vertex bank %u +0x%x of program 0x%llx (%s major, clip y %s, "
               "depth %s%s), reprojected depth holds for %.0f%% against %.0f%% for still, scene %ux%u at %u,%u",
               bb, bo, (unsigned long long)a->program, bf & RL_CAMFIND_COLUMN_MAJOR ? "column" : "row", bf & RL_CAMFIND_Y_UP ? "up" : "down",
               bf & RL_CAMFIND_DEPTH_MINUS_ONE ? "-1..1" : "0..1", a->inverted ? ", reversed" : "", best * 100,
               still * 100, a->w, a->h, a->x, a->y);
    }
}

/**
 * @brief RELIFT_NVN_MOTION_DUMP=<dir>: writes one check to <dir>/check-<frame>.bin for runtime/tools/camdump.py: the
 * best candidate's matrices and both frames' depth samples, render rectangles and whether guest memory at the
 * candidate's bank still held the snapshot when the scene's draws ended and now (two frames later).
 */
static void dump_check(replay *r, const record *a, const record *b)
{
    if (!M.dump[0])
        return;
    char path[600];
    snprintf(path, sizeof path, "%s/check-%08llu.bin", M.dump, (unsigned long long)a->frame);
    FILE *f = fopen(path, "wb");
    if (!f)
        return;
    uint32_t hdr[8] = { 0x46434c52u, 1, (uint32_t)a->frame, (uint32_t)b->frame, M.last_bank, M.last_off,
                        M.last_flags, M.found };
    double sc[2] = { M.last_score, M.last_still };
    fwrite(hdr, sizeof hdr, 1, f);
    fwrite(sc, sizeof sc, 1, f);
    const record *rs[2] = { a, b };
    for (int i = 0; i < 2; i++) {
        const record *rc = rs[i];
        uint32_t k = M.last_bank < NVN_UBO_SLOTS ? M.last_bank : 0;
        bool now = rc->len[k] && nvn_gpu_mapped(rc->addr[k], rc->len[k]) &&
                   !memcmp(rc->bank[k], r->mem + nvn_gpu_guest(rc->addr[k]), rc->len[k]);
        uint32_t meta[8] = { rc->x, rc->y, rc->w, rc->h, rc->inverted, rc->held_to_end[k], now,
                             (uint32_t)(rc->addr[k] & 0xffffffffu) };
        float m[16] = { 0 };
        const float *p = mat_at(rc, k, M.last_off);
        if (p)
            memcpy(m, p, sizeof m);
        fwrite(meta, sizeof meta, 1, f);
        fwrite(m, sizeof m, 1, f);
        fwrite(rc->depth, sizeof rc->depth, 1, f);
    }
    fclose(f);
}

static struct {
    pthread_mutex_t mutex;
    pthread_cond_t ready;
    enum { CAMERA_IDLE, CAMERA_PENDING, CAMERA_COMPLETE } state;
    bool started;
    uint64_t epoch;
    record a, b;
    camera_verdict verdict;
    double ns;
} W = { .mutex = PTHREAD_MUTEX_INITIALIZER, .ready = PTHREAD_COND_INITIALIZER };

static void *camera_worker(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&W.mutex);
    for (;;) {
        while (W.state != CAMERA_PENDING)
            pthread_cond_wait(&W.ready, &W.mutex);
        pthread_mutex_unlock(&W.mutex);
        double start = now_s();
        search(&W.a, &W.b, (camera_lock){ 0 }, &W.verdict);
        double elapsed = (now_s() - start) * 1e9;
        pthread_mutex_lock(&W.mutex);
        W.ns = elapsed;
        W.state = CAMERA_COMPLETE;
    }
    return NULL;
}

static void copy_for_search(record *out, const record *in)
{
    memcpy(out, in, offsetof(record, st));
    out->format = in->format;
    memcpy(out->depth, in->depth, sizeof out->depth);
}

static bool submit_search(const record *a, const record *b)
{
    pthread_mutex_lock(&W.mutex);
    bool idle = W.state == CAMERA_IDLE;
    if (idle && !W.started) {
        pthread_t thread;
        idle = pthread_create(&thread, NULL, camera_worker, NULL) == 0;
        if (idle) {
            W.started = true;
            pthread_detach(thread);
        }
    }
    if (idle) {
        copy_for_search(&W.a, a);
        copy_for_search(&W.b, b);
        W.epoch = M.search_epoch;
        W.state = CAMERA_PENDING;
        pthread_cond_signal(&W.ready);
    }
    pthread_mutex_unlock(&W.mutex);
    return idle;
}

static void collect_search(replay *r)
{
    pthread_mutex_lock(&W.mutex);
    bool complete = W.state == CAMERA_COMPLETE;
    pthread_mutex_unlock(&W.mutex);
    if (!complete)
        return;
    M.worker_ns += W.ns;
    if (r && W.epoch == M.search_epoch && !M.found) {
        judge(&W.a, &W.b, &W.verdict);
        if (W.verdict.comparable)
            dump_check(r, &W.a, &W.b);
    }
    pthread_mutex_lock(&W.mutex);
    W.state = CAMERA_IDLE;
    pthread_mutex_unlock(&W.mutex);
}

/** @brief The device as relift's stages take it. */
static rl_post_device device(void)
{
    void (*raw)(void) = g.fns.f[VKG_vkGetDeviceProcAddr];
    rl_post_device d = {
        .instance = (uint64_t)(uintptr_t)g.instance,
        .physical_device = (uint64_t)(uintptr_t)g.phys,
        .device = (uint64_t)(uintptr_t)g.dev,
        .queue = (uint64_t)(uintptr_t)g.queue,
        .queue_family = g.family,
        .asr_supported = g.asr_supported,
    };
    memcpy(&d.get_device_proc_addr, &raw, sizeof raw);
    return d;
}

/** @brief A motion field for this frame from its depth and the camera found (g.cb open). */
static void field(replay *r, const record *now, const record *before)
{
    uint64_t program = M.found ? M.program : M.last_program;
    if (!now->banks_taken || !before->banks_taken || now->program != program || before->program != program)
        return;
    uint32_t bank = M.found ? M.bank : M.last_bank, off = M.found ? M.off : M.last_off;
    uint32_t flags = M.found ? M.flags : M.last_flags;
    const float *cur = mat_at(now, bank, off), *prev = mat_at(before, bank, off);
    if (!cur || !prev)
        return;
    float c[16], p[16];
    rl_camfind_row_major(cur, flags, c);
    rl_camfind_row_major(prev, flags, p);
    rl_upscale_inputs in = {
        .depth_inverted = now->inverted,
        .camera_motion = true,
        .clip_y_up = (flags & RL_CAMFIND_Y_UP) != 0,
        .depth_minus_one = (flags & RL_CAMFIND_DEPTH_MINUS_ONE) != 0,
        .in = { now->x, now->y, now->w, now->h },
        .out_rect = { 0, 0, now->w, now->h },
        .out = { .handle = 1, .width = now->w, .height = now->h },
    };
    if (M.crop[2] && M.crop[3] && (M.crop[2] != now->w || M.crop[3] != now->h)) {
        /* The scene is resolved into the display crop (a dynamic resolution): the field is the crop's size, the
         * depth read under each crop pixel (depth_rect), so the scene upscaler and frame generation share it. */
        in.depth_rect = in.in;
        in.in = (rl_upscale_rect){ 0, 0, M.crop[2], M.crop[3] };
        in.out_rect = in.in;
        in.out.width = M.crop[2];
        in.out.height = M.crop[3];
    }
    if (U.choice == RL_UPSCALE_FSR4 || rl_sceneup_choice() == RL_UPSCALE_FSR4) {
        rl_camfind_projection(c, in.depth_minus_one, in.depth_inverted, &in.camera_near, &in.camera_far,
                              &in.camera_fov);
        in.frame_ms = M.frame_ms;
    }
    memcpy(in.view_proj, c, sizeof c);
    in.has_view_proj = true;
    if (!rl_upscale_reprojection(c, p, in.reproject)) {
        if (!M.found)
            return;
        in.reset = true;
    }
    /* The scene was drawn with relift's jitter (in the crop's pixels): the motion takes it off. */
    jitter_of_frame(in.jitter);
    VkImageView v = nvn_vk_view(M.depth, VK_IMAGE_VIEW_TYPE_2D, NULL);
    if (!v)
        return;
    in.depth = (rl_upscale_image){ .handle = (uint64_t)(uintptr_t)v, .width = M.depth->d.width,
                                   .height = M.depth->d.height, .image = (uint64_t)(uintptr_t)M.depth->image,
                                   .format = (int32_t)M.depth->format };
    rl_post_device d = device();
    if (!nvn_vk_begin(r))
        return;
    nvn_vk_barrier(g.cb);
    /* The capture records g.cb on this thread outside VK(): the recorder hands the batch back first (its pass ended,
     * every call made) and stays off for the rest of it, object hook included. */
    nvn_rec_external(g.cb);
    if (!M.found) {
        /* A tentative field is checked against optical flow, never used to upscale the scene. */
        if (rl_fg_capture_camera(&d, (uint64_t)(uintptr_t)g.cb, &in, true) && M.log)
            rl_log(RL_LOG_INFO, "nvn", "motion: tentative field %llu bank %u +0x%x flags %u, score %.3f vs %.3f",
                   (unsigned long long)rl_fg_latest(), bank, off, flags, M.last_score, M.last_still);
        nvn_vk_barrier(g.cb);
        return;
    }
    nvn_objmotion_field_for(now->om_gen);
    nvn_gpuprof_mark_kinds();
    U.staged_ok = rl_motion_camera(&d, (uint64_t)(uintptr_t)g.cb, &in, &U.staged);
    nvn_vk_command_note();
    nvn_gpuprof_mark("camera motion");
    U.staged_frame = M.frames;
    if (U.staged_ok && rl_fg_wanted()) {
        uint64_t before_capture = rl_fg_latest();
        rl_fg_capture(&d, (uint64_t)(uintptr_t)g.cb, &U.staged);
        U.staged.motion_captured = rl_fg_latest() != before_capture;
    }
    nvn_objmotion_field_done();
    nvn_vk_barrier(g.cb);
}

void nvn_motion_present(replay *r, const vimg *target, const uint32_t rect[4], uint32_t interval)
{
    bool expected_hud = M.ui_target || U.active;
    M.hud_refused = false;
    M.hud_field = 0;
    /* The next scene runs before its own present. Use the last guest-requested cadence, not host replay time. */
    M.frame_ms = interval ? (float)((double)interval * nvn_vsync_period() / 1e6) : 0;
    /* The scene was upscaled and its UI drawn at the native size: show that when the frame's picture is the copy of
     * the scene's target made after the UI (else the frame shows what the game made, without the UI drawn natively). */
    U.shown = U.active && target == M.final_copy && target != U.scene && !memcmp(rect, M.crop, sizeof M.crop);
    if (U.active && !U.shown)
        rl_log(RL_LOG_WARN, "nvn", "scene upscale: the frame's picture is not the scene's target copied after its UI; "
                                   "shown as the game made it");
    if (U.shown) {
        /* The game samples the sRGB target into the UNORM display image. A byte copy bypasses that decode and
         * washes out both the scene and the UI. Do the same conversion after the last native draw, not before it. */
        rl_upscale_image native = { .handle = (uint64_t)(uintptr_t)U.store, .width = U.w, .height = U.h,
                                    .image = (uint64_t)(uintptr_t)U.image, .format = VK_FORMAT_R8G8B8A8_UNORM };
        U.shown = nvn_vk_begin(r);
        if (U.shown) {
            nvn_vk_barrier(g.cb);
            nvn_rec_external(g.cb);
            nvn_gpuprof_mark_kinds();
            U.shown = rl_sceneup_finish(U.u, (uint64_t)(uintptr_t)g.cb, &native, U.diff ? &U.guest : NULL);
            nvn_vk_command_note();
            nvn_gpuprof_mark("scene finish");
            nvn_vk_barrier(g.cb);
        }
        if (!U.shown)
            sceneup_fall(5);
    }
    U.last = U.shown;
    U.active = U.pass_native = U.diff = false;
    U.stuck_sum += U.stuck;
    U.stuck = 0;
    native_dig();
    uint64_t token = M.ui_token && M.ui_layer.handle && !M.ui_failed && target == M.hud_copy &&
                     !memcmp(rect, M.crop, sizeof M.crop) ? M.ui_token : 0;
    memcpy(M.crop, rect, sizeof M.crop);
    M.ui_token = 0;
    M.ui_layer = (rl_upscale_image){ 0 };
    M.resolve = M.ui_target = M.final_copy = NULL;
    M.hud_copy = NULL;
    M.ui_failed = M.ui_closed = false;
    nvn_objmotion_frame_end();
    want_now = rl_motion_wanted();
    if (!want_now) {
        ++M.search_epoch;
        collect_search(NULL);
        M.last_score = -1;
        for (uint32_t i = 0; i < RECORDS; ++i)
            M.rec[i].valid = false;
        J.on = false;
        J.depth = NULL;
        M.cur = NULL;
        M.area = 0;
        M.color = M.depth = NULL;
        return;
    }
    if (!M.log_read) {
        M.log_read = true;
        const char *e = getenv("RELIFT_NVN_MOTION_LOG");
        M.log = nvn_motion_log_level(e);
        const char *d = getenv("RELIFT_NVN_MOTION_DUMP");
        if (d && *d)
            snprintf(M.dump, sizeof M.dump, "%s", d);
    }
    double t0 = now_s();
    objects_end_frame();
    record *now = M.cur;
    if (now && (M.draws >= MIN_DRAWS || (M.found && now->banks_taken)) && M.depth) {
        if (M.in_scene)
            end_scene(r);
        /* the frame's deferred field, now that every capture of the frame is in (nvn_objmotion_frame_end ran) */
        uint64_t due;
        /* A game evaluation after the scene ended supersedes the deferred camera estimate. */
        if (nvn_objmotion_field_due(&due) && M.deferred == now && now->om_gen == due &&
            rl_fg_latest() - M.field_seen == M.own_fields) {
            uint64_t had = rl_fg_latest();
            field(r, now, M.deferred_before);
            M.own_fields += rl_fg_latest() - had;
        }
        M.deferred = M.deferred_before = NULL;
        now->frame = M.frames;
        now->have_depth = false;
        now->valid = now->sampled;
        if (now->valid && !g.timeline_ok)
            now->valid = nvn_vk_begin(r) && nvn_vk_submit(r);
    } else if (now) {
        now->valid = false;
    }
    /* Check the two frames before this one, whose samples should be back by now. */
    collect_search(r);
    record *a = &M.rec[(M.frames + RECORDS - 1) % RECORDS], *b = &M.rec[(M.frames + RECORDS - 2) % RECORDS];
    if (M.frames >= 2 && a->valid && b->valid && b->frame + 1 == a->frame && samples_ready(a) && samples_ready(b) &&
        a->value != (uint64_t)-1) {
        if (M.found) {
            camera_verdict verdict;
            search(a, b, (camera_lock){ true, M.program, M.bank, M.off, M.flags }, &verdict);
            judge(a, b, &verdict);
            if (verdict.comparable)
                dump_check(r, a, b);
        } else if (!submit_search(a, b)) {
            ++M.busy_skips;
        }
        a->value = (uint64_t)-1; /* checked: never again */
        a->have_depth = true;
    }
    uint64_t latest = rl_fg_latest();
    M.upscaler_fields = latest - M.field_seen > M.own_fields;
    uint64_t field = M.upscaler_fields || M.own_fields ? latest : 0;
    if (token && rl_fg_scene_attach(token, field, M.field_seen)) {
        latest = rl_fg_latest();
        M.hud_field = latest;
        if (M.log)
            rl_log(RL_LOG_INFO, "nvn", "motion: field %llu uses the scene before UI (%s)",
                   (unsigned long long)latest, M.upscaler_fields ? "upscaler" : field ? "camera" : "optical flow");
    }
    M.hud_refused = rl_fg_wanted() && (expected_hud || M.upscaler_fields) && !M.hud_field;
    M.own_fields = 0;
    M.field_seen = latest;
    M.frames++;
    M.cur = &M.rec[M.frames % RECORDS];
    M.cur->om_gen = nvn_objmotion_gen();
    M.cur->valid = false;
    M.cur->banks_taken = false;
    M.cur->sampled = false;
    M.in_scene = false;
    M.area = 0;
    jitter_next();
    M.color = M.depth = NULL;
    M.draws = M.camera_draws = M.compared = 0;
    M.vp_area = 0;
    M.greater = M.less = 0;
    M.spent_ns += (now_s() - t0) * 1e9;
    if (M.frames - M.since_log >= 300) {
        uint32_t passes = rl_motion_passes();
        uint64_t fields = rl_fg_latest();
        rl_log(RL_LOG_INFO, "nvn",
               "scene upscale: %llu of %llu frames upscaled to %ux%u (%s), %llu not (%s), %llu draws into the scene "
               "left at its size; %u camera motion passes, %llu frame generation fields",
               (unsigned long long)U.ups, (unsigned long long)(M.frames - M.since_log), U.w, U.h,
               U.u ? rl_upscale_name(rl_upscaler_choice(U.u)) : "none", (unsigned long long)U.falls,
               U.why ? U.why : "-", (unsigned long long)U.stuck_sum, passes - U.passes_at,
               (unsigned long long)(fields - U.fields_at));
        rl_log(RL_LOG_INFO, "nvn",
               "jitter: %llu frames jittered (%u phases), %llu scene draws jittered",
               (unsigned long long)J.frames, M.crop[2] && U.w ? rl_jitter_phases(M.crop[2], M.crop[3], U.w, U.h) : 0,
               (unsigned long long)J.applied);
        J.frames = J.applied = 0;
        U.passes_at = passes;
        U.fields_at = fields;
        U.ups = U.falls = U.stuck_sum = 0;
        rl_log(RL_LOG_INFO, "nvn",
               "motion: %.3f ms a frame on replay, %.3f on the search worker, %llu checks (%llu skipped), camera %s, "
               "last best %.3f against still %.3f",
               M.spent_ns / 1e6 / (double)(M.frames - M.since_log), M.worker_ns / 1e6 / (double)(M.frames - M.since_log),
               (unsigned long long)M.checks, (unsigned long long)M.busy_skips, M.found ? "found" : "not found",
               M.last_score, M.last_still);
        M.worker_ns = 0;
        if (M.log == 2) {
            double fr = (double)(M.frames - M.since_log);
            rl_log(RL_LOG_INFO, "nvn",
                   "objects: %.1f depth-tested draws a frame: %.1f paired with the same inputs, %.1f paired with changed "
                   "inputs (moved), %.1f with no pair; %.1f KiB inputs hashed, %.3f ms a frame",
                   M.obj_draws / fr, M.obj_same / fr, M.obj_moved / fr, M.obj_new / fr, M.obj_bytes / 1024.0 / fr,
                   M.obj_ns / 1e6 / fr);
            rl_log(RL_LOG_INFO, "nvn",
                   "objects: of the moved, %.1f a frame with changed banks, %.1f with changed storage; %.1f draws read "
                   "storage (%.1f KiB hashed)",
                   M.obj_bank_moved / fr, M.obj_storage_moved / fr, M.obj_storage_draws / fr,
                   M.obj_storage_bytes / 1024.0 / fr);
            rl_log(RL_LOG_INFO, "nvn",
                   "objects: %.1f depth-tested draws a frame with a position capture variant, %.1f without; vertex "
                   "programs seen %llu with a variant, %llu without",
                   M.obj_variant / fr, M.obj_no_variant / fr, (unsigned long long)M.programs_variant,
                   (unsigned long long)M.programs_no_variant);
            M.obj_variant = M.obj_no_variant = 0;
            rl_log(RL_LOG_INFO, "nvn",
                   "objects: camera unchanged in %llu frames (%.1f draws, %.1f with changed banks a frame), changed in "
                   "%llu (%.1f draws, %.1f with changed banks a frame)",
                   (unsigned long long)M.still_frames, M.still_frames ? M.still_draws / (double)M.still_frames : 0.0,
                   M.still_frames ? M.still_bank_moved / (double)M.still_frames : 0.0,
                   (unsigned long long)M.moving_frames, M.moving_frames ? M.moving_draws / (double)M.moving_frames : 0.0,
                   M.moving_frames ? M.moving_bank_moved / (double)M.moving_frames : 0.0);
            {
                char top[512];
                size_t top_at = 0;
                top[0] = 0;
                for (int k = 0; k < 10; k++) {
                    uint32_t bb = 0, bw = 0, best = 0;
                    for (uint32_t ub = 0; ub < NVN_UBO_SLOTS; ub++)
                        for (uint32_t w = 0; w < COPY_BYTES / 16; w++)
                            if (M.row_changed[ub][w] > best) {
                                best = M.row_changed[ub][w];
                                bb = ub;
                                bw = w;
                            }
                    if (!best)
                        break;
                    M.row_changed[bb][bw] = 0;
                    top_at += (size_t)snprintf(top + top_at, sizeof top - top_at, " c%u+0x%x:%.1f", bb + 3, bw * 16,
                                           M.still_frames ? best / (double)M.still_frames : 0.0);
                    if (top_at >= sizeof top)
                        break;
                }
                rl_log(RL_LOG_INFO, "nvn",
                       "objects: still-camera frames, changed draws by rows changed 1: %llu, 2-4: %llu, 5-8: %llu, 9+: "
                       "%llu; most changed rows (bank+offset: draws a frame):%s",
                       (unsigned long long)M.rows_hist[0], (unsigned long long)M.rows_hist[1],
                       (unsigned long long)M.rows_hist[2], (unsigned long long)M.rows_hist[3], top);
                memset(M.row_changed, 0, sizeof M.row_changed);
                memset(M.rows_hist, 0, sizeof M.rows_hist);
            }
            M.still_frames = M.still_bank_moved = M.still_draws = M.moving_frames = M.moving_bank_moved = 0;
            M.moving_draws = 0;
            M.obj_bank_moved = M.obj_storage_moved = M.obj_storage_draws = M.obj_storage_bytes = 0;
            M.obj_draws = M.obj_same = M.obj_moved = M.obj_new = M.obj_bytes = 0;
            M.obj_ns = 0;
        }
        M.spent_ns = 0;
        M.since_log = M.frames;
    }
}

#ifdef NVN_SPEC_CHECK
uint64_t nvn_spec_motion(void)
{
    uint64_t h = 0;
    SNAP(J.applied);
    return h;
}
#endif