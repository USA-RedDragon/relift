#include "nvn_memory.h"
/**
 * @file nvn_xfb.c
 * @brief NVN transform feedback on the host device, as the NVN2 driver programs the console's GPU (SDK 22 driver
 * sdk.nso, read with runtime/tools/nvn2).
 *
 * The driver's commands:
 *
 * - BindTransformFeedbackBuffer(index, address, size) and BindTransformFeedbackBuffers(first, count, ranges) write
 *   SET_STREAM_OUT_BUFFER_ENABLE/ADDRESS/SIZE of each buffer (a zero address disables it).
 * - BeginTransformFeedback(control) runs macro 0xe06: SET_STREAM_OUTPUT on, SET_STREAM_OUT_BUFFER_LOAD_WRITE_POINTER
 *   of the four buffers 0 (each capture starts at its buffer's first byte), and an inline write of the shadow
 *   SET_STREAM_OUT_CONTROL_STRIDE(0) to the control buffer's word 0.
 * - EndTransformFeedback(control) and PauseTransformFeedback(control) turn the output off and report each buffer's
 *   STREAMING_BYTE_COUNT (one word, sub-reports 0 to 3) to the control buffer's words 1 to 4.
 * - ResumeTransformFeedback(control) loads each buffer's write pointer from words 1 to 4 and turns the output on.
 * - DrawTransformFeedback(mode, control) runs macro 0xe54 with the mode and control words 0 and 1 fetched from
 *   memory: BEGIN(mode), SET_DRAW_AUTO_STRIDE(word 0), DRAW_AUTO(word 1), END: word 1 / word 0 vertices from vertex 0.
 *   SET_DRAW_AUTO_START is never written by the driver; it is taken as 0 (inferred: its reset value is not in the
 *   driver's data).
 *
 * What a program captures is in its GLSLC header; the translation decorates the captured words (interface records
 * NVN_IFACE_XFB give each buffer's stride). Each draw while a capture is on binds the buffers and runs between
 * vkCmdBeginTransformFeedbackEXT and vkCmdEndTransformFeedbackEXT with the queue's counter buffer, which holds each
 * buffer's byte count as the console's write pointer does. Begin, End, Pause and Resume move the counts between it
 * and the control buffer on the device, in command order between full barriers (a fill, a word update, copies), as
 * the console's GPU does, and mark the words they write; where that cannot be done (on_device) they wait for the work
 * before them (nvn_vk_flush) and move the counts on the CPU. DrawTransformFeedback reads words 0 and 1 on the CPU once
 * no work recorded or running may still write them (nvn_draw_indirect_settle). The shadow stride is the stride the
 * last capturing program bound gave buffer 0; a program without a transform feedback section leaves it (the driver
 * writes the registers only for a program with one).
 *
 * A host without VK_EXT_transform_feedback takes the memory path the translation builds for a geometry program with a
 * point list output (relift_gpu_nv's io::xfb): the program writes one record per vertex it emits into a scratch buffer,
 * slot (primitive * invocations + invocation) * max vertices + k, and after the draw the replay waits for it and
 * writes the records that were written, in slot order, into each buffer at its byte count: the words whose layout
 * select byte is not 0xff, as the hardware writes them. As the hardware, a vertex that does not fit in a buffer is not
 * written and its count stops (inferred: the driver's data does not say what the GPU does at the end of a buffer;
 * Vulkan's transform feedback, which the other path runs on, writes no vertex past the buffer either). The memory path
 * draws one instance (a geometry program's primitive id restarts with each instance).
 */
#include "nvn_capture.h"
#include "nvn_module.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/** @brief A control word the replay writes (RELIFT_NVN_REPLAY_WRITES: by nvn_replay_write). */
static void put_word(replay *r, uint64_t at, uint32_t v)
{
    if (nvn_replay_writes_on()) {
        uint8_t b[4];
        rl_st32(b, 0, v);
        nvn_replay_write(NVN_RW_XFB, nvn_guest(r->mem), at, b, sizeof b);
        return;
    }
    nvn_st32(nvn_guest(r->mem), at, v);
}

/** @brief Whether the queue's counter buffer exists (made the first time a capture begins). */
static bool counters(nvn_gfx *st)
{
    return st->xfb.counters.buf || nvn_vk_xfb_counters_new(&st->xfb.counters);
}

/** @brief Notes the stride the program bound to each stage gives buffer 0, as binding it writes the register. */
static int shadow_stride(replay *r)
{
    nvn_gfx *st = r->st;
    for (uint32_t s = 0; s < 5; s++) {
        if (!st->code[s])
            continue;
        const nvn_module *m = nvn_draw_module(r, s);
        if (!m)
            return NVN_PENDING();
        if (m->xfb_mask & 1u)
            st->xfb.stride0 = m->xfb_stride[0];
    }
    return RL_OK;
}

/** @brief The guest address of control word k, checked to be mapped. */
static int control_word(replay *r, uint64_t control, uint32_t k, uint64_t *at)
{
    if (!nvn_gpu_mapped(control + 4u * k, 4)) {
        char where[512];
        nvn_gpu_describe(control + 4u * k, where, sizeof where);
        return nvn_vk_stop(r, "a transform feedback control buffer at 0x%llx is in no pool: %s",
                           (unsigned long long)control, where);
    }
    *at = nvn_gpu_guest(control + 4u * k);
    return RL_OK;
}

/** @brief Control buffers whose word 0 a device-side Begin wrote (GPU address, guest address, stride), most recent first. */
#define STRIDES 16u
static struct { uint64_t control, guest; uint32_t stride; } strides[STRIDES];
static bool have_strides;
static pthread_mutex_t strides_mu = PTHREAD_MUTEX_INITIALIZER;

void nvn_xfb_stride_note(uint64_t control, uint32_t stride)
{
    uint64_t guest = nvn_gpu_guest(control);
    pthread_mutex_lock(&strides_mu);
    uint32_t at = STRIDES - 1;
    for (uint32_t i = 0; i < STRIDES; i++)
        if (strides[i].control == control) {
            at = i;
            break;
        }
    memmove(&strides[1], &strides[0], at * sizeof strides[0]);
    strides[0].control = control;
    strides[0].guest = guest;
    if (stride)
        __atomic_store_n(&have_strides, true, __ATOMIC_RELEASE);
    strides[0].stride = stride; /* 0: no stride is known for the buffer */
    pthread_mutex_unlock(&strides_mu);
}

bool nvn_xfb_stride_known(uint64_t control, uint32_t *stride)
{
    bool ok = false;
    pthread_mutex_lock(&strides_mu);
    for (uint32_t i = 0; i < STRIDES && !ok; i++)
        if (strides[i].stride && strides[i].control == control) {
            *stride = strides[i].stride;
            ok = true;
        }
    pthread_mutex_unlock(&strides_mu);
    return ok;
}

void nvn_xfb_stride_release(uint64_t gpu, uint64_t size)
{
    pthread_mutex_lock(&strides_mu);
    for (uint32_t i = 0; i < STRIDES; i++)
        if (strides[i].control >= gpu && strides[i].control - gpu < size)
            strides[i].stride = 0;
    pthread_mutex_unlock(&strides_mu);
}

bool nvn_xfb_strides_active(void)
{
    return __atomic_load_n(&have_strides, __ATOMIC_ACQUIRE);
}

/* The GPU consumes word 1 in order but the draw bakes word 0 into the command. Invalidate by guest bytes
 * (including aliases and partial writes), not by batch: Begin itself is a write and seeds the cache afterwards. */
void nvn_xfb_stride_written(uint64_t guest, uint64_t size)
{
    if (!size || !__atomic_load_n(&have_strides, __ATOMIC_ACQUIRE))
        return;
    pthread_mutex_lock(&strides_mu);
    bool any = false;
    for (uint32_t i = 0; i < STRIDES; i++) {
        if (strides[i].guest - guest < size || guest - strides[i].guest < 4)
            strides[i].stride = 0;
        any |= strides[i].stride != 0;
    }
    if (!any)
        __atomic_store_n(&have_strides, false, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&strides_mu);
}

void nvn_xfb_stride_forget_all(void)
{
    if (!__atomic_load_n(&have_strides, __ATOMIC_ACQUIRE))
        return;
    pthread_mutex_lock(&strides_mu);
    memset(strides, 0, sizeof strides);
    __atomic_store_n(&have_strides, false, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&strides_mu);
}

/** @brief Waits by settle and count moves on the device since the start (nvn_xfb_moves). */
static uint64_t xfb_moves[2];

/** @brief Waits for the work before the command, so the counters and the control buffer hold what it left. */
static int settle(replay *r)
{
    __atomic_fetch_add(&xfb_moves[0], 1, __ATOMIC_RELAXED);
    return nvn_vk_flush(r) ? RL_OK : nvn_vk_stop(r, "the host device failed a submit");
}

/**
 * @brief Whether Begin, End, Pause and Resume move the byte counts on the device, in stream order, instead of waiting
 * for the work before them and moving the counts on the CPU: with the host's transform feedback, the control buffer's
 * words 0 to 4 in one pool buffer, and replay writes not tracked (RELIFT_NVN_REPLAY_WRITES). The
 * memory path's draws still settle and move the counts on the CPU (nvn_xfb_draw_finish), in the same counter buffer.
 */
static bool on_device(replay *r, uint64_t control, VkBuffer *buf, VkDeviceSize *off)
{
    (void)r;
    void *b = NULL;
    uint64_t o = 0;
    uint64_t words = 4u * (1 + NVN_XFB_BUFFERS);
    bool ok = g.transform_feedback && !nvn_replay_writes_on() &&
              (!control || (nvn_gpu_mapped(control, words) &&
                            nvn_guest_buffer(nvn_gpu_guest(control), words, &b, &o)));
    if (!ok)
        return false;
    *buf = (VkBuffer)b;
    *off = o;
    __atomic_fetch_add(&xfb_moves[1], 1, __ATOMIC_RELAXED);
    return true;
}

/** Upload guest changes before a counter read or partial write, just as for a buffer fill. */
static bool begin_move(replay *r, VkBuffer buf)
{
    return (!buf || !nvn_mirror_buffer(buf) || nvn_mirror_sync(r, false)) && nvn_vk_begin(r);
}

void nvn_xfb_moves(uint64_t out[2])
{
    for (int i = 0; i < 2; i++)
        out[i] = __atomic_load_n(&xfb_moves[i], __ATOMIC_RELAXED);
}

/** @brief DrawTransformFeedback draws since the start by NVN_XFB_AUTO_* kind. */
static uint64_t xfb_autos[NVN_XFB_AUTO_KINDS];

uint32_t nvn_xfb_auto_why(uint32_t limit, uint32_t stride, bool replay_writes, bool buffer)
{
    if (!limit)
        return NVN_XFB_AUTO_NO_EXT;
    if (!stride || stride > limit || stride % 4)
        return NVN_XFB_AUTO_NO_STRIDE;
    return replay_writes ? NVN_XFB_AUTO_REPLAY_WRITES : !buffer ? NVN_XFB_AUTO_NO_BUFFER : NVN_XFB_AUTO_DEVICE;
}

uint32_t nvn_xfb_demote_why(bool indexed, bool gsc, bool trace, bool xfb_record, bool objmotion)
{
    return indexed ? NVN_XFB_AUTO_DEMOTE_INDEXED : gsc ? NVN_XFB_AUTO_DEMOTE_GS : trace ? NVN_XFB_AUTO_DEMOTE_TRACE
           : xfb_record ? NVN_XFB_AUTO_DEMOTE_RECORD : objmotion ? NVN_XFB_AUTO_DEMOTE_OBJMOTION : NVN_XFB_AUTO_DEVICE;
}

void nvn_xfb_auto_count(uint32_t why)
{
    __atomic_fetch_add(&xfb_autos[why < NVN_XFB_AUTO_KINDS ? why : NVN_XFB_AUTO_NO_BUFFER], 1, __ATOMIC_RELAXED);
}

void nvn_xfb_autos(uint64_t out[NVN_XFB_AUTO_KINDS])
{
    for (int i = 0; i < NVN_XFB_AUTO_KINDS; i++)
        out[i] = __atomic_load_n(&xfb_autos[i], __ATOMIC_RELAXED);
}

void nvn_xfb_auto_demoted(uint32_t why)
{
    __atomic_fetch_sub(&xfb_autos[NVN_XFB_AUTO_DEVICE], 1, __ATOMIC_RELAXED);
    nvn_xfb_auto_count(why);
}

void nvn_xfb_report(double frames)
{
    static uint64_t was[2], was_auto[NVN_XFB_AUTO_KINDS];
    uint64_t now[2], autos[NVN_XFB_AUTO_KINDS], d[NVN_XFB_AUTO_KINDS], total = 0, sum = 0;
    nvn_xfb_moves(now);
    nvn_xfb_autos(autos);
    for (int i = 0; i < NVN_XFB_AUTO_KINDS; i++) {
        d[i] = autos[i] - was_auto[i];
        total += d[i];
    }
    sum = now[0] + now[1] - was[0] - was[1];
    if (frames > 0 && (sum || total)) {
        uint64_t cpu = total - d[NVN_XFB_AUTO_DEVICE];
        rl_log(RL_LOG_INFO, "nvn",
               "transform feedback per present: %.1f waits for the work before, %.1f count moves on the device, "
               "%.1f draws counted on the device, %.1f draws counted on the CPU (no extension %.1f, no stride %.1f, "
               "replay writes %.1f, no buffer %.1f, indexed %.1f, geometry %.1f, trace %.1f, records %.1f, "
               "object motion %.1f)",
               (double)(now[0] - was[0]) / frames, (double)(now[1] - was[1]) / frames,
               (double)d[NVN_XFB_AUTO_DEVICE] / frames, (double)cpu / frames, (double)d[NVN_XFB_AUTO_NO_EXT] / frames,
               (double)d[NVN_XFB_AUTO_NO_STRIDE] / frames, (double)d[NVN_XFB_AUTO_REPLAY_WRITES] / frames,
               (double)d[NVN_XFB_AUTO_NO_BUFFER] / frames, (double)d[NVN_XFB_AUTO_DEMOTE_INDEXED] / frames,
               (double)d[NVN_XFB_AUTO_DEMOTE_GS] / frames, (double)d[NVN_XFB_AUTO_DEMOTE_TRACE] / frames,
               (double)d[NVN_XFB_AUTO_DEMOTE_RECORD] / frames, (double)d[NVN_XFB_AUTO_DEMOTE_OBJMOTION] / frames);
    }
    memcpy(was, now, sizeof was);
    memcpy(was_auto, autos, sizeof was_auto);
}

static int begin(replay *r, uint64_t control)
{
    nvn_gfx *st = r->st;
    st->xfb.at_start = true;
    int rc = shadow_stride(r);
    if (rc != RL_OK)
        return rc;
    if (!counters(st))
        return nvn_vk_stop(r, "cannot make the transform feedback counters");
    uint64_t at = 0;
    if (control && (rc = control_word(r, control, 0, &at)) != RL_OK)
        return rc;
    VkBuffer cbuf;
    VkDeviceSize coff;
    if (on_device(r, control, &cbuf, &coff)) {
        /* in stream order: the counts start at 0 and word 0 gets the shadow stride when the GPU gets here */
        if (!begin_move(r, cbuf))
            return nvn_vk_stop(r, "the host device failed a submit");
        nvn_vk_barrier(g.cb);
        VK(vkCmdFillBuffer)(g.cb, st->xfb.counters.buf, 0, 4u * NVN_XFB_BUFFERS, 0);
        if (control) {
            uint32_t v = st->xfb.stride0;
            VK(vkCmdUpdateBuffer)(g.cb, cbuf, coff, 4, &v);
            nvn_mirror_written_by(control, 4, NVN_MW_XFB);
            nvn_notify_write(at, 4, NVN_WRITE_DEVICE, NULL);
            nvn_xfb_stride_note(control, v);
        }
        nvn_vk_barrier(g.cb);
        st->xfb.on = true;
        return RL_OK;
    }
    if ((rc = settle(r)) != RL_OK)
        return rc;
    memset(st->xfb.counters.map, 0, 4u * NVN_XFB_BUFFERS);
    if (control) {
        put_word(r, at, st->xfb.stride0);
        nvn_xfb_stride_note(control, 0);
    }
    st->xfb.on = true;
    return RL_OK;
}

/** @brief End and Pause: the output stops and each buffer's byte count goes to control words 1 to 4. */
static int stop(replay *r, uint64_t control)
{
    nvn_gfx *st = r->st;
    st->xfb.on = false;
    if (!control || !st->xfb.counters.buf)
        return RL_OK;
    VkBuffer cbuf;
    VkDeviceSize coff;
    /* Words 1..4 form one result. Resolve the whole vector before either
     * path can write, invalidate older reports or wait for the device. */
    const uint64_t size = 4u * NVN_XFB_BUFFERS;
    if (control > UINT64_MAX - 4 - size)
        return RL_OK;
    if (!nvn_gpu_mapped(control + 4, size))
        return nvn_vk_stop(r, "transform feedback count vector at 0x%llx is in no pool",
                           (unsigned long long)(control + 4));
    uint64_t at;
    if (!nvn_guest_range(nvn_guest(r->mem), nvn_gpu_guest(control + 4), size, &at))
        return RL_OK;
    if (on_device(r, control, &cbuf, &coff)) {
        /* each buffer's byte count to words 1 to 4 when the GPU gets here, after the capturing draws before */
        if (!begin_move(r, cbuf))
            return nvn_vk_stop(r, "the host device failed a submit");

        nvn_vk_barrier(g.cb);
        VkBufferCopy cp = { 0, coff + 4, 4u * NVN_XFB_BUFFERS };
        VK(vkCmdCopyBuffer)(g.cb, st->xfb.counters.buf, cbuf, 1, &cp);
        nvn_mirror_written_by(control + 4, 4u * NVN_XFB_BUFFERS, NVN_MW_XFB);
        nvn_notify_write(at, size, NVN_WRITE_DEVICE, NULL);
        nvn_vk_barrier(g.cb);
        return RL_OK;
    }
    int rc = settle(r);
    if (rc != RL_OK)
        return rc;
    uint32_t counters[NVN_XFB_BUFFERS];
    if (!nvn_vk_read_bytes(counters, st->xfb.counters.map, sizeof counters))
        return nvn_vk_stop(r, "transform feedback counters unavailable");
    if (nvn_replay_writes_on())
        nvn_replay_write(NVN_RW_XFB, (nvn_guest_view){ 0 }, at, counters, size);
    else
        nvn_copy((nvn_guest_view){ 0 }, at, counters, size);
    return RL_OK;
}

static int resume(replay *r, uint64_t control)
{
    nvn_gfx *st = r->st;
    st->xfb.at_start = false;
    if (!counters(st))
        return nvn_vk_stop(r, "cannot make the transform feedback counters");
    VkBuffer cbuf;
    VkDeviceSize coff;
    uint64_t at;
    int rc = control_word(r, control, 1, &at);
    if (rc == RL_OK && (rc = control_word(r, control, NVN_XFB_BUFFERS, &at)) != RL_OK)
        return rc;
    if (on_device(r, control, &cbuf, &coff)) {
        /* Resume consumes counts, not a write to suppress. Never read a payload from
         * the device buffer while its host-side publisher may still be writing it. */
        uint32_t words[NVN_XFB_BUFFERS];
        unsigned mask;
        if (!nvn_counters_read_words(r, nvn_gpu_guest(control + 4), NVN_XFB_BUFFERS, words, &mask) ||
            !begin_move(r, cbuf))
            return nvn_vk_stop(r, "the host device failed a submit");
        nvn_vk_barrier(g.cb);
        for (unsigned i = 0, end; i < NVN_XFB_BUFFERS; i = end) {
            end = i + 1;
            while (end < NVN_XFB_BUFFERS && !(((mask >> i) ^ (mask >> end)) & 1))
                end++;
            VkBufferCopy cp = { coff + 4 + 4 * i, 4 * i, 4 * (end - i) };
            if (mask & (1u << i))
                VK(vkCmdUpdateBuffer)(g.cb, st->xfb.counters.buf, cp.dstOffset, cp.size, words + i);
            else
                VK(vkCmdCopyBuffer)(g.cb, cbuf, st->xfb.counters.buf, 1, &cp);
        }
        nvn_vk_barrier(g.cb);
        st->xfb.on = true;
        return RL_OK;
    }
    rc = settle(r);
    for (uint32_t i = 0; rc == RL_OK && i < NVN_XFB_BUFFERS; i++) {
        if ((rc = control_word(r, control, 1 + i, &at)) == RL_OK)
            rl_st32(st->xfb.counters.map, 4u * i, rl_ld32(nvn_rd("xfb byte count on resume", r->mem, at, 4), 0));
    }
    if (rc == RL_OK)
        st->xfb.on = true;
    return rc;
}

static int bind(replay *r, uint32_t i, uint64_t addr, uint64_t size)
{
    if (i >= NVN_XFB_BUFFERS)
        return nvn_vk_stop(r, "transform feedback buffer %u, past the %u the GPU has", i, NVN_XFB_BUFFERS);
    r->st->xfb.addr[i] = addr;
    r->st->xfb.size[i] = addr ? size : 0;
    return RL_OK;
}

/** @brief Shared by the CPU path and draws demoted after inspecting the graphics programs. */
int nvn_xfb_read_count(replay *r, uint64_t w0, uint64_t w1, uint32_t *count)
{
    uint32_t words[2];
    for (unsigned i = 0; i < 2; i++) {
        uint64_t at = i ? w1 : w0;
        unsigned mask;
        if (!nvn_counters_read_words(r, at, 1, &words[i], &mask))
            return nvn_vk_stop(r, "the host device failed a submit");
        if (!mask) {
            if (!nvn_draw_indirect_settle(r, at, 4))
                return nvn_vk_stop(r, "the host device failed a submit");
            words[i] = rl_ld32(nvn_rd("xfb control", r->mem, at, 4), 0);
        }
    }
    if (!words[0])
        return nvn_vk_stop(r, "nvnCommandBufferDrawTransformFeedback with a stride of 0 in its control buffer");
    *count = words[1] / words[0];
    return RL_OK;
}

/** @brief DrawTransformFeedback: control word 1 (buffer 0's byte count) over word 0 (the stride) vertices. */
static int draw_auto(replay *r, uint32_t mode, uint64_t control)
{
    uint64_t w0, w1;
    int rc = control_word(r, control, 0, &w0);
    if (rc == RL_OK)
        rc = control_word(r, control, 1, &w1);
    if (rc != RL_OK)
        return rc;
    /* The count computed on the device: Begin wrote the stride in stream order and End the byte count, so the draw
     * divides word 1 by the stride as the GPU gets to it, with no wait for either word. The CPU path below stays for
     * a control buffer Begin did not write on the device and for the draws that need the count on the CPU. */
    uint32_t known = 0;
    void *cbuf = NULL;
    uint64_t coff = 0;
    /* Consume exactly the two control words. In particular, the timestamp following a
     * ReportValue payload is not a dependency. Begin's stride can supply the other word
     * when just the byte count is forwarded; don't read the pending device write back. */
    uint32_t value[2];
    unsigned stride, count_mask;
    if (!nvn_counters_read_words(r, w0, 1, &value[0], &stride) ||
        !nvn_counters_read_words(r, w1, 1, &value[1], &count_mask))
        return nvn_vk_stop(r, "the host device failed a submit");
    if (stride)
        known = value[0];
    else
        nvn_xfb_stride_known(control, &known);
    if (count_mask && known) {
        nvn_xfb_auto_count(NVN_XFB_AUTO_NO_BUFFER);
        return nvn_draw_arrays(r, mode, 0, value[1] / known);
    }
    bool have = g.xfb_draw_stride_limit && known && !count_mask;
    bool rw = nvn_replay_writes_on();
    bool buf = have && !rw && nvn_guest_buffer(w1, 4, &cbuf, &coff) && !(coff % 4);
    uint32_t why = nvn_xfb_auto_why(g.xfb_draw_stride_limit, known, rw, buf);
    nvn_xfb_auto_count(why);
    if (why == NVN_XFB_AUTO_DEVICE) {
        r->st->xfb.bc.on = true;
        r->st->xfb.bc.buf = (VkBuffer)cbuf;
        r->st->xfb.bc.off = coff;
        r->st->xfb.bc.stride = known;
        r->st->xfb.bc.w0 = w0;
        r->st->xfb.bc.w1 = w1;
        int drc = nvn_draw_arrays(r, mode, 0, 0);
        r->st->xfb.bc.on = false;
        return drc;
    }
    if (!known && !stride) {
        if (!nvn_draw_indirect_settle(r, w0, 4))
            return nvn_vk_stop(r, "the host device failed a submit");
        known = rl_ld32(nvn_rd("xfb stride", r->mem, w0, 4), 0);
    }
    if (!known)
        return nvn_vk_stop(r, "nvnCommandBufferDrawTransformFeedback with a stride of 0 in its control buffer");
    if (!count_mask) {
        if (!nvn_draw_indirect_settle(r, w1, 4))
            return nvn_vk_stop(r, "the host device failed a submit");
        value[1] = rl_ld32(nvn_rd("xfb byte count", r->mem, w1, 4), 0);
    }
    return nvn_draw_arrays(r, mode, 0, value[1] / known);
}

int nvn_xfb_cmd(replay *r, const nvn_cmd *e)
{
    /* transform feedback's begin, end and counters change device byte counts and their provenance: the replay
     * thread's, in order (a range holding one is replayed there) */
    if (nvn_vk_range_worker())
        return nvn_vk_range_fail("a transform feedback command");
    switch (e->op) {
    case NVN_CMD_BIND_TRANSFORM_FEEDBACK_BUFFER:
        return bind(r, (uint32_t)e->x[1], e->x[2], e->x[3]);
    case NVN_CMD_BIND_TRANSFORM_FEEDBACK_BUFFERS: {
        const uint8_t *ranges = nvn_cmd_bytes(r->s, e->x[3]);
        int rc = RL_OK;
        for (uint32_t k = 0; rc == RL_OK && k < (uint32_t)e->x[2]; k++)
            rc = bind(r, (uint32_t)e->x[1] + k, rl_ld64(ranges, 16u * k), rl_ld64(ranges, 16u * k + 8));
        return rc;
    }
    case NVN_CMD_BEGIN_TRANSFORM_FEEDBACK:
        return begin(r, e->x[1]);
    case NVN_CMD_END_TRANSFORM_FEEDBACK:
    case NVN_CMD_PAUSE_TRANSFORM_FEEDBACK:
        return stop(r, e->x[1]);
    case NVN_CMD_RESUME_TRANSFORM_FEEDBACK:
        return resume(r, e->x[1]);
    case NVN_CMD_DRAW_TRANSFORM_FEEDBACK:
        return draw_auto(r, (uint32_t)e->x[1], e->x[2]);
    default:
        return NVN_UNHANDLED;
    }
}

bool nvn_xfb_primitives(uint32_t mode, uint32_t count, uint32_t *n)
{
    switch (mode) {
    case 0: *n = count; return true;
    case 1: *n = count / 2; return true;
    case NVN_DRAW_LINE_LOOP: *n = count >= 2 ? count : 0; return true;
    case NVN_DRAW_QUADS: *n = count / 4 * 2; return true;
    case NVN_DRAW_QUAD_STRIP: *n = count >= 4 ? (count / 2 - 1) * 2 : 0; return true;
    case NVN_DRAW_POLYGON: *n = count > 2 ? count - 2 : 0; return true;
    case 3: *n = count ? count - 1 : 0; return true;
    case 4: *n = count / 3; return true;
    case 5:
    case 6: *n = count > 2 ? count - 2 : 0; return true;
    case 10: *n = count / 4; return true;
    case 11: *n = count > 3 ? count - 3 : 0; return true;
    case 12: *n = count / 6; return true;
    case 13: *n = count > 5 ? (count - 4) / 2 : 0; return true;
    default: return false;
    }
}

/** @brief The memory path's preparation: the scratch of slots records, zeroed, and its address. */
static int memory_prepare(replay *r, const nvn_module *last, uint32_t mode, uint32_t count, nvn_xfb_draw *x)
{
    nvn_gfx *st = r->st;
    uint32_t prims;
    if (!nvn_xfb_primitives(mode, count, &prims))
        return nvn_vk_stop(r, "program %s captures transform feedback from draw primitive %u, which the memory path "
                              "does not take", last->key, mode);
    /* Compute geometry completes the stash, dispatch and pack sequence once per instance. */
    uint32_t instances = last->gs_row_words ? 1 : st->inst_count;
    uint64_t slots = (uint64_t)prims * last->xfb_slots;
    if (slots > UINT32_MAX || (slots && instances > SIZE_MAX / last->xfb_record / slots))
        return nvn_vk_stop(r, "transform feedback record size overflow for %s", last->key);
    uint64_t bytes = slots * last->xfb_record * instances;
    if (!bytes)
        return RL_OK;
    int rc = settle(r);
    if (rc != RL_OK)
        return rc;
    if (!nvn_xfb_scratch(r, bytes, &x->scratch))
        return nvn_vk_stop(r, "cannot make %llu bytes of transform feedback records", (unsigned long long)bytes);
    x->mem = last;
    x->slots = (uint32_t)slots;
    x->instances = instances;
    return RL_OK;
}

/** @brief Vertices per primitive in the geometry program's output topology. */
static uint32_t xfb_corners(uint32_t topology) { return topology == 6 ? 2 : topology == 7 ? 3 : 1; }

/** @brief Upper bound on list vertices emitted by slots of a geometry output. */
static uint64_t xfb_list_vertices(uint32_t topology, uint32_t slots)
{
    uint32_t corners = xfb_corners(topology);
    return slots < corners ? 0 : (uint64_t)corners * (slots - corners + 1);
}

/** @brief Appends the vertex in record rec to buffer i, as the hardware writes one; not when it does not fit. */
static void pack_vertex(const nvn_module *m, const uint32_t at[NVN_XFB_BUFFERS], const uint8_t *rec, uint32_t i,
                        uint8_t *dst[NVN_XFB_BUFFERS], const uint64_t size[NVN_XFB_BUFFERS],
                        uint32_t count[NVN_XFB_BUFFERS])
{
    uint32_t stride = m->xfb_stride[i];
    if (!(m->xfb_mask & 1u << i) || (uint64_t)count[i] + stride > size[i])
        return;
    for (uint32_t w = 0; w < stride / 4; w++)
        if (w >= 512 || m->xfb_select[i][w] != 0xff)
            memcpy(dst[i] + count[i] + 4u * w, rec + at[i] + 4u * w, 4);
    count[i] += stride;
}

void nvn_xfb_pack(const nvn_module *m, const uint8_t *scratch, uint32_t slots, uint8_t *dst[NVN_XFB_BUFFERS],
                  const uint64_t size[NVN_XFB_BUFFERS], uint32_t count[NVN_XFB_BUFFERS])
{
    uint32_t at[NVN_XFB_BUFFERS], n = 0;
    for (uint32_t i = 0; i < NVN_XFB_BUFFERS; i++) {
        at[i] = n;
        if (m->xfb_mask & 1u << i)
            n += m->xfb_stride[i] + 4;
    }
    /* A buffer's record ends in a word that is 0 for a slot nothing was emitted to, else the vertex's position in its
     * strip plus one. A strip's vertices are captured as the primitives they make (the host's own transform feedback
     * does the same): a line from each vertex past the first, a triangle from each past the second, the odd ones with
     * their last two vertices swapped. */
    uint32_t corners = xfb_corners(m->xfb_topology);
    /* One record carries validity only for buffers of the emitted stream. The whole primitive must fit
     * in every one of those buffers. A short buffer in a different stream must not stop this one. */
    for (uint32_t s = 0; s < slots; s++) {
        const uint8_t *rec = scratch + (uint64_t)s * m->xfb_record;
        uint32_t active = 0;
        for (uint32_t i = 0; i < NVN_XFB_BUFFERS; i++) {
            if (!(m->xfb_mask & 1u << i) || !rl_ld32(rec, at[i] + m->xfb_stride[i]))
                continue;
            uint64_t end = count[i] + (uint64_t)corners * m->xfb_stride[i];
            if (end > size[i] || end > UINT32_MAX) {
                active = 0;
                break;
            }
            active |= 1u << i;
        }
        for (uint32_t i = 0; i < NVN_XFB_BUFFERS; i++) {
            if (!(active & 1u << i))
                continue;
            uint32_t valid = rl_ld32(rec, at[i] + m->xfb_stride[i]);
            if (corners == 1) {
                pack_vertex(m, at, rec, i, dst, size, count);
                continue;
            }
            uint32_t pos = valid - 1;
            if (pos + 1 < corners || pos >= s + 1)
                continue;
            uint32_t v[3] = { s - 1, s, 0 };
            if (corners == 3) {
                bool odd = (pos - 2) & 1u;
                v[0] = s - 2;
                v[1] = odd ? s : s - 1;
                v[2] = odd ? s - 1 : s;
            }
            for (uint32_t c = 0; c < corners; c++)
                pack_vertex(m, at, scratch + (uint64_t)v[c] * m->xfb_record, i, dst, size, count);
        }
    }
}

/** @brief Whether the pack writes word w of each vertex of buffer i (its select byte is not 0xff). */
static bool selected(const nvn_module *m, uint32_t i, uint32_t w) { return w >= 512 || m->xfb_select[i][w] != 0xff; }

/**
 * @brief RELIFT_NVN_REPLAY_WRITES: the records packed into buffers of their own from count 0, then written into each
 * guest buffer at its count by nvn_replay_writev_at as the pack writes them (each vertex's selected words), so the
 * words it leaves keep the guest's bytes. Returns false without memory (nothing written, counts as they were).
 */
static bool pack_tracked(replay *r, const nvn_xfb_draw *x, const uint8_t *scratch, uint32_t count[NVN_XFB_BUFFERS])
{
    nvn_gfx *st = r->st;
    const nvn_module *m = x->mem;
    uint8_t *one[NVN_XFB_BUFFERS] = { NULL };
    uint64_t room[NVN_XFB_BUFFERS] = { 0 };
    uint32_t got[NVN_XFB_BUFFERS] = { 0 };
    nvn_rw_seg *segs[NVN_XFB_BUFFERS] = { NULL };
    bool ok = true;
    for (uint32_t i = 0; i < NVN_XFB_BUFFERS; i++) {
        if (!(m->xfb_mask & 1u << i))
            continue;
        uint32_t stride = m->xfb_stride[i], runs = 0;
        room[i] = st->xfb.size[i] > count[i] ? st->xfb.size[i] - count[i] : 0;
        uint64_t most = xfb_list_vertices(m->xfb_topology, x->slots) * stride;
        if (room[i] > UINT32_MAX - count[i])
            room[i] = UINT32_MAX - count[i];
        if (room[i] > most)
            room[i] = most;
        uint64_t bytes = room[i];
        for (uint32_t w = 0; w < stride / 4; w++)
            runs += selected(m, i, w) && (w == 0 || !selected(m, i, w - 1));
        uint64_t verts = stride ? bytes / stride : 0;
        one[i] = calloc(1, bytes ? bytes : 1);
        if (runs && verts)
            segs[i] = malloc(sizeof *segs[i] * runs * verts);
        ok = ok && one[i] && (!runs || !verts || segs[i]);
    }
    if (ok)
        nvn_xfb_pack(m, scratch, x->slots, one, room, got);
    for (uint32_t i = 0; ok && i < NVN_XFB_BUFFERS; i++) {
        uint32_t stride = m->xfb_stride[i], n = 0;
        uint64_t base = nvn_gpu_guest(st->xfb.addr[i]) + count[i];
        for (uint64_t v = 0; segs[i] && v < got[i] / stride; v++)
            for (uint32_t w = 0; w < stride / 4;) {
                if (!selected(m, i, w)) {
                    w++;
                    continue;
                }
                uint32_t e = w;
                while (e < stride / 4 && selected(m, i, e))
                    e++;
                uint64_t at = v * stride + 4u * w, len = 4u * (e - w);
                if (n && segs[i][n - 1].addr + segs[i][n - 1].n == base + at)
                    segs[i][n - 1].n += len;
                else
                    segs[i][n++] = (nvn_rw_seg){ base + at, len, one[i] + at };
                w = e;
            }
        if (n)
            nvn_replay_writev_at(NVN_RW_XFB_DATA, nvn_capture_replay_take(), nvn_guest(r->mem), segs[i], n);
        count[i] += got[i];
    }
    for (uint32_t i = 0; i < NVN_XFB_BUFFERS; i++) {
        free(segs[i]);
        free(one[i]);
    }
    return ok;
}

bool nvn_xfb_scratch(replay *r, uint64_t bytes, uint64_t *gpu)
{
    nvn_gfx *st = r->st;
    if (st->xfb.scratch.size < bytes) {
        if (st->xfb.scratch.buf)
            nvn_vk_staging_free(&st->xfb.scratch);
        if (!nvn_vk_xfb_scratch_new(&st->xfb.scratch, bytes, &st->xfb.scratch_gpu))
            return false;
    }
    memset(st->xfb.scratch.map, 0, bytes);
    *gpu = st->xfb.scratch_gpu;
    return true;
}

int nvn_xfb_draw_finish(replay *r, const nvn_xfb_draw *x)
{
    if (NVN_OWNER("finish transform feedback"))
        return RL_PENDING;
    nvn_gfx *st = r->st;
    int rc = settle(r);
    if (rc != RL_OK)
        return rc;
    uint32_t count[NVN_XFB_BUFFERS], before[NVN_XFB_BUFFERS];
    if (!nvn_vk_read_bytes(before, st->xfb.counters.map, sizeof before))
        return nvn_vk_stop(r, "transform feedback counters unavailable");
    for (uint32_t i = 0; i < NVN_XFB_BUFFERS; i++)
        count[i] = before[i];
    /* Only this draw's records are live; scratch.size is the reusable allocation's capacity. Snapshot all
     * instances before writing so a failed read cannot leave a partially captured draw. */
    uint32_t instances = x->instances ? x->instances : 1;
    uint64_t region = (uint64_t)x->slots * x->mem->xfb_record;
    uint8_t *scratch = region <= SIZE_MAX / instances
                           ? nvn_vk_snapshot(st->xfb.scratch.map, (size_t)(region * instances)) : NULL;
    if (!scratch)
        return nvn_vk_stop(r, "transform feedback records unavailable");
    bool ok = true;
    for (uint32_t i = 0; i < instances && ok; i++)
        ok = pack_tracked(r, x, scratch + i * region, count);
    free(scratch);
    if (!ok)
        return nvn_vk_stop(r, "no memory to write a draw's transform feedback records");
    /* settle completed every older reset/report, including the draw's own batch. Count a primitive once,
     * only when all its vertices fit in every active output, not once per buffer or per attempted emission. */
    uint32_t corners = xfb_corners(x->mem->xfb_topology);
    uint32_t written = UINT32_MAX;
    for (uint32_t i = 0; i < NVN_XFB_BUFFERS; i++) {
        rl_st32(st->xfb.counters.map, 4u * i, count[i]);
        if ((x->mem->xfb_mask & 1u << i) && x->mem->xfb_stride[i]) {
            uint32_t primitives = (count[i] - before[i]) / x->mem->xfb_stride[i] / corners;
            if (primitives < written)
                written = primitives;
        }
    }
    if ((st->counter_valid & (1u << 14)) && written != UINT32_MAX)
        st->counter_acc[14] += written;
    return RL_OK;
}

int nvn_xfb_draw_prepare(replay *r, const nvn_module *last, uint32_t mode, uint32_t count, nvn_xfb_draw *x)
{
    nvn_gfx *st = r->st;
    memset(x, 0, sizeof *x);
    if (last && last->xfb_mask & 1u)
        st->xfb.stride0 = last->xfb_stride[0];
    if (!st->xfb.on || !last)
        return RL_OK;
    if (nvn_vk_range_worker())
        return nvn_vk_range_fail("a draw that captures transform feedback");
    if (!last->xfb_mask) {
        /* A noncapturing program is legal here, but an old pack can lose a capturing program's control. */
        unsigned buffers = (unsigned)last->stage < NVN_STAGES ? st->consts[last->stage].xfb_buffers : 0;
        if (buffers && buffers <= NVN_XFB_BUFFERS)
            return nvn_vk_stop(r, "program %s declares transform feedback (%u buffers) but its shader table has none; "
                                  "rebuild the program pack and tables from the original shader folder with .ctl files",
                               last->key, buffers);
        return RL_OK;
    }
    st->xfb.at_start = false;
    if (last->xfb_record) {
        for (uint32_t i = 0; i < NVN_XFB_BUFFERS; i++)
            if (last->xfb_mask & 1u << i && (!st->xfb.addr[i] || !nvn_gpu_mapped(st->xfb.addr[i], st->xfb.size[i])))
                return nvn_vk_stop(r, "program %s captures to transform feedback buffer %u, which is in no pool",
                                   last->key, i);
        return memory_prepare(r, last, mode, count, x);
    }
    if (!g.transform_feedback)
        return nvn_vk_stop(r, "program %s captures transform feedback, which the host device does not have",
                           last->key);
    for (uint32_t i = 0; i < NVN_XFB_BUFFERS; i++) {
        if (!(last->xfb_mask & 1u << i))
            continue;
        if (!st->xfb.addr[i] || !st->xfb.size[i])
            return nvn_vk_stop(r, "program %s captures to transform feedback buffer %u, which is not bound", last->key,
                               i);
        uint64_t guest = nvn_gpu_guest(st->xfb.addr[i]);
        void *buf;
        uint64_t off;
        if (!nvn_gpu_mapped(st->xfb.addr[i], st->xfb.size[i]) ||
            !nvn_guest_buffer(guest, st->xfb.size[i], &buf, &off))
            return nvn_vk_stop(r, "transform feedback buffer %u (0x%llx, %llu bytes) is in no one pool", i,
                               (unsigned long long)st->xfb.addr[i], (unsigned long long)st->xfb.size[i]);
        x->buf[i] = (VkBuffer)buf;
        x->off[i] = off;
        x->size[i] = st->xfb.size[i];
        /* the draw's stage synced the mirrors; a mirrored pool's captured records come back by its readback */
        if (nvn_mirror_buffer(buf))
            nvn_mirror_written_by(st->xfb.addr[i], st->xfb.size[i], NVN_MW_XFB);
        nvn_vk_mark_write_range(guest, st->xfb.size[i]);
        x->n = i + 1;
    }
    /* The draw writes guest memory only in the buffers' ranges marked above: Vulkan writes no vertex past a buffer's
     * size (as the hardware's write pointer stops), the byte counts go to the runtime's own counter buffer (Begin, End
     * and Pause write the control buffer's words and mark them), and the stages' own
     * stores are marked by their programs (module_keyed). So the batch does not write anywhere. */
    if (x->n) {
        for (uint32_t i = 0; i < x->n; i++)
            if (!x->buf[i]) {
                x->buf[i] = x->buf[0];
                x->off[i] = x->off[0];
                x->size[i] = 0;
            }
        x->counters = st->xfb.counters.buf;
    }
    return RL_OK;
}

void nvn_xfb_draw_begin(VkCommandBuffer cb, const nvn_xfb_draw *x)
{
    if (nvn_vk_range_worker())
        return;
    if (!x->n)
        return;
    VkBuffer cbufs[NVN_XFB_BUFFERS];
    VkDeviceSize coffs[NVN_XFB_BUFFERS];
    for (uint32_t i = 0; i < x->n; i++) {
        cbufs[i] = x->counters;
        coffs[i] = 4u * i;
    }
    nvn_vk_call_note();
    g.bind_xfb(cb, 0, x->n, x->buf, x->off, x->size);
    nvn_vk_call_note();
    g.begin_xfb(cb, 0, x->n, cbufs, coffs);
}

void nvn_xfb_draw_end(VkCommandBuffer cb, const nvn_xfb_draw *x)
{
    if (nvn_vk_range_worker())
        return;
    if (!x->n)
        return;
    VkBuffer cbufs[NVN_XFB_BUFFERS];
    VkDeviceSize coffs[NVN_XFB_BUFFERS];
    for (uint32_t i = 0; i < x->n; i++) {
        cbufs[i] = x->counters;
        coffs[i] = 4u * i;
    }
    nvn_vk_call_note();
    g.end_xfb(cb, 0, x->n, cbufs, coffs);
}
