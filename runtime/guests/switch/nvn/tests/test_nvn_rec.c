/**
 * @file test_nvn_rec.c
 * @brief The command recorder makes the same calls, with the same arguments and in the same order, as the calls made
 * at once: a scene of passes, draws, dispatches, barriers, clears, copies, buffer and descriptor set updates is recorded into stand-in
 * driver functions that hash every call they get, with the recorder off, on, and in check mode with and without its
 * thread.
 */
#include "nvn_async.h"
#include "nvn_crumb.h"
#include "nvn_priv.h"
#include "nvn_rec.h"
#include "nvn_vk.h"
#include "runner.h"

#include <dirent.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/** @brief What the stand-in driver got: the hash of every call and its arguments, the calls, and where they ran. */
static struct {
    uint64_t h;
    uint64_t calls, at_end, off_thread, draws, barriers;
    uint32_t last_set_count;
    pthread_t main;
} drv;

TEST(nvn_rec_drain_summary_orders_frequent_causes_and_excludes_rare_ones)
{
    uint64_t now[VKG_COUNT + 16] = { 0 }, before[VKG_COUNT + 16] = { 0 };
    now[VKG_vkCmdDraw] = 30;
    now[VKG_vkCmdDrawIndexed] = 225;
    before[VKG_vkCmdDrawIndexed] = 105;
    now[VKG_vkCmdDispatch] = 90;
    now[VKG_vkCmdFillBuffer] = 60;
    now[VKG_vkCmdCopyBuffer] = 29;
    char summary[640];
    nvn_rec_drain_summary(summary, sizeof summary, now, before);
    CHECK(!strcmp(summary, "vkCmdDrawIndexed 0.4, vkCmdDispatch 0.3, vkCmdFillBuffer 0.2, vkCmdDraw 0.1"));
    nvn_rec_drain_summary(summary, sizeof summary, now, now);
    CHECK(!summary[0]);
}

static void mix(const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) {
        drv.h ^= b[i];
        drv.h *= 0x100000001b3ull;
    }
}

static void note(uint32_t id)
{
    mix(&id, sizeof id);
    drv.calls++;
    if (!pthread_equal(pthread_self(), drv.main))
        drv.off_thread++;
}

#define MIX(x) mix(&(x), sizeof(x))

static VkResult f_begin(VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi) { (void)bi; note(1); MIX(cb); return VK_SUCCESS; }
static VkResult f_end(VkCommandBuffer cb) { note(2); MIX(cb); drv.at_end = drv.calls; return VK_SUCCESS; }
static VkResult f_reset(VkCommandBuffer cb, VkCommandBufferResetFlags f) { note(3); MIX(cb); MIX(f); return VK_SUCCESS; }
static void f_begin_rendering(VkCommandBuffer cb, const VkRenderingInfo *ri)
{
    note(4);
    MIX(cb);
    MIX(ri->renderArea);
    MIX(ri->layerCount);
    MIX(ri->colorAttachmentCount);
    mix(ri->pColorAttachments, ri->colorAttachmentCount * sizeof *ri->pColorAttachments);
    uint8_t d = ri->pDepthAttachment != NULL, s = ri->pStencilAttachment != NULL;
    MIX(d);
    MIX(s);
    if (d)
        mix(ri->pDepthAttachment, sizeof *ri->pDepthAttachment);
    if (s)
        mix(ri->pStencilAttachment, sizeof *ri->pStencilAttachment);
}
static void f_end_rendering(VkCommandBuffer cb) { note(5); MIX(cb); }
static void f_viewport(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkViewport *v) { note(6); MIX(cb); MIX(first); mix(v, n * sizeof *v); }
static void f_scissor(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkRect2D *v) { note(7); MIX(cb); MIX(first); mix(v, n * sizeof *v); }
static void f_bind_pipeline(VkCommandBuffer cb, VkPipelineBindPoint at, VkPipeline p) { note(8); MIX(cb); MIX(at); MIX(p); }
static void f_bind_sets(VkCommandBuffer cb, VkPipelineBindPoint at, VkPipelineLayout l, uint32_t first, uint32_t n,
                        const VkDescriptorSet *sets, uint32_t nd, const uint32_t *dyn)
{
    note(9);
    drv.last_set_count = n;
    MIX(cb), MIX(at), MIX(l), MIX(first);
    mix(sets, n * sizeof *sets);
    mix(dyn, nd * sizeof *dyn);
}
static void f_push(VkCommandBuffer cb, VkPipelineLayout l, VkShaderStageFlags st, uint32_t off, uint32_t size, const void *v)
{
    note(10);
    MIX(cb), MIX(l), MIX(st), MIX(off);
    mix(v, size);
}
static void f_draw(VkCommandBuffer cb, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    note(11);
    MIX(cb), MIX(a), MIX(b), MIX(c), MIX(d);
    drv.draws++;
}
static void f_draw_indexed(VkCommandBuffer cb, uint32_t a, uint32_t b, uint32_t c, int32_t d, uint32_t e)
{
    note(12);
    MIX(cb), MIX(a), MIX(b), MIX(c), MIX(d), MIX(e);
    drv.draws++;
}
static void f_clear_att(VkCommandBuffer cb, uint32_t na, const VkClearAttachment *a, uint32_t nr, const VkClearRect *r)
{
    note(13);
    MIX(cb);
    mix(a, na * sizeof *a);
    mix(r, nr * sizeof *r);
}
static void f_barrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst, VkDependencyFlags dep,
                      uint32_t nm, const VkMemoryBarrier *m, uint32_t nb, const VkBufferMemoryBarrier *b, uint32_t ni,
                      const VkImageMemoryBarrier *i)
{
    note(14);
    MIX(cb), MIX(src), MIX(dst), MIX(dep);
    mix(m, nm * sizeof *m);
    mix(b, nb * sizeof *b);
    mix(i, ni * sizeof *i);
    drv.barriers++;
}
static void f_dispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) { note(15); MIX(cb), MIX(x), MIX(y), MIX(z); }
static void f_copy_buffer(VkCommandBuffer cb, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *c) { note(16); MIX(cb), MIX(s), MIX(d); mix(c, n * sizeof *c); }
static void f_copy_image(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *c)
{
    note(17);
    MIX(cb), MIX(s), MIX(sl), MIX(d), MIX(dl);
    mix(c, n * sizeof *c);
}
static void f_buf_to_img(VkCommandBuffer cb, VkBuffer b, VkImage i, VkImageLayout l, uint32_t n, const VkBufferImageCopy *c)
{
    note(18);
    MIX(cb), MIX(b), MIX(i), MIX(l);
    mix(c, n * sizeof *c);
}
static void f_img_to_buf(VkCommandBuffer cb, VkImage i, VkImageLayout l, VkBuffer b, uint32_t n, const VkBufferImageCopy *c)
{
    note(19);
    MIX(cb), MIX(b), MIX(i), MIX(l);
    mix(c, n * sizeof *c);
}
static void f_blit(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageBlit *c, VkFilter f)
{
    note(20);
    MIX(cb), MIX(s), MIX(sl), MIX(d), MIX(dl), MIX(f);
    mix(c, n * sizeof *c);
}
static void f_update_buffer(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkDeviceSize size, const void *v) { note(21); MIX(cb), MIX(b), MIX(off); mix(v, (size_t)size); }
static void f_fill(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkDeviceSize size, uint32_t v) { note(22); MIX(cb), MIX(b), MIX(off), MIX(size), MIX(v); }
static void f_clear_color(VkCommandBuffer cb, VkImage i, VkImageLayout l, const VkClearColorValue *v, uint32_t n, const VkImageSubresourceRange *r)
{
    note(23);
    MIX(cb), MIX(i), MIX(l);
    mix(v, sizeof *v);
    mix(r, n * sizeof *r);
}
static void f_clear_ds(VkCommandBuffer cb, VkImage i, VkImageLayout l, const VkClearDepthStencilValue *v, uint32_t n, const VkImageSubresourceRange *r)
{
    note(24);
    MIX(cb), MIX(i), MIX(l);
    mix(v, sizeof *v);
    mix(r, n * sizeof *r);
}
static void f_blend(VkCommandBuffer cb, const float c[4]) { note(25); MIX(cb); mix(c, 4 * sizeof *c); }
static void f_vertex(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *o) { note(26); MIX(cb), MIX(first); mix(b, n * sizeof *b); mix(o, n * sizeof *o); }
static void f_stencil_op(VkCommandBuffer cb, VkStencilFaceFlags f, VkStencilOp a, VkStencilOp b, VkStencilOp c, VkCompareOp d) { note(27); MIX(cb), MIX(f), MIX(a), MIX(b), MIX(c), MIX(d); }
static void f_depth_bias(VkCommandBuffer cb, float a, float b, float c) { note(28); MIX(cb), MIX(a), MIX(b), MIX(c); }
static void f_label(VkCommandBuffer cb, const void *l) { (void)cb, (void)l; note(29); }
static void f_update(VkDevice dev, uint32_t n, const VkWriteDescriptorSet *w, uint32_t nc, const VkCopyDescriptorSet *c)
{
    note(30);
    MIX(dev);
    for (uint32_t i = 0; i < n; i++) {
        MIX(w[i].dstSet), MIX(w[i].dstBinding), MIX(w[i].dstArrayElement), MIX(w[i].descriptorType);
        if (w[i].pImageInfo)
            mix(w[i].pImageInfo, w[i].descriptorCount * sizeof *w[i].pImageInfo);
        if (w[i].pBufferInfo)
            mix(w[i].pBufferInfo, w[i].descriptorCount * sizeof *w[i].pBufferInfo);
        if (w[i].pTexelBufferView)
            mix(w[i].pTexelBufferView, w[i].descriptorCount * sizeof *w[i].pTexelBufferView);
    }
    MIX(nc);
    mix(c, nc * sizeof *c);
}

static void f_viewport_count(VkCommandBuffer cb, uint32_t n, const VkViewport *v) { f_viewport(cb, 0, n, v); }
static void f_scissor_count(VkCommandBuffer cb, uint32_t n, const VkRect2D *v) { f_scissor(cb, 0, n, v); }

#define SET(name, fn) g.fns.f[VKG_##name] = (void (*)(void))fn

static void install(void)
{
    SET(vkBeginCommandBuffer, f_begin);
    SET(vkEndCommandBuffer, f_end);
    SET(vkResetCommandBuffer, f_reset);
    SET(vkCmdBeginRendering, f_begin_rendering);
    SET(vkCmdEndRendering, f_end_rendering);
    SET(vkCmdSetViewport, f_viewport);
    SET(vkCmdSetScissor, f_scissor);
    SET(vkCmdSetViewportWithCount, f_viewport_count);
    SET(vkCmdSetScissorWithCount, f_scissor_count);
    SET(vkCmdBindPipeline, f_bind_pipeline);
    SET(vkCmdBindDescriptorSets, f_bind_sets);
    SET(vkCmdPushConstants, f_push);
    SET(vkCmdDraw, f_draw);
    SET(vkCmdDrawIndexed, f_draw_indexed);
    SET(vkCmdClearAttachments, f_clear_att);
    SET(vkCmdPipelineBarrier, f_barrier);
    SET(vkCmdDispatch, f_dispatch);
    SET(vkCmdCopyBuffer, f_copy_buffer);
    SET(vkCmdCopyImage, f_copy_image);
    SET(vkCmdCopyBufferToImage, f_buf_to_img);
    SET(vkCmdCopyImageToBuffer, f_img_to_buf);
    SET(vkCmdBlitImage, f_blit);
    SET(vkCmdUpdateBuffer, f_update_buffer);
    SET(vkUpdateDescriptorSets, f_update);
    SET(vkCmdFillBuffer, f_fill);
    SET(vkCmdClearColorImage, f_clear_color);
    SET(vkCmdClearDepthStencilImage, f_clear_ds);
    SET(vkCmdSetBlendConstants, f_blend);
    SET(vkCmdBindVertexBuffers, f_vertex);
    SET(vkCmdSetStencilOp, f_stencil_op);
    SET(vkCmdSetDepthBias, f_depth_bias);
    /* A command with no encoder: the recorder drains before it is made at once. */
    SET(vkCmdInsertDebugUtilsLabelEXT, f_label);
}

#define H(x) ((uint64_t)(uintptr_t)(x))

/* Exercise the dispatch boundary used by the real background loops, without
 * starting an endless queue or requiring a particular driver's extensions. */
static void *background_lookup(void *arg)
{
    (void)nvn_vk_fn(*(const unsigned *)arg);
    return NULL;
}

static void *background_dispatch(void *arg)
{
    VK(vkCmdDispatch)((VkCommandBuffer)arg, 1, 1, 1);
    return NULL;
}

TEST(nvn_recorder_publishes_image_writes_only_on_adoption)
{
    nvn_rctx *rc = nvn_vk_rctx_new();
    CHECK(rc);
    vimg image = { 0 };
    nvn_vk_rctx_use(rc);
    nvn_vk_written(&image);
    nvn_vk_rctx_use(NULL);
    CHECK(!nvn_vk_rctx_failed(rc, NULL));
    CHECK_EQ(image.drawn, 0u);
    nvn_vk_rctx_use(rc);
    nvn_vk_range_fail("discard the speculative write");
    nvn_vk_rctx_use(NULL);
    nvn_vk_rctx_adopt(rc);
    CHECK_EQ(image.drawn, 0u);
    nvn_vk_rctx_copy(rc, NULL);
    nvn_vk_rctx_use(rc);
    nvn_vk_written(&image);
    nvn_vk_rctx_use(NULL);
    nvn_vk_rctx_adopt(rc);
    CHECK(image.drawn != 0);
    CHECK_EQ(image.written, image.drawn);
    nvn_vk_rctx_free(rc);
}

TEST(nvn_only_encoded_commands_separate_producer_barriers)
{
    static const struct {
        const char *thread;
        unsigned id;
    } sources[] = {
        { "submit_main", VKG_vkQueueSubmit },
        { "retire_main", VKG_vkWaitForFences },
        { "retire_main", VKG_vkSignalSemaphore },
        { "land_main", VKG_vkWaitSemaphores },
        { "reap_main", VKG_vkWaitSemaphores },
        { "exact_main", VKG_vkCreateGraphicsPipelines },
        { "saver_main", VKG_vkGetPipelineCacheData },
        { "reports_main", VKG_vkGetQueryPoolResults },
        { "recorder_main", VKG_vkCreateDescriptorPool },
    };
    vkf_fns saved = g.fns;
    install();
    memset(&drv, 0, sizeof drv);
    drv.main = pthread_self();
    uint32_t counting = nvn_vk_count_on;
    nvn_vk_count_on = 1;
    unsigned failures = 0;
    for (unsigned i = 0; i < sizeof sources / sizeof *sources; i++) {
        VkCommandBuffer cb = (VkCommandBuffer)H(0x5100 + i);
        unsigned id = sources[i].id;
        uint64_t before = drv.barriers, stats = nvn_vk_calls[id];
        nvn_vk_barrier(cb);
        pthread_t t;
        CHECK_EQ(pthread_create(&t, NULL, background_lookup, &id), 0);
        CHECK_EQ(pthread_join(t, NULL), 0);
        nvn_vk_barrier(cb);
        CHECK_EQ(nvn_vk_calls[id] - stats, 1u);
        if (drv.barriers - before != 1) {
            t_note("%s %s: %llu barriers, expected one\n", sources[i].thread, vkg_cmds[id].name,
                   (unsigned long long)(drv.barriers - before));
            failures++;
        }
    }
    nvn_vk_count_on = counting;
    /* Merely obtaining a thunk is not a command; invoking it is, even if cached. */
    VkCommandBuffer cb = (VkCommandBuffer)H(0x5200);
    uint64_t before = drv.barriers;
    nvn_vk_barrier(cb);
    PFN_vkCmdDispatch dispatch = VK(vkCmdDispatch);
    pthread_t other;
    CHECK_EQ(pthread_create(&other, NULL, background_dispatch, (void *)H(0x5201)), 0);
    CHECK_EQ(pthread_join(other, NULL), 0);
    dispatch((VkCommandBuffer)H(0x5201), 1, 1, 1); /* another buffer on the producer */
    nvn_vk_barrier(cb);
    uint64_t adjacent = drv.barriers - before;
    dispatch(cb, 1, 1, 1);
    nvn_vk_barrier(cb);
    g.fns = saved;
    CHECK_EQ(failures, 0u);
    CHECK_EQ(adjacent, 1u);
    CHECK_EQ(drv.barriers - before, 2u);
}

/** @brief One batch of the scene: iteration i of passes, draws, barriers, dispatches, clears, copies and updates. */
static void scene(VkCommandBuffer cb, uint32_t batch, uint32_t iters)
{
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VK(vkResetCommandBuffer)(cb, 0);
    VK(vkBeginCommandBuffer)(cb, &bi);
    nvn_rec_start(cb);
    static uint8_t big[60000];
    for (uint32_t i = 0; i < iters; i++) {
        uint32_t k = batch * 1000 + i;
        VkRenderingAttachmentInfo ca[2], da;
        memset(ca, 0, sizeof ca);
        memset(&da, 0, sizeof da);
        for (int c = 0; c < 2; c++) {
            ca[c].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            ca[c].imageView = (VkImageView)H(0x100 + c + k);
            ca[c].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            ca[c].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            ca[c].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            ca[c].clearValue.color.float32[0] = (float)k;
        }
        da.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        da.imageView = (VkImageView)H(0x200 + k);
        da.clearValue.depthStencil.depth = 0.5f;
        VkRenderingInfo ri;
        memset(&ri, 0, sizeof ri);
        ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        ri.renderArea.extent.width = 64 + k % 7;
        ri.renderArea.extent.height = 32;
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1 + (k & 1);
        ri.pColorAttachments = ca;
        ri.pDepthAttachment = &da;
        ri.pStencilAttachment = (k & 2) ? &da : NULL;
        VK(vkCmdBeginRendering)(cb, &ri);
        VkViewport vp[2];
        memset(vp, 0, sizeof vp);
        vp[0].width = 64, vp[1].height = (float)k;
        VK(vkCmdSetViewport)(cb, 0, 2, vp);
        VkRect2D sc = { { 0, (int32_t)k }, { 16, 16 } };
        VK(vkCmdSetScissor)(cb, 0, 1, &sc);
        VK(vkCmdSetViewportWithCount)(cb, 2, vp);
        VK(vkCmdSetScissorWithCount)(cb, 1, &sc);
        float blend[4] = { 1, 2, 3, (float)k };
        VK(vkCmdSetBlendConstants)(cb, blend);
        VK(vkCmdSetStencilOp)(cb, VK_STENCIL_FACE_FRONT_BIT, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_INVERT, VK_COMPARE_OP_LESS);
        VK(vkCmdSetDepthBias)(cb, 1.0f, 0.0f, (float)k);
        VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, (VkPipeline)H(0x300 + k % 5));
        VkDescriptorSet sets[3] = { (VkDescriptorSet)H(0x400 + k), (VkDescriptorSet)H(0x500), (VkDescriptorSet)H(0x600 + i) };
        uint32_t dyn[2] = { k * 256, 512 };
        VkDescriptorBufferInfo dbi[2] = { { (VkBuffer)H(0x1200), k * 256ull, 256 }, { (VkBuffer)H(0x1201), 0, VK_WHOLE_SIZE } };
        VkDescriptorImageInfo dii = { (VkSampler)H(0x1300), (VkImageView)H(0x1301 + k), VK_IMAGE_LAYOUT_GENERAL };
        VkBufferView tbv = (VkBufferView)H(0x1400 + k);
        VkWriteDescriptorSet wr[3];
        memset(wr, 0, sizeof wr);
        for (int w = 0; w < 3; w++) {
            wr[w].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            wr[w].dstSet = sets[w];
            wr[w].dstBinding = (uint32_t)w + k % 3;
            wr[w].descriptorCount = 1;
        }
        wr[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        wr[0].descriptorCount = 2;
        wr[0].pBufferInfo = dbi;
        wr[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        wr[1].pImageInfo = &dii;
        wr[2].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
        wr[2].pTexelBufferView = &tbv;
        VK(vkUpdateDescriptorSets)((VkDevice)H(0x99), 3, wr, 0, NULL);
        if (i % 97 == 5) {
            /* A copy between sets has no encoder: it drains and is made at once. */
            VkCopyDescriptorSet cp = { .sType = VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET, .srcSet = sets[0], .dstSet = sets[1], .descriptorCount = 1 };
            VK(vkUpdateDescriptorSets)((VkDevice)H(0x99), 1, wr, 1, &cp);
        }
        VK(vkCmdBindDescriptorSets)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, (VkPipelineLayout)H(0x700), 0, 3, sets, k & 1 ? 2 : 0, dyn);
        uint32_t push[16];
        for (int p = 0; p < 16; p++)
            push[p] = k * 16 + (uint32_t)p;
        VK(vkCmdPushConstants)(cb, (VkPipelineLayout)H(0x700), VK_SHADER_STAGE_ALL_GRAPHICS, 0, sizeof push, push);
        VkBuffer vb[2] = { (VkBuffer)H(0x800), (VkBuffer)H(0x801 + k) };
        VkDeviceSize vo[2] = { 0, k * 64ull };
        VK(vkCmdBindVertexBuffers)(cb, 0, 2, vb, vo);
        VK(vkCmdDraw)(cb, 3 + k, 1, k, 0);
        VK(vkCmdDrawIndexed)(cb, 6, 2, k, -(int32_t)k, 1);
        VkClearAttachment att = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .colorAttachment = 0 };
        att.clearValue.color.uint32[2] = k;
        VkClearRect cr = { .rect = { { 0, 0 }, { 8, 8 } }, .layerCount = 1 };
        VK(vkCmdClearAttachments)(cb, 1, &att, 1, &cr);
        VK(vkCmdEndRendering)(cb);
        VkMemoryBarrier mb;
        VkBufferMemoryBarrier bb;
        VkImageMemoryBarrier ib[2];
        memset(&mb, 0, sizeof mb);
        memset(&bb, 0, sizeof bb);
        memset(ib, 0, sizeof ib);
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = k;
        bb.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        bb.buffer = (VkBuffer)H(0x900 + k);
        bb.size = VK_WHOLE_SIZE;
        for (int b = 0; b < 2; b++) {
            ib[b].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            ib[b].image = (VkImage)H(0xa00 + b + k);
            ib[b].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            ib[b].subresourceRange.levelCount = 1 + (uint32_t)b;
        }
        VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 1, &bb, 2, ib);
        VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, (VkPipeline)H(0xb00));
        VK(vkCmdDispatch)(cb, k, 2, 1);
        /* Two full barriers with nothing between: the second is left out in both modes. */
        nvn_vk_barrier(cb);
        nvn_vk_barrier(cb);
        VkBufferCopy bc[2] = { { 0, k, 16 }, { 32, 64, k + 1 } };
        VK(vkCmdCopyBuffer)(cb, (VkBuffer)H(0xc00), (VkBuffer)H(0xc01), 2, bc);
        VkImageCopy ic;
        memset(&ic, 0, sizeof ic);
        ic.extent = (VkExtent3D){ k + 1, 2, 1 };
        ic.srcSubresource.layerCount = 1;
        VK(vkCmdCopyImage)(cb, (VkImage)H(0xd00), VK_IMAGE_LAYOUT_GENERAL, (VkImage)H(0xd01), VK_IMAGE_LAYOUT_GENERAL, 1, &ic);
        VkBufferImageCopy bic;
        memset(&bic, 0, sizeof bic);
        bic.bufferOffset = k * 4ull;
        bic.imageExtent = (VkExtent3D){ 4, 4, 1 };
        VK(vkCmdCopyBufferToImage)(cb, (VkBuffer)H(0xe00), (VkImage)H(0xe01), VK_IMAGE_LAYOUT_GENERAL, 1, &bic);
        VK(vkCmdCopyImageToBuffer)(cb, (VkImage)H(0xe01), VK_IMAGE_LAYOUT_GENERAL, (VkBuffer)H(0xe02), 1, &bic);
        VkImageBlit blit;
        memset(&blit, 0, sizeof blit);
        blit.dstOffsets[1] = (VkOffset3D){ (int32_t)k, 1, 1 };
        VK(vkCmdBlitImage)(cb, (VkImage)H(0xf00), VK_IMAGE_LAYOUT_GENERAL, (VkImage)H(0xf01), VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
        /* Large updates wrap the ring several times over the scene. */
        size_t n = i % 3 == 0 ? sizeof big : 4u * (1 + k % 50);
        memset(big, (int)k, n);
        VK(vkCmdUpdateBuffer)(cb, (VkBuffer)H(0x1000), k * 4ull, n, big);
        memset(big, 0xee, n); /* the encoding holds its own copy */
        VK(vkCmdFillBuffer)(cb, (VkBuffer)H(0x1001), 0, 64, k);
        VkClearColorValue cv = { .uint32 = { k, 1, 2, 3 } };
        VkImageSubresourceRange rr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        VK(vkCmdClearColorImage)(cb, (VkImage)H(0x1100), VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rr);
        VkClearDepthStencilValue dv = { (float)k, k };
        rr.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        VK(vkCmdClearDepthStencilImage)(cb, (VkImage)H(0x1101), VK_IMAGE_LAYOUT_GENERAL, &dv, 1, &rr);
        if (i % 97 == 5)
            VK(vkCmdInsertDebugUtilsLabelEXT)(cb, NULL);
    }
    VK(vkEndCommandBuffer)(cb);
}

/** @brief The driver hash and calls of the scene over 3 batches in a mode; batch hashes in check mode go to hashes. */
static void run(int mode, bool ring, uint64_t *h, uint64_t *calls, uint64_t *off_thread, uint64_t hashes[3])
{
    memset(&drv, 0, sizeof drv);
    drv.h = 0xcbf29ce484222325ull;
    drv.main = pthread_self();
    nvn_rec_test_mode(mode, ring);
    uint64_t scratch[64];
    nvn_rec_test_hashes(scratch, 64);
    for (uint32_t b = 0; b < 3; b++) {
        scene((VkCommandBuffer)H(0x77 + b), b, 400);
        CHECK_EQ(drv.at_end, drv.calls);
    }
    *h = drv.h;
    *calls = drv.calls;
    *off_thread = drv.off_thread;
    if (hashes) {
        CHECK_EQ(nvn_rec_test_hashes(hashes, 3), 3u);
    }
    nvn_rec_test_mode(-1, true);
}

#if defined(__linux__)
static void name_job(void *arg) { (void)arg; }

TEST(nvn_recorder_and_render_have_distinct_task_names)
{
    CHECK(nvn_async_post(name_job, NULL));
    nvn_async_drain();
    vkf_fns saved = g.fns;
    install();
    uint64_t h, calls, off;
    run(1, true, &h, &calls, &off, NULL);
    g.fns = saved;
    CHECK(off > 0);
    DIR *tasks = opendir("/proc/self/task");
    CHECK(tasks != NULL);
    unsigned render = 0, record = 0;
    struct dirent *de;
    while ((de = readdir(tasks))) {
        char path[320], name[32];
        snprintf(path, sizeof path, "/proc/self/task/%s/comm", de->d_name);
        FILE *f = fopen(path, "r");
        if (!f)
            continue;
        if (fgets(name, sizeof name, f)) {
            render += !strcmp(name, "relift-render\n");
            record += !strcmp(name, "relift-record\n");
        }
        fclose(f);
    }
    closedir(tasks);
    CHECK_EQ(render, 1u);
    CHECK_EQ(record, 1u);
}
#endif

TEST(nvn_recorder_makes_the_calls_made_at_once_in_the_same_order)
{
    vkf_fns saved = g.fns;
    install();
    nvn_rec_stats s0, s1;
    nvn_rec_stats_get(&s0);
    uint64_t h_off, n_off, t_off, h_on, n_on, t_on, h_chk, n_chk, t_chk, h_inl, n_inl, t_inl;
    uint64_t hc[3], hi[3];
    run(0, true, &h_off, &n_off, &t_off, NULL);
    run(1, true, &h_on, &n_on, &t_on, NULL);
    run(2, true, &h_chk, &n_chk, &t_chk, hc);
    run(2, false, &h_inl, &n_inl, &t_inl, hi);
    nvn_rec_stats_get(&s1);
    g.fns = saved;
    /* The driver got the same calls with the same arguments in every mode. */
    CHECK_EQ(h_on, h_off);
    CHECK_EQ(n_on, n_off);
    CHECK_EQ(h_chk, h_off);
    CHECK_EQ(h_inl, h_off);
    CHECK(n_off > 3 * 400 * 25);
    /* Made at once with the recorder off and without its thread; on its thread otherwise (all but begin, end, reset,
     * the labels and the set copies). */
    CHECK_EQ(t_off, 0u);
    CHECK_EQ(t_inl, 0u);
    CHECK_EQ(t_on, n_on - 3 * 3 - 3 * 5 - 3 * 5);
    /* The encoded stream hashes the same with the ring as without, batch by batch, and as the recorder ran it. */
    for (int i = 0; i < 3; i++)
        CHECK_EQ(hc[i], hi[i]);
    CHECK(hc[0] != hc[1]);
    CHECK_EQ(s1.mismatches, s0.mismatches);
    /* The labels have no encoder and drained the ring; the ring wrapped. */
    CHECK(s1.drains > s0.drains);
    CHECK_EQ(s1.batches - s0.batches, 9u);
}
static void f_mesh(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) { note(31); MIX(cb), MIX(x), MIX(y), MIX(z); drv.draws++; }
static void f_mesh_ind(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s)
{
    note(32);
    MIX(cb), MIX(b), MIX(o), MIX(n), MIX(s);
    drv.draws++;
}
static void f_mesh_ind_count(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkBuffer cbuf, VkDeviceSize co, uint32_t n,
                             uint32_t s)
{
    note(33);
    MIX(cb), MIX(b), MIX(o), MIX(cbuf), MIX(co), MIX(n), MIX(s);
    drv.draws++;
}

/**
 * @brief A pass of indirect mesh draws as the layer records one (nvn_mesh_ind_draw): the pass, the pipeline and the
 * push constants are encoded, then the draws through the layer's extension pointers; returns the driver's hash.
 */
static uint64_t mesh_scene(int mode, uint64_t *off_thread, uint64_t *calls)
{
    memset(&drv, 0, sizeof drv);
    drv.h = 0xcbf29ce484222325ull;
    drv.main = pthread_self();
    nvn_rec_test_mode(mode, true);
    VkCommandBuffer cb = (VkCommandBuffer)H(0x88);
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VK(vkResetCommandBuffer)(cb, 0);
    VK(vkBeginCommandBuffer)(cb, &bi);
    nvn_rec_start(cb);
    for (uint32_t i = 0; i < 50; i++) {
        VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .layerCount = 1 };
        ri.renderArea.extent.width = 16 + i;
        VK(vkCmdBeginRendering)(cb, &ri);
        VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, (VkPipeline)H(0x300 + i));
        uint64_t push[5] = { i, 0, 0, 0, 0x1000 + i };
        VK(vkCmdPushConstants)(cb, (VkPipelineLayout)H(0x700), VK_SHADER_STAGE_ALL, 0, sizeof push, push);
        g.draw_mesh_indirect(cb, (VkBuffer)H(0x1500), 0, 4 + i, 12);
        g.draw_mesh_indirect_count(cb, (VkBuffer)H(0x1500), 12, (VkBuffer)H(0x1501), 4 * i, 7, 12);
        g.draw_mesh_tasks(cb, i + 1, 1, 1);
        VK(vkCmdEndRendering)(cb);
    }
    VK(vkEndCommandBuffer)(cb);
    *off_thread = drv.off_thread;
    *calls = drv.calls;
    nvn_rec_test_mode(-1, true);
    return drv.h;
}

/**
 * The indirect mesh draws reach the driver in order with the pass and push constants recorded before them, on the
 * recorder's thread like every other command: made at once beside the ring, they ran before the pass that holds them
 * began, on the command buffer the recorder was using (the device loss of Ocarina's house scene).
 */
TEST(nvn_recorder_makes_indirect_mesh_draws_in_order)
{
    vkf_fns saved = g.fns;
    nvn_rec_unwrap_ext();
    void (*mt)(VkCommandBuffer, uint32_t, uint32_t, uint32_t) = g.draw_mesh_tasks;
    void (*mi)(VkCommandBuffer, VkBuffer, VkDeviceSize, uint32_t, uint32_t) = g.draw_mesh_indirect;
    void (*mc)(VkCommandBuffer, VkBuffer, VkDeviceSize, VkBuffer, VkDeviceSize, uint32_t, uint32_t) =
        g.draw_mesh_indirect_count;
    install();
    g.draw_mesh_tasks = f_mesh;
    g.draw_mesh_indirect = f_mesh_ind;
    g.draw_mesh_indirect_count = f_mesh_ind_count;
    nvn_rec_wrap_ext();
    uint64_t t_off, n_off, t_on, n_on, t_chk, n_chk;
    uint64_t h_off = mesh_scene(0, &t_off, &n_off);
    uint64_t h_on = mesh_scene(1, &t_on, &n_on);
    uint64_t h_chk = mesh_scene(2, &t_chk, &n_chk);
    nvn_rec_unwrap_ext();
    g.fns = saved;
    g.draw_mesh_tasks = mt;
    g.draw_mesh_indirect = mi;
    g.draw_mesh_indirect_count = mc;
    nvn_rec_wrap_ext();
    CHECK_EQ(n_on, n_off);
    CHECK_EQ(h_on, h_off);
    CHECK_EQ(h_chk, h_off);
    CHECK_EQ(t_off, 0u);
    /* every call but reset, begin and end ran on the recorder's thread */
    CHECK_EQ(t_on, n_on - 3);
}

/**
 * @brief Lines of the layer's sources that hold a pointer to a vkCmd* of their own, outside NVN_EXT_CMDS: a field or
 * variable of a PFN_vkCmd type or of a function taking a VkCommandBuffer. Allowed: the recorder itself, and the
 * debug label, which drains the ring before each call (nvn_label.c).
 */
static uint32_t stray_cmd_pointers(void)
{
    uint32_t n = 0;
    DIR *d = opendir(NVN_SRC_DIR);
    if (!d) {
        printf("  cannot open %s\n", NVN_SRC_DIR);
        return 1;
    }
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t len = strlen(e->d_name);
        if (len < 3 || (strcmp(e->d_name + len - 2, ".c") && strcmp(e->d_name + len - 2, ".h")) ||
            !strcmp(e->d_name, "nvn_rec.c") || !strcmp(e->d_name, "nvn_label.c"))
            continue;
        char path[1024], line[4096];
        snprintf(path, sizeof path, "%s/%s", NVN_SRC_DIR, e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) {
            printf("  cannot open %s\n", path);
            n++;
        }
        for (uint32_t at = 1; f && fgets(line, sizeof line, f); at++) {
            const char *p = strstr(line, "(*");
            bool fn = p && strstr(p, ")(VkCommandBuffer");
            bool pfn = strstr(line, "PFN_vkCmd") && !strstr(line, "VK(") && !strstr(line, "#define VK");
            if (fn || pfn) {
                printf("  %s:%u holds a vkCmd* pointer outside NVN_EXT_CMDS: %s", e->d_name, at, line);
                n++;
            }
        }
        if (f)
            fclose(f);
    }
    closedir(d);
    return n;
}

/* Every extension command the layer calls through a pointer of its own goes through the recorder: each entry of
 * NVN_EXT_CMDS has an encoder (else it does not compile) that the loaded pointer is made to point at, and no source
 * of the layer declares another such pointer. A command made beside the ring runs on the wrong thread, ahead of the
 * calls encoded before it. */
TEST(nvn_recorder_encodes_every_extension_command)
{
    nvn_rec_unwrap_ext();
    nvn_vkdev saved = g;
    uint32_t n = 0;
#define STAND_IN(name, params)                                                                                         \
    g.name = (void(*) params)(uintptr_t)(0x1000 + 16 * n++);
    NVN_EXT_CMDS(STAND_IN)
#undef STAND_IN
    CHECK(!nvn_rec_ext_wrapped());
    nvn_rec_wrap_ext();
    bool wrapped = nvn_rec_ext_wrapped();
    uint32_t left = 0;
    n = 0;
#define SAME(name, params) left += (uintptr_t)g.name == (uintptr_t)(0x1000 + 16 * n++);
    NVN_EXT_CMDS(SAME)
#undef SAME
    nvn_rec_unwrap_ext();
#define RESTORE(name, params) g.name = saved.name;
    NVN_EXT_CMDS(RESTORE)
#undef RESTORE
    nvn_rec_wrap_ext();
    CHECK(wrapped);
    CHECK_EQ(left, 0u);
    CHECK(n >= 10);
    CHECK_EQ(stray_cmd_pointers(), 0u);
}

/**
 * A command recorded outside VK() on the batch's command buffer (the frame generation capture records through
 * rl_post_device on the replay thread) comes after every call the recorder holds, and nothing of the batch is made on
 * the recorder's thread after it: two threads recording one command buffer put Scarlet's capture dispatch inside a
 * pass the recorder had begun and froze the GPU.
 */
TEST(nvn_recorder_hands_the_batch_back_before_an_external_capture)
{
    vkf_fns saved = g.fns;
    install();
    memset(&drv, 0, sizeof drv);
    drv.h = 0xcbf29ce484222325ull;
    drv.main = pthread_self();
    nvn_rec_test_mode(1, true);
    VkCommandBuffer cb = (VkCommandBuffer)H(0x99);
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VK(vkResetCommandBuffer)(cb, 0);
    VK(vkBeginCommandBuffer)(cb, &bi);
    nvn_rec_start(cb);
    uint64_t made = drv.calls;
    for (uint32_t i = 0; i < 20; i++) {
        VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .layerCount = 1 };
        VK(vkCmdBeginRendering)(cb, &ri);
        VK(vkCmdDispatch)(cb, i, 1, 1); /* stands in for the pass's draws */
        VK(vkCmdEndRendering)(cb);
    }
    nvn_vk_barrier(cb);
    made += 61;
    nvn_rec_external(cb);
    /* Every encoded call reached the driver before the external one. */
    CHECK_EQ(drv.calls, made);
    uint64_t off = drv.off_thread;
    f_dispatch(cb, 7, 7, 7); /* the capture, straight to the driver */
    nvn_vk_barrier(cb);
    CHECK_EQ(drv.barriers, 2u);
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .layerCount = 1 };
    VK(vkCmdBeginRendering)(cb, &ri);
    VK(vkCmdEndRendering)(cb);
    /* The rest of the batch is made on the calling thread, in order. */
    CHECK_EQ(drv.calls, made + 4);
    CHECK_EQ(drv.off_thread, off);
    VK(vkEndCommandBuffer)(cb);
    nvn_rec_test_mode(-1, true);
    g.fns = saved;
}


TEST(nvn_external_compute_pass_disturbs_guest_bindings)
{
    vkf_fns saved = g.fns;
    VkCommandBuffer saved_cb = g.cb;
    install();
    memset(&drv, 0, sizeof drv);
    drv.main = pthread_self();
    nvn_rec_test_mode(0, true);
    g.cb = (VkCommandBuffer)H(0x99);
    nvn_dyn_reset();
    VkPipelineBindPoint at = VK_PIPELINE_BIND_POINT_COMPUTE;
    VkPipelineLayout layout = (VkPipelineLayout)H(0x700);
    VkPipeline pipe = (VkPipeline)H(0x300);
    VkDescriptorSet sets[] = { (VkDescriptorSet)H(1), (VkDescriptorSet)H(2), (VkDescriptorSet)H(3) };
    uint32_t push = 42;
    nvn_cmd_bind_pipeline(at, pipe);
    nvn_cmd_bind_sets(at, layout, 0, 3, sets);
    nvn_cmd_push(layout, VK_SHADER_STAGE_COMPUTE_BIT, sizeof push, &push);
    nvn_rec_external(g.cb);
    f_bind_pipeline(g.cb, at, (VkPipeline)H(0x301));
    f_bind_sets(g.cb, at, (VkPipelineLayout)H(0x701), 0, 1, sets, 0, NULL);
    uint64_t made = drv.calls;
    sets[0] = (VkDescriptorSet)H(4);
    sets[1] = (VkDescriptorSet)H(5);
    nvn_cmd_bind_pipeline(at, pipe);
    nvn_cmd_bind_sets(at, layout, 0, 3, sets);
    nvn_cmd_push(layout, VK_SHADER_STAGE_COMPUTE_BIT, sizeof push, &push);
    CHECK_EQ(drv.last_set_count, 3u);
    CHECK_EQ(drv.calls, made + 3);
    nvn_dyn_reset();
    g.cb = saved_cb;
    nvn_rec_test_mode(-1, true);
    g.fns = saved;
}

TEST(nvn_incompatible_upper_set_bind_invalidates_the_cached_lower_set)
{
    vkf_fns saved = g.fns;
    VkCommandBuffer saved_cb = g.cb;
    install();
    memset(&drv, 0, sizeof drv);
    drv.main = pthread_self();
    nvn_rec_test_mode(0, true);
    g.cb = (VkCommandBuffer)H(0x99);
    nvn_dyn_reset();
    VkPipelineBindPoint at = VK_PIPELINE_BIND_POINT_COMPUTE;
    VkPipelineLayout a = (VkPipelineLayout)H(0x700), b = (VkPipelineLayout)H(0x701);
    VkDescriptorSet sets[] = { (VkDescriptorSet)H(1), (VkDescriptorSet)H(2) };
    nvn_cmd_bind_sets(at, a, 0, 1, sets);
    nvn_cmd_bind_sets(at, a, 1, 1, sets + 1);
    nvn_cmd_bind_sets(at, a, 0, 1, sets);
    CHECK_EQ(drv.calls, 2u);
    nvn_cmd_bind_sets(at, b, 1, 1, sets + 1);
    nvn_cmd_bind_sets(at, a, 0, 1, sets);
    CHECK_EQ(drv.calls, 4u);
    nvn_cmd_bind_sets(at, a, 0, 1, sets);
    CHECK_EQ(drv.calls, 4u);
    nvn_dyn_reset();
    g.cb = saved_cb;
    nvn_rec_test_mode(-1, true);
    g.fns = saved;
}

TEST(nvn_recorder_owns_draw_buffer_writes_even_for_wide_sets)
{
    vkf_fns saved = g.fns;
    install();
    uint64_t direct = 0;
    for (int mode = 0; mode <= 2; mode++) {
        memset(&drv, 0, sizeof drv);
        drv.main = pthread_self();
        nvn_rec_test_mode(mode, true);
        VkCommandBuffer cb = (VkCommandBuffer)H(0x81);
        VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        VK(vkBeginCommandBuffer)(cb, &begin);
        nvn_rec_start(cb);
        VkDescriptorSet sets[2] = { (VkDescriptorSet)H(0x61), (VkDescriptorSet)H(0x62) };
        VkDescriptorBufferInfo info[65];
        VkWriteDescriptorSet wr[65];
        for (uint32_t i = 0; i < 65; i++) {
            info[i] = (VkDescriptorBufferInfo){ (VkBuffer)H(0x100 + i), (1ull << 34) + i * 256, i ? 128 : VK_WHOLE_SIZE };
            wr[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                             .dstSet = sets[i % 2], .dstBinding = i / 2, .dstArrayElement = i % 5,
                                             .descriptorCount = 1, .pBufferInfo = &info[i],
                                             .descriptorType = i % 3 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                                                                    : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER };
        }
        uint32_t counting = nvn_vk_count_on;
        nvn_vk_count_on = 1;
        uint64_t before = nvn_vk_calls[VKG_vkUpdateDescriptorSets];
        if (!mode)
            VK(vkUpdateDescriptorSets)(NULL, 65, wr, 0, NULL);
        else {
            nvn_buffer_write writes[65];
            for (uint32_t i = 0; i < 65; i++)
                writes[i] = (nvn_buffer_write){ info[i], i / 2, i % 5, i % 2, i % 3 == 0 };
            nvn_rec_buffers(NULL, sets, 65, writes);
            memset(writes, 0, sizeof writes);
        }
        CHECK_EQ(nvn_vk_calls[VKG_vkUpdateDescriptorSets] - before, 1u);
        nvn_vk_count_on = counting;
        memset(info, 0, sizeof info);
        VK(vkEndCommandBuffer)(cb);
        if (!mode)
            direct = drv.h;
        else {
            CHECK_EQ(drv.h, direct);
            CHECK_EQ(drv.off_thread, 1u);
        }
    }
    nvn_rec_test_mode(-1, true);
    g.fns = saved;
}

/* ---- A draw's descriptor sets made on the recorder ---- */

/** @brief The stand-in driver's sets: each set's written buffer offset, what the bound set 0 holds, what draws saw. */
static struct {
    uint64_t next_set, next_pool, pool_used[64], content[8192];
    uint64_t bound, seen[4096];
    uint32_t draws, virt, allocs, pools, resets, fails;
} ds;

static VkResult f_create_pool(VkDevice dev, const VkDescriptorPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorPool *out)
{
    (void)dev, (void)ci, (void)a;
    *out = (VkDescriptorPool)(uintptr_t)(0x9000 + ++ds.next_pool);
    ds.pools++;
    return VK_SUCCESS;
}
static VkResult f_reset_pool(VkDevice dev, VkDescriptorPool p, VkDescriptorPoolResetFlags f)
{
    (void)dev, (void)f;
    ds.pool_used[((uintptr_t)p - 0x9000) % 64] = 0;
    ds.resets++;
    return VK_SUCCESS;
}
/** @brief Each stand-in pool holds 300 sets, so a batch of 500 draws needs a second pool. */
static VkResult f_alloc_sets(VkDevice dev, const VkDescriptorSetAllocateInfo *ai, VkDescriptorSet *out)
{
    (void)dev;
    uint64_t *used = &ds.pool_used[((uintptr_t)ai->descriptorPool - 0x9000) % 64];
    if (*used + ai->descriptorSetCount > 300) {
        ds.fails++;
        return VK_ERROR_OUT_OF_POOL_MEMORY;
    }
    *used += ai->descriptorSetCount;
    note(40);
    mix(ai->pSetLayouts, ai->descriptorSetCount * sizeof *ai->pSetLayouts);
    for (uint32_t i = 0; i < ai->descriptorSetCount; i++)
        out[i] = (VkDescriptorSet)(uintptr_t)(0x100000 + (++ds.next_set % 8192));
    ds.allocs++;
    return VK_SUCCESS;
}
static void f_update_sets(VkDevice dev, uint32_t n, const VkWriteDescriptorSet *w, uint32_t nc, const VkCopyDescriptorSet *c)
{
    f_update(dev, n, w, nc, c);
    for (uint32_t i = 0; i < n; i++)
        if (w[i].dstBinding == 0)
            ds.content[((uintptr_t)w[i].dstSet - 0x100000) % 8192] = w[i].pBufferInfo->offset;
}
static void f_bind_sets2(VkCommandBuffer cb, VkPipelineBindPoint at, VkPipelineLayout l, uint32_t first, uint32_t n,
                         const VkDescriptorSet *sets, uint32_t nd, const uint32_t *dyn)
{
    f_bind_sets(cb, at, l, first, n, sets, nd, dyn);
    for (uint32_t i = 0; i < n; i++)
        ds.virt += ((uint64_t)(uintptr_t)sets[i] >> 48) == 0xfff5u;
    if (first == 0 && n)
        ds.bound = ds.content[((uintptr_t)sets[0] - 0x100000) % 8192];
}
static void f_draw2(VkCommandBuffer cb, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    f_draw(cb, a, b, c, d);
    if (ds.draws < 4096)
        ds.seen[ds.draws] = ds.bound;
    ds.draws++;
}

/**
 * @brief Batches of draws as constant_sets and draw() make them: each draw's sets are new (their set 0 written with
 * the draw's own offset), or, every third draw, the sets of two draws before bound again (a memo hit); then the bind
 * and the draw. The sets come from nvn_rec_sets: the batch binds virtual sets while the recorder records.
 */
static void split_scene(uint32_t batches, uint32_t draws, uint64_t *expect)
{
    static const VkDescriptorSetLayout lay[2] = { (VkDescriptorSetLayout)(uintptr_t)0x41, (VkDescriptorSetLayout)(uintptr_t)0x42 };
    uint32_t k = 0;
    for (uint32_t b = 0; b < batches; b++) {
        VkCommandBuffer cb = (VkCommandBuffer)H(0x77 + b % 2);
        VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        /* the slot is used again: its pools are reset as wait_slot does through nvn_draw_reset */
        nvn_rec_sets_reset(b % 2);
        VK(vkResetCommandBuffer)(cb, 0);
        VK(vkBeginCommandBuffer)(cb, &bi);
        nvn_rec_start(cb);
        VkDescriptorSet keep[4096][2];
        for (uint32_t i = 0; i < draws; i++, k++) {
            VkDescriptorSet sets[3] = { NULL, NULL, (VkDescriptorSet)H(0x600) };
            if (i % 3 == 2) {
                sets[0] = keep[i - 2][0], sets[1] = keep[i - 2][1];
                expect[k] = expect[k - 2];
            } else {
                VkDescriptorBufferInfo bufs[3] = { { (VkBuffer)H(0x1200), k * 256ull, 256 },
                                                   { (VkBuffer)H(0x1201), k * 16ull, 64 },
                                                   { (VkBuffer)H(0x1202), 0, VK_WHOLE_SIZE } };
                uint8_t which[3] = { 0, 1, 1 };
                expect[k] = k * 256ull;
                nvn_buffer_write writes[3];
                for (uint32_t w = 0; w < 3; w++)
                    writes[w] = (nvn_buffer_write){ bufs[w], w, 0, which[w], w == 2 };
                CHECK_EQ(nvn_rec_sets(b % 2, lay, 3, writes, sets), NVN_REC_SETS_OK);
            }
            keep[i][0] = sets[0], keep[i][1] = sets[1];
            VK(vkCmdBindDescriptorSets)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, (VkPipelineLayout)H(0x700), 0, 3, sets, 0, NULL);
            VK(vkCmdDraw)(cb, 3, 1, k, 0);
        }
        VK(vkEndCommandBuffer)(cb);
    }
}

/** @brief The scene with the recorder off (rec 0: the sets made at once), recording (1) or checking (2). */
static void split_run(int rec, uint64_t *h, uint64_t *expect)
{
    memset(&drv, 0, sizeof drv);
    memset(&ds, 0, sizeof ds);
    drv.h = 0xcbf29ce484222325ull;
    drv.main = pthread_self();
    nvn_rec_test_mode(rec, true);
    nvn_rec_sets_test_forget();
    split_scene(4, 500, expect);
    *h = drv.h;
    nvn_rec_sets_test_forget();
    nvn_rec_test_mode(-1, true);
}

TEST(nvn_split_sets_made_on_the_recorder_reach_each_draw_in_order)
{
    vkf_fns saved = g.fns;
    install();
    SET(vkCreateDescriptorPool, f_create_pool);
    SET(vkResetDescriptorPool, f_reset_pool);
    SET(vkAllocateDescriptorSets, f_alloc_sets);
    SET(vkUpdateDescriptorSets, f_update_sets);
    SET(vkCmdBindDescriptorSets, f_bind_sets2);
    SET(vkCmdDraw, f_draw2);
    static uint64_t e_off[2000], e_on[2000], e_chk[2000];
    uint64_t h_off, h_on, h_chk;
    uint64_t made0 = nvn_rec_sets_made();
    split_run(0, &h_off, e_off);
    uint32_t draws_off = ds.draws, pools_off = ds.pools;
    split_run(1, &h_on, e_on);
    uint32_t draws_on = ds.draws, virt_on = ds.virt, pools_on = ds.pools, fails_on = ds.fails;
    /* every draw bound the set written with its own offset, or the one of two draws before (rebound) */
    for (uint32_t i = 0; i < draws_on && i < 2000; i++)
        CHECK_EQ(ds.seen[i], e_on[i]);
    split_run(2, &h_chk, e_chk);
    uint32_t virt_chk = ds.virt;
    nvn_rec_stats st;
    nvn_rec_stats_get(&st);
    g.fns = saved;
    CHECK_EQ(draws_off, 2000u);
    CHECK_EQ(draws_on, 2000u);
    /* the driver got no virtual set, and the same allocations, writes, binds and draws in the same order */
    CHECK_EQ(virt_on, 0u);
    CHECK_EQ(virt_chk, 0u);
    CHECK_EQ(h_on, h_off);
    CHECK_EQ(h_chk, h_off);
    /* 2/3 of the draws made sets on the recorder (two runs of 4 batches of 334); a batch's 334 allocations take
     * three 150-allocation pools per slot, kept and reset when the slot is used again */
    CHECK_EQ(nvn_rec_sets_made() - made0, 2u * 4u * 334u);
    CHECK(fails_on > 0);
    CHECK_EQ(pools_on, 6u);
    /* with the recorder off the sets come at once from the same pools */
    CHECK_EQ(pools_off, 6u);
    CHECK_EQ(st.mismatches, 0u);
}

/* ---- Segments: ranges encoded on other threads and joined in order make the calls of a serial replay. ---- */

/** @brief Range i of batch b: a pass with its state, sets, draws and clear, a barrier, a dispatch, copies and updates. */
static void seg_range(VkCommandBuffer cb, uint32_t b, uint32_t i)
{
    uint32_t k = b * 1000 + i;
    VkRenderingAttachmentInfo ca = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                     .imageView = (VkImageView)H(0x100 + k),
                                     .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .layerCount = 1, .colorAttachmentCount = 1,
                           .pColorAttachments = &ca };
    ri.renderArea.extent.width = 64 + k % 7;
    ri.renderArea.extent.height = 32;
    VK(vkCmdBeginRendering)(cb, &ri);
    VkViewport vp = { .width = 64, .height = (float)k };
    VK(vkCmdSetViewport)(cb, 0, 1, &vp);
    float blend[4] = { 1, 2, 3, (float)k };
    VK(vkCmdSetBlendConstants)(cb, blend);
    VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, (VkPipeline)H(0x300 + k % 5));
    VkDescriptorSet sets[2] = { (VkDescriptorSet)H(0x400 + k), (VkDescriptorSet)H(0x500) };
    VkDescriptorBufferInfo dbi = { (VkBuffer)H(0x1200), k * 256ull, 256 };
    VkWriteDescriptorSet wr = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = sets[0], .dstBinding = k % 3,
                                .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                .pBufferInfo = &dbi };
    VK(vkUpdateDescriptorSets)((VkDevice)H(0x99), 1, &wr, 0, NULL);
    VK(vkCmdBindDescriptorSets)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, (VkPipelineLayout)H(0x700), 0, 2, sets, 0, NULL);
    uint32_t push[8];
    for (int p = 0; p < 8; p++)
        push[p] = k * 8 + (uint32_t)p;
    VK(vkCmdPushConstants)(cb, (VkPipelineLayout)H(0x700), VK_SHADER_STAGE_ALL_GRAPHICS, 0, sizeof push, push);
    for (uint32_t d = 0; d < 1 + k % 4; d++)
        VK(vkCmdDraw)(cb, 3 + k, 1, k + d, 0);
    VK(vkCmdEndRendering)(cb);
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = k };
    VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0,
                             NULL, 0, NULL);
    VK(vkCmdDispatch)(cb, k, 2, 1);
    VkBufferCopy bc = { 0, k, 16 };
    VK(vkCmdCopyBuffer)(cb, (VkBuffer)H(0xc00), (VkBuffer)H(0xc01), 1, &bc);
    uint8_t up[64];
    memset(up, (int)k, sizeof up);
    VK(vkCmdUpdateBuffer)(cb, (VkBuffer)H(0x1000), k * 4ull, 4u * (1 + k % 16), up);
}

#define SEG_RANGES 300u
#define SEG_WORKERS 4u

/** @brief A worker's share of a parallel batch: ranges w, w + SEG_WORKERS, ..., each into its own segment. */
typedef struct {
    VkCommandBuffer cb;
    uint32_t batch, w;
    nvn_rec_seg **segs;
    int *ready;
} seg_job;

static void *seg_worker(void *arg)
{
    seg_job *j = arg;
    for (uint32_t i = j->w; i < SEG_RANGES; i += SEG_WORKERS) {
        nvn_rec_seg_begin(j->segs[i]);
        seg_range(j->cb, j->batch, i);
        nvn_rec_seg_end();
        __atomic_store_n(&j->ready[i], 1, __ATOMIC_RELEASE);
    }
    return NULL;
}

/**
 * @brief Records batches 0..2 of the ranges in a mode, serially (par false) or on SEG_WORKERS threads joined by this
 * thread in range order (or, as the test's control, in reverse); the driver's hash, calls and, in check mode, the
 * batches' encode hashes.
 */
static void seg_run_order(int mode, bool ring, bool par, bool reverse, uint64_t *h, uint64_t *calls, uint64_t hashes[3])
{
    memset(&drv, 0, sizeof drv);
    drv.h = 0xcbf29ce484222325ull;
    drv.main = pthread_self();
    nvn_rec_test_mode(mode, ring);
    uint64_t scratch[64];
    nvn_rec_test_hashes(scratch, 64);
    static nvn_rec_seg *segs[SEG_RANGES];
    static int ready[SEG_RANGES];
    for (uint32_t i = 0; i < SEG_RANGES; i++)
        if (!segs[i])
            CHECK((segs[i] = nvn_rec_seg_new()) != NULL);
    for (uint32_t b = 0; b < 3; b++) {
        VkCommandBuffer cb = (VkCommandBuffer)H(0x77 + b);
        VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        VK(vkResetCommandBuffer)(cb, 0);
        VK(vkBeginCommandBuffer)(cb, &bi);
        nvn_rec_start(cb);
        if (!par || !nvn_rec_seg_ready()) {
            for (uint32_t i = 0; i < SEG_RANGES; i++)
                seg_range(cb, b, i);
        } else {
            for (uint32_t i = 0; i < SEG_RANGES; i++) {
                CHECK(nvn_rec_seg_done(segs[i]));
                nvn_rec_seg_reset(segs[i], cb);
                ready[i] = 0;
            }
            pthread_t th[SEG_WORKERS];
            seg_job jobs[SEG_WORKERS];
            for (uint32_t w = 0; w < SEG_WORKERS; w++) {
                jobs[w] = (seg_job){ cb, b, w, segs, ready };
                CHECK_EQ(pthread_create(&th[w], NULL, seg_worker, &jobs[w]), 0);
            }
            for (uint32_t n = 0; n < SEG_RANGES; n++) {
                uint32_t i = reverse ? SEG_RANGES - 1 - n : n;
                while (!__atomic_load_n(&ready[i], __ATOMIC_ACQUIRE))
                    sched_yield();
                CHECK(nvn_rec_seg_ok(segs[i]));
                CHECK(nvn_rec_seg_calls(segs[i]) > 10u);
                CHECK(nvn_rec_seg_join(segs[i]));
            }
            for (uint32_t w = 0; w < SEG_WORKERS; w++)
                pthread_join(th[w], NULL);
        }
        VK(vkEndCommandBuffer)(cb);
        CHECK_EQ(drv.at_end, drv.calls);
        for (uint32_t i = 0; par && i < SEG_RANGES; i++)
            CHECK(nvn_rec_seg_done(segs[i]));
    }
    *h = drv.h;
    *calls = drv.calls;
    if (hashes)
        CHECK_EQ(nvn_rec_test_hashes(hashes, 3), 3u);
    nvn_rec_test_mode(-1, true);
}

static void seg_run_mode(int mode, bool ring, bool par, uint64_t *h, uint64_t *calls, uint64_t hashes[3])
{
    seg_run_order(mode, ring, par, false, h, calls, hashes);
}

TEST(nvn_recorder_segments_joined_in_range_order_make_the_serial_calls)
{
    vkf_fns saved = g.fns;
    install();
    nvn_rec_stats s0, s1;
    nvn_rec_stats_get(&s0);
    uint64_t h_ser, n_ser, h_par, n_par, h_sc, n_sc, h_pc, n_pc, h_pi, n_pi, h_off, n_off;
    uint64_t hs[3], hp[3], hpi[3];
    seg_run_mode(0, true, false, &h_off, &n_off, NULL);
    seg_run_mode(1, true, false, &h_ser, &n_ser, NULL);
    seg_run_mode(1, true, true, &h_par, &n_par, NULL);
    seg_run_mode(2, true, false, &h_sc, &n_sc, hs);
    seg_run_mode(2, true, true, &h_pc, &n_pc, hp);
    seg_run_mode(2, false, true, &h_pi, &n_pi, hpi);
    /* control: the same segments joined out of order reach the driver out of order, and the hash sees it */
    uint64_t h_rev, n_rev;
    seg_run_order(1, true, true, true, &h_rev, &n_rev, NULL);
    nvn_rec_stats_get(&s1);
    g.fns = saved;
    /* the driver got the same calls with the same arguments in the same order */
    CHECK(n_off > 3u * SEG_RANGES * 12u);
    CHECK_EQ(n_ser, n_off);
    CHECK_EQ(h_ser, h_off);
    CHECK_EQ(n_par, n_off);
    CHECK_EQ(h_par, h_off);
    CHECK_EQ(h_sc, h_off);
    CHECK_EQ(h_pc, h_off);
    CHECK_EQ(h_pi, h_off);
    CHECK_EQ(n_rev, n_off);
    CHECK(h_rev != h_off);
    /* check mode: the joined segments hash as the calls encoded in place, with the ring and without it */
    for (int i = 0; i < 3; i++) {
        CHECK_EQ(hp[i], hs[i]);
        CHECK_EQ(hpi[i], hs[i]);
    }
    CHECK_EQ(s1.mismatches, s0.mismatches);
}

#if UINTPTR_MAX == UINT64_MAX
static int gate_entered, gate_release;
static uint32_t dispatch_x[2], dispatch_n;
static uint64_t last_dispatch;

static void gated_dispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z)
{
    if (!x) {
        __atomic_store_n(&gate_entered, 1, __ATOMIC_RELEASE);
        while (!__atomic_load_n(&gate_release, __ATOMIC_ACQUIRE))
            sched_yield();
        return;
    }
    f_dispatch(cb, x, y, z);
    if (dispatch_n < 2)
        dispatch_x[dispatch_n++] = x;
    last_dispatch = drv.calls;
}

TEST(nvn_recorder_preserves_a_queued_range_until_consumed)
{
    vkf_fns saved = g.fns;
    VkCommandBuffer saved_cb = g.cb;
    install();
    SET(vkCmdDispatch, gated_dispatch);
    g.cb = (VkCommandBuffer)H(0x77);
    nvn_rec_test_mode(1, true);
    nvn_rec_start(g.cb);
    CHECK(nvn_rec_seg_ready());
    nvn_vk_assume_recording(true);
    nvn_vk_par_force(1, 0);
    /* Warm up the real worker and borrow its now idle segment. */
    static rl_ctx ctx;
    static nvn_gfx st;
    replay r = { .c = &ctx, .st = &st };
    nvn_rec_seg *a, *next;
    uint64_t t0, j0, t1, j1, t2, j2;
    nvn_vk_par_counts(&t0, &j0);
    CHECK_EQ(nvn_vk_test_scissor_range(&r, 11, &a), RL_OK);
    CHECK_EQ(st.scissor.extent.width, 11u);
    nvn_rec_drain();
    nvn_vk_par_counts(&t1, &j1);
    CHECK_EQ(j1, j0 + NVN_TEST_JOINS(1));
    CHECK(a && nvn_rec_seg_done(a));
    memset(&drv, 0, sizeof drv);
    drv.main = pthread_self();
    gate_entered = gate_release = dispatch_n = 0;
    VK(vkCmdDispatch)(g.cb, 0, 1, 1);
    nvn_rec_seg_reset(a, g.cb);
    nvn_rec_seg_begin(a);
    VK(vkCmdDispatch)(g.cb, 41, 1, 1);
    VK(vkCmdDispatch)(g.cb, 42, 1, 1);
    nvn_rec_seg_end();
    uint64_t hash = nvn_rec_seg_hash(a);
    CHECK(nvn_rec_seg_join(a));
    time_t deadline = time(NULL) + 5;
    while (!__atomic_load_n(&gate_entered, __ATOMIC_ACQUIRE) && time(NULL) < deadline)
        sched_yield();
    if (!__atomic_load_n(&gate_entered, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&gate_release, 1, __ATOMIC_RELEASE);
        CHECK(false);
    }
    bool pending = !nvn_rec_seg_done(a);
    /* B is eligible for worker recording, but the scheduler must replay it in place. */
    int rc = nvn_vk_test_scissor_range(&r, 22, &next);
    uint32_t calls = nvn_rec_seg_calls(a);
    uint64_t after = nvn_rec_seg_hash(a);
    bool held = !nvn_rec_seg_done(a) && nvn_rec_seg_ok(a);
    nvn_vk_par_counts(&t2, &j2);
    __atomic_store_n(&gate_release, 1, __ATOMIC_RELEASE);
    nvn_rec_drain();
    CHECK(pending && held && next == a);
    CHECK_EQ(calls, 2);
    CHECK_EQ(after, hash);
    CHECK_EQ(rc, RL_OK);
    CHECK_EQ(st.scissor.extent.width, 22u);
    CHECK_EQ(t2, t1);
    CHECK_EQ(j2, j1);
    CHECK(nvn_rec_seg_done(a));
    CHECK_EQ(dispatch_n, 2);
    CHECK_EQ(dispatch_x[0], 41);
    CHECK_EQ(dispatch_x[1], 42);
    CHECK_EQ(last_dispatch, 2);
    CHECK_EQ(drv.barriers, 0);
    CHECK_EQ(drv.calls, 2);
    CHECK_EQ(drv.off_thread, 2);
    /* Completion must re-enable the worker for a range of the same kind. */
    CHECK_EQ(nvn_vk_test_scissor_range(&r, 33, &next), RL_OK);
    CHECK_EQ(st.scissor.extent.width, 33u);
    VK(vkEndCommandBuffer)(g.cb);
    nvn_vk_par_counts(&t2, &j2);
    CHECK_EQ(j2, j1 + NVN_TEST_JOINS(1));
    CHECK_EQ(drv.barriers, 0);
    nvn_vk_par_force(-1, 1);
    nvn_vk_assume_recording(false);
    nvn_rec_test_mode(-1, true);
    g.cb = saved_cb;
    g.fns = saved;
}
#endif

static void seg_other_cb(nvn_rec_seg *s, VkCommandBuffer other)
{
    nvn_rec_seg_begin(s);
    VK(vkCmdDispatch)(other, 1, 2, 3);
    VK(vkCmdDraw)(other, 3, 1, 0, 0);
    nvn_rec_seg_end();
}

/** A call on another command buffer fails the segment: nothing reaches the driver and the join is refused. */
TEST(nvn_recorder_segment_with_a_call_on_another_command_buffer_is_not_joined)
{
    vkf_fns saved = g.fns;
    install();
    memset(&drv, 0, sizeof drv);
    drv.h = 0xcbf29ce484222325ull;
    drv.main = pthread_self();
    nvn_rec_test_mode(1, true);
    VkCommandBuffer cb = (VkCommandBuffer)H(0x91);
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VK(vkBeginCommandBuffer)(cb, &bi);
    nvn_rec_start(cb);
    uint64_t before = drv.calls;
    nvn_rec_seg *s = nvn_rec_seg_new();
    CHECK(s != NULL);
    CHECK(nvn_rec_seg_ready());
    nvn_rec_seg_reset(s, cb);
    seg_other_cb(s, (VkCommandBuffer)H(0x92));
    CHECK(!nvn_rec_seg_ok(s));
    CHECK(!nvn_rec_seg_join(s));
    /* a segment recorded while one is active is not ready to join anything itself */
    nvn_rec_seg_begin(s);
    CHECK(!nvn_rec_seg_ready());
    CHECK(nvn_rec_seg_active());
    nvn_rec_seg_end();
    CHECK(!nvn_rec_seg_active());
    VK(vkEndCommandBuffer)(cb);
    CHECK_EQ(drv.calls, before + 1u);
    /* off: segments are never ready, the range is replayed in place */
    nvn_rec_test_mode(0, true);
    VK(vkBeginCommandBuffer)(cb, &bi);
    nvn_rec_start(cb);
    CHECK(!nvn_rec_seg_ready());
    VK(vkEndCommandBuffer)(cb);
    nvn_rec_test_mode(-1, true);
    nvn_rec_seg_free(s);
    g.fns = saved;
}

/** Many parallel batches in a row (the race test; run it under TSan too): every one gives the serial calls. */
TEST(nvn_recorder_segments_stay_in_order_over_many_parallel_batches)
{
    vkf_fns saved = g.fns;
    install();
    uint64_t h_ref, n_ref;
    seg_run_mode(1, true, false, &h_ref, &n_ref, NULL);
    for (int it = 0; it < 40; it++) {
        uint64_t h, n;
        seg_run_mode(1, true, true, &h, &n, NULL);
        CHECK_EQ(n, n_ref);
        CHECK_EQ(h, h_ref);
    }
    g.fns = saved;
}

/* ---- Segments with sets made on the recorder: segment-local ids, a block of the batch's ids at the join ---- */

#define SSEG_DRAWS 24u

/** @brief Draw i of batch b as split_scene makes it (sets new, or the sets of two draws before bound again). */
static void sseg_draw(VkCommandBuffer cb, uint32_t b, uint32_t i, uint32_t k, VkDescriptorSet keep[][2])
{
    static const VkDescriptorSetLayout lay[2] = { (VkDescriptorSetLayout)(uintptr_t)0x41, (VkDescriptorSetLayout)(uintptr_t)0x42 };
    VkDescriptorSet sets[3] = { NULL, NULL, (VkDescriptorSet)H(0x600) };
    if (i % 3 == 2) {
        sets[0] = keep[i - 2][0], sets[1] = keep[i - 2][1];
    } else {
        nvn_buffer_write writes[3];
        VkDescriptorBufferInfo bufs[3] = { { (VkBuffer)H(0x1200), k * 256ull, 256 },
                                           { (VkBuffer)H(0x1201), k * 16ull, 64 },
                                           { (VkBuffer)H(0x1202), 0, VK_WHOLE_SIZE } };
        static const uint8_t which[3] = { 0, 1, 1 };
        for (uint32_t w = 0; w < 3; w++)
            writes[w] = (nvn_buffer_write){ bufs[w], w, 0, which[w], w == 2 };
        CHECK_EQ(nvn_rec_sets(b % 2, lay, 3, writes, sets), NVN_REC_SETS_OK);
    }
    keep[i][0] = sets[0], keep[i][1] = sets[1];
    VK(vkCmdBindDescriptorSets)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, (VkPipelineLayout)H(0x700), 0, 3, sets, 0, NULL);
    VK(vkCmdDraw)(cb, 3, 1, k, 0);
}

typedef struct {
    VkCommandBuffer cb;
    uint32_t b, w, nranges;
    nvn_rec_seg **segs;
    int *ready;
} sseg_job;

static void *sseg_worker(void *arg)
{
    sseg_job *j = arg;
    for (uint32_t r = j->w; r < j->nranges; r += SEG_WORKERS) {
        VkDescriptorSet keep[SSEG_DRAWS][2];
        nvn_rec_seg_begin(j->segs[r]);
        for (uint32_t i = 0; i < SSEG_DRAWS; i++)
            sseg_draw(j->cb, j->b, i, j->b * 10000 + r * SSEG_DRAWS + i, keep);
        nvn_rec_seg_end();
        __atomic_store_n(&j->ready[r], 1, __ATOMIC_RELEASE);
    }
    return NULL;
}

/** @brief 4 batches of ranges of 24 draws, serially or on SEG_WORKERS threads; the driver hash and the draws' sets. */
static void sseg_run(bool par, uint64_t *h, uint64_t *seen, uint32_t *draws)
{
    enum { RANGES = 20 };
    memset(&drv, 0, sizeof drv);
    memset(&ds, 0, sizeof ds);
    drv.h = 0xcbf29ce484222325ull;
    drv.main = pthread_self();
    nvn_rec_test_mode(1, true);
    nvn_rec_sets_test_forget();
    static nvn_rec_seg *segs[RANGES];
    static int ready[RANGES];
    for (uint32_t r = 0; r < RANGES; r++)
        if (!segs[r])
            CHECK((segs[r] = nvn_rec_seg_new()) != NULL);
    for (uint32_t b = 0; b < 4; b++) {
        VkCommandBuffer cb = (VkCommandBuffer)H(0x77 + b % 2);
        VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        nvn_rec_sets_reset(b % 2);
        VK(vkResetCommandBuffer)(cb, 0);
        VK(vkBeginCommandBuffer)(cb, &bi);
        nvn_rec_start(cb);
        if (!par) {
            for (uint32_t r = 0; r < RANGES; r++) {
                VkDescriptorSet keep[SSEG_DRAWS][2];
                for (uint32_t i = 0; i < SSEG_DRAWS; i++)
                    sseg_draw(cb, b, i, b * 10000 + r * SSEG_DRAWS + i, keep);
            }
        } else {
            CHECK(nvn_rec_seg_ready());
            for (uint32_t r = 0; r < RANGES; r++) {
                CHECK(nvn_rec_seg_done(segs[r]));
                nvn_rec_seg_reset(segs[r], cb);
                ready[r] = 0;
            }
            pthread_t th[SEG_WORKERS];
            sseg_job jobs[SEG_WORKERS];
            for (uint32_t w = 0; w < SEG_WORKERS; w++) {
                jobs[w] = (sseg_job){ cb, b, w, RANGES, segs, ready };
                CHECK_EQ(pthread_create(&th[w], NULL, sseg_worker, &jobs[w]), 0);
            }
            for (uint32_t r = 0; r < RANGES; r++) {
                while (!__atomic_load_n(&ready[r], __ATOMIC_ACQUIRE))
                    sched_yield();
                CHECK(nvn_rec_seg_ok(segs[r]));
                CHECK(nvn_rec_seg_join(segs[r]));
            }
            for (uint32_t w = 0; w < SEG_WORKERS; w++)
                pthread_join(th[w], NULL);
        }
        VK(vkEndCommandBuffer)(cb);
    }
    *h = drv.h;
    *draws = ds.draws;
    memcpy(seen, ds.seen, sizeof ds.seen);
    nvn_rec_sets_test_forget();
    nvn_rec_test_mode(-1, true);
}

/** Sets a worker's segment makes on the recorder get the same real sets, in the same order, as made in place. */
TEST(nvn_recorder_segment_sets_reach_each_draw_as_made_in_place)
{
    vkf_fns saved = g.fns;
    install();
    SET(vkCreateDescriptorPool, f_create_pool);
    SET(vkResetDescriptorPool, f_reset_pool);
    SET(vkAllocateDescriptorSets, f_alloc_sets);
    SET(vkUpdateDescriptorSets, f_update_sets);
    SET(vkCmdBindDescriptorSets, f_bind_sets2);
    SET(vkCmdDraw, f_draw2);
    static uint64_t s_ser[4096], s_par[4096];
    uint64_t h_ser, h_par;
    uint32_t d_ser, d_par;
    sseg_run(false, &h_ser, s_ser, &d_ser);
    uint32_t virt_ser = ds.virt;
    for (int it = 0; it < 10; it++) {
        sseg_run(true, &h_par, s_par, &d_par);
        CHECK_EQ(d_par, d_ser);
        CHECK_EQ(h_par, h_ser);
        CHECK_EQ(ds.virt, 0u);
        CHECK(!memcmp(s_par, s_ser, sizeof s_ser));
    }
    g.fns = saved;
    CHECK_EQ(d_ser, 4u * 20u * SSEG_DRAWS);
    CHECK_EQ(virt_ser, 0u);
    /* each draw bound the set holding its own offset, or the one of two draws before */
    for (uint32_t i = 0; i < d_ser && i < 4096; i++) {
        uint32_t k = (i / (20 * SSEG_DRAWS)) * 10000 + i % (20 * SSEG_DRAWS);
        uint32_t own = i % 3 == 2 ? k - 2 : k;
        CHECK_EQ(s_ser[i], own * 256ull);
    }
}

/* ---- Recording contexts: a thread that prepares a range records with a context of its own. ---- */

TEST(nvn_recorder_counts_only_accepted_commands)
{
    nvn_stats_reset(NULL, true);
    nvn_rctx *rc = nvn_vk_rctx_new();
    CHECK(rc);
    for (unsigned i = 0; i < 2; i++) {
        nvn_vk_rctx_copy(rc, NULL);
        nvn_vk_rctx_use(rc);
        nvn_stats_begin();
        nvn_stats_mark(NVN_STATS_PARTIAL);
        nvn_stats_end(NVN_CMD_DRAW_ARRAYS, RL_OK, false);
        if (!i)
            nvn_vk_range_fail("discard after command");
        nvn_vk_rctx_use(NULL);
        CHECK_EQ(nvn_stats_count(NVN_CMD_DRAW_ARRAYS, NVN_STATS_PARTIAL), 0u);
    }
    nvn_vk_rctx_adopt(rc);
    CHECK_EQ(nvn_stats_count(NVN_CMD_DRAW_ARRAYS, NVN_STATS_PARTIAL), 1u);
    nvn_vk_rctx_free(rc);
    nvn_stats_reset(NULL, false);
}

TEST(nvn_recorder_publishes_draw_history_only_on_adopt)
{
    nvn_rctx *rc = nvn_vk_rctx_new();
    CHECK(rc);
    const uint64_t seq = nvn_vk_submitted() + 1;
    nvn_draw_batch *b = &nvn_recent_draws.batches[seq % (NVN_SLOTS + 1)];
    nvn_draw_batch saved = *b;
    *b = (nvn_draw_batch){0};
    nvn_draw_crumb note = { .count = 1 };
    nvn_draw_remember(&nvn_recent_draws, seq, &note);
    nvn_draw_note("owner", NULL, 0);
    for (unsigned i = 0; i < 2; i++) {
        nvn_vk_rctx_copy(rc, NULL);
        nvn_vk_rctx_use(rc);
        for (uint32_t j = 0; j < NVN_DRAW_TAIL + 3; j++) {
            note.count = 100 * (i + 1) + j;
            nvn_draw_remember(&nvn_recent_draws, seq, &note);
        }
        nvn_draw_note(i ? "accepted" : "discarded", NULL, 0);
        if (!i)
            nvn_vk_range_fail("refused after recording draws");
        nvn_vk_rctx_use(NULL);
        CHECK_EQ(b->draws, 1u);
        CHECK_EQ(b->tail[0].count, 1u);
        CHECK(strcmp(nvn_draw_last(), "owner") == 0);
    }
    nvn_vk_rctx_adopt(rc);
    CHECK_EQ(b->draws, NVN_DRAW_TAIL + 4u);
    for (uint32_t j = 3; j < NVN_DRAW_TAIL + 3; j++)
        CHECK_EQ(b->tail[(j + 1) % NVN_DRAW_TAIL].count, 200 + j);
    CHECK(strcmp(nvn_draw_last(), "accepted") == 0);
    nvn_draw_note("owner", NULL, 0);
    *b = saved;
    nvn_vk_rctx_free(rc);
}

TEST(nvn_recorder_refuses_breadcrumbs_before_reserving_a_marker)
{
    volatile uint32_t words[2] = {0};
    nvn_crumb_test_attach(words);
    nvn_crumb_test_force(1);
    nvn_crumb_test_reset();
    nvn_rctx *rc = nvn_vk_rctx_new();
    CHECK(rc);
    nvn_draw_crumb draw = { .count = 3 };
    uint64_t first = nvn_crumb_before(NULL, 'd', &draw);
    nvn_vk_rctx_use(rc);
    uint64_t discarded = nvn_crumb_before(NULL, 'd', &draw);
    nvn_vk_rctx_use(NULL);
    uint64_t next = nvn_crumb_before(NULL, 'd', &draw);
    nvn_crumb_test_attach(NULL);
    nvn_crumb_test_force(-1);
    CHECK_EQ(first, 1u);
    CHECK_EQ(discarded, 0u);
    CHECK_EQ(next, 2u);
    CHECK(nvn_vk_rctx_failed(rc, NULL));
    nvn_vk_rctx_free(rc);
}

TEST(nvn_recorder_refuses_alias_sync_before_mutating_image)
{
    nvn_rctx *rc = nvn_vk_rctx_new();
    CHECK(rc);
    vimg image = { .sync_pending = true, .used_present = UINT64_MAX, .hot_present = UINT64_MAX };
    replay r = {0};
    uint64_t lists, steps, after_lists, after_steps;
    nvn_vk_alias_counts(&lists, &steps);
    nvn_vk_rctx_use(rc);
    vimg *v = nvn_vk_image_sync(&r, &image);
    nvn_vk_rctx_use(NULL);
    nvn_vk_alias_counts(&after_lists, &after_steps);
    CHECK(image.sync_pending);
    CHECK_EQ(image.alias_epoch, 0u);
    CHECK_EQ(image.used_present, UINT64_MAX);
    CHECK_EQ(image.hot_present, UINT64_MAX);
    CHECK_EQ(after_lists, lists);
    CHECK_EQ(after_steps, steps);
    CHECK(!v && nvn_vk_rctx_failed(rc, NULL));
    nvn_vk_rctx_copy(rc, NULL);
    nvn_gfx st = { .ncolor = 1, .color = { { .v = &image } } };
    r.st = &st;
    VkRect2D area;
    nvn_vk_rctx_use(rc);
    bool began = nvn_vk_begin_rendering(&r, &area);
    nvn_vk_rctx_use(NULL);
    CHECK(!began && nvn_vk_rctx_failed(rc, NULL));
    CHECK(image.sync_pending);
    CHECK(nvn_vk_image_sync(&r, &image) == &image);
    CHECK(!image.sync_pending);
    CHECK(image.alias_epoch != 0);
    free(image.aliases);
    nvn_vk_rctx_free(rc);
}

static unsigned worker_queries, depth_calls;
static struct depth_call {
    VkCommandBuffer cb;
    VkImage image;
    VkImageLayout layout;
    uint32_t count;
    VkClearDepthStencilValue clear;
    VkImageSubresourceRange range;
} depth_trace[4];

static void depth_properties(VkPhysicalDevice phys, VkFormat format, VkFormatProperties *out)
{
    (void)phys;
    worker_queries += nvn_vk_range_worker();
    *out = (VkFormatProperties){0};
    if (format == VK_FORMAT_S8_UINT)
        out->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
}

static void capture_depth(VkCommandBuffer cb, VkImage image, VkImageLayout layout, const VkClearDepthStencilValue *clear,
                          uint32_t count, const VkImageSubresourceRange *range)
{
    if (depth_calls < 4) {
        struct depth_call *call = &depth_trace[depth_calls];
        call->cb = cb;
        call->image = image;
        call->layout = layout;
        call->count = count;
        call->clear = *clear;
        call->range = *range;
    }
    depth_calls++;
}

TEST(nvn_recorder_depth_variants_match_serial_without_worker_queries)
{
    vkf_fns saved = g.fns;
    VkPhysicalDevice phys = g.phys;
    VkCommandBuffer saved_cb = g.cb;
    nvn_rctx *rc = nvn_vk_rctx_new();
    nvn_rec_seg *seg = nvn_rec_seg_new();
    CHECK(rc && seg);
    install();
    SET(vkGetPhysicalDeviceFormatProperties, depth_properties);
    SET(vkCmdClearDepthStencilImage, capture_depth);
    g.phys = (VkPhysicalDevice)H(0x21);
    g.cb = (VkCommandBuffer)H(0x22);
    nvn_vk_probe_depth_variants();
    depth_calls = worker_queries = 0;
    memset(depth_trace, 0, sizeof depth_trace);
    VkFormat formats[4];
    bool joined = false;
    for (unsigned worker = 0; worker < 2; worker++) {
        nvn_rec_test_mode(worker, true);
        nvn_rec_start(g.cb);
        if (worker) {
            nvn_vk_rctx_copy(rc, NULL);
            nvn_rec_seg_reset(seg, g.cb);
            nvn_vk_rctx_use(rc);
            nvn_rec_seg_begin(seg);
        }
        for (unsigned i = 0; i < 2; i++) {
            VkImageSubresourceRange range = { 0, 0, 1, i, 1 };
            formats[2 * worker + i] = nvn_vk_format(i ? 0x33 : 0x31, &range.aspectMask);
            VkClearDepthStencilValue clear = { 0.25f, 17 + i };
            VK(vkCmdClearDepthStencilImage)(g.cb, (VkImage)H(0x23 + i), VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &range);
        }
        if (worker) {
            nvn_rec_seg_end();
            nvn_vk_rctx_use(NULL);
            joined = !nvn_vk_rctx_failed(rc, NULL) && nvn_rec_seg_calls(seg) == 2 && nvn_rec_seg_join(seg);
        }
        VK(vkEndCommandBuffer)(g.cb);
    }
    nvn_rec_test_mode(-1, true);
    g.cb = saved_cb;
    g.phys = phys;
    g.fns = saved;
    nvn_vk_probe_depth_variants();
    nvn_rec_seg_free(seg);
    nvn_vk_rctx_free(rc);
    CHECK_EQ(worker_queries, 0u);
    CHECK(joined);
    CHECK_EQ(depth_calls, 4u);
    CHECK_EQ(formats[0], VK_FORMAT_S8_UINT);
    CHECK_EQ(formats[1], VK_FORMAT_D32_SFLOAT_S8_UINT);
    CHECK_EQ(depth_trace[0].range.aspectMask, VK_IMAGE_ASPECT_STENCIL_BIT);
    CHECK_EQ(depth_trace[1].range.aspectMask, VK_IMAGE_ASPECT_STENCIL_BIT | VK_IMAGE_ASPECT_DEPTH_BIT);
    CHECK(!memcmp(formats, formats + 2, 2 * sizeof *formats));
    CHECK(!memcmp(depth_trace, depth_trace + 2, 2 * sizeof *depth_trace));
}

static void status_draw(VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, uint32_t count, uint32_t stride)
{
    (void)buf;
    (void)off;
    (void)stride;
    f_draw(cb, 3, count, 0, 0);
}

/* The compute-backed mesh draw records its status copy before the draw. Discard it,
 * then join a fresh segment: both must address exactly the same next status word. */
TEST(nvn_recorder_refusal_after_draw_mesh_status)
{
    vkf_fns saved = g.fns;
    install();
    SET(vkCmdDrawIndirect, status_draw);
    nvn_rec_test_mode(1, true);
    VkCommandBuffer cb = (VkCommandBuffer)H(0x95), saved_cb = g.cb;
    g.cb = cb;
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VK(vkBeginCommandBuffer)(cb, &bi);
    nvn_rec_start(cb);
    nvn_rctx *rc = nvn_vk_rctx_new();
    nvn_rec_seg *seg = nvn_rec_seg_new();
    CHECK(rc && seg);
    uint32_t before = *nvn_vk_mesh_status_count(), local[2], owner[2];
    for (unsigned i = 0; i < 2; i++) {
        nvn_vk_rctx_copy(rc, NULL);
        nvn_rec_seg_reset(seg, cb);
        nvn_vk_rctx_use(rc);
        nvn_rec_seg_begin(seg);
        nvn_draw_mesh_status_copy((VkBuffer)H(0xc00), (VkBuffer)H(0xc01));
        VK(vkCmdDrawIndirect)(cb, (VkBuffer)H(0xc00), 0, 1, 16);
        local[i] = *nvn_vk_mesh_status_count();
        if (!i)
            nvn_vk_range_fail("refused after a mesh draw");
        nvn_rec_seg_end();
        nvn_vk_rctx_use(NULL);
        CHECK_EQ(nvn_rec_seg_calls(seg), 2u);
        CHECK_EQ(nvn_vk_rctx_failed(rc, NULL), !i);
        owner[i] = *nvn_vk_mesh_status_count();
    }
    CHECK(nvn_rec_seg_join(seg));
    nvn_vk_rctx_adopt(rc);
    nvn_rec_drain();
    uint32_t after = *nvn_vk_mesh_status_count();
    *nvn_vk_mesh_status_count() = before;
    nvn_rec_seg_free(seg);
    nvn_vk_rctx_free(rc);
    VK(vkEndCommandBuffer)(cb);
    g.cb = saved_cb;
    nvn_rec_test_mode(-1, true);
    g.fns = saved;
    t_note("mesh before=%u local=%u,%u owner=%u,%u joined=%u\n", before, local[0], local[1], owner[0], owner[1], after);
    CHECK_EQ(owner[0], before);
    CHECK_EQ(owner[1], before);
    CHECK_EQ(local[0], before + 1);
    CHECK_EQ(local[1], before + 1);
    CHECK_EQ(after, before + 1);
}

/** @brief A worker's range on its own context: the barrier and bind dedupe start from the copy it was handed. */
static void *rctx_worker(void *arg)
{
    void **a = arg;
    nvn_rctx *c = a[0];
    nvn_rec_seg *s = a[1];
    VkCommandBuffer cb = (VkCommandBuffer)a[2];
    nvn_vk_rctx_use(c);
    nvn_rec_seg_begin(s);
    /* the replay's context just recorded a barrier: in the copy, a second one with nothing between is dropped */
    nvn_vk_barrier(cb);
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, (VkPipeline)H(0x301));
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, (VkPipeline)H(0x301));
    VK(vkCmdDraw)(cb, 3, 1, 0, 0);
    nvn_vk_barrier(cb);
    nvn_rec_seg_end();
    nvn_vk_rctx_use(NULL);
    return NULL;
}

/** @brief The same range recorded in place on the replay's context: barrier, two binds of one pipeline, draw, barrier. */
static void rctx_inline(VkCommandBuffer cb)
{
    nvn_vk_barrier(cb);
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, (VkPipeline)H(0x301));
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, (VkPipeline)H(0x301));
    VK(vkCmdDraw)(cb, 3, 1, 0, 0);
    nvn_vk_barrier(cb);
}

static void rctx_run(bool par, uint64_t *h, uint64_t *barriers, VkPipeline *held_after)
{
    memset(&drv, 0, sizeof drv);
    drv.h = 0xcbf29ce484222325ull;
    drv.main = pthread_self();
    nvn_rec_test_mode(1, true);
    VkCommandBuffer cb = (VkCommandBuffer)H(0x95), saved_cb = g.cb;
    /* the bind dedupe records on g.cb, the batch's command buffer, as the replay does */
    g.cb = cb;
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VK(vkBeginCommandBuffer)(cb, &bi);
    nvn_rec_start(cb);
    nvn_dyn_reset();
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, (VkPipeline)H(0x300));
    nvn_vk_barrier(cb);
    if (!par) {
        rctx_inline(cb);
    } else {
        nvn_rctx *c = nvn_vk_rctx_new();
        nvn_rec_seg *s = nvn_rec_seg_new();
        CHECK(c && s);
        nvn_vk_rctx_copy(c, NULL);
        nvn_rec_seg_reset(s, cb);
        void *a[3] = { c, s, cb };
        pthread_t th;
        CHECK_EQ(pthread_create(&th, NULL, rctx_worker, a), 0);
        pthread_join(th, NULL);
        /* the replay's context did not move while the worker recorded */
        CHECK_EQ(nvn_cmd_held_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS), (VkPipeline)H(0x300));
        CHECK(nvn_rec_seg_join(s));
        nvn_vk_rctx_adopt(c);
        nvn_rec_drain();
        nvn_rec_seg_free(s);
        nvn_vk_rctx_free(c);
    }
    *held_after = nvn_cmd_held_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS);
    /* after the range: a barrier right after the range's last one is dropped in both (the context moved with it) */
    nvn_vk_barrier(cb);
    VK(vkCmdDraw)(cb, 4, 1, 0, 0);
    VK(vkEndCommandBuffer)(cb);
    *barriers = drv.barriers;
    *h = drv.h;
    g.cb = saved_cb;
    nvn_rec_test_mode(-1, true);
}

TEST(nvn_a_range_recorded_on_its_own_context_makes_the_calls_of_the_replays)
{
    vkf_fns saved = g.fns;
    install();
    uint64_t b_ser, b_par;
    VkPipeline p_ser, p_par;
    uint64_t h_ser = 0, h_par = 1;
    rctx_run(false, &h_ser, &b_ser, &p_ser);
    rctx_run(true, &h_par, &b_par, &p_par);
    g.fns = saved;
    CHECK_EQ(h_par, h_ser);
    CHECK_EQ(b_par, b_ser);
    /* the leading barrier after a barrier and the second bind are dropped; the trailing one is not */
    CHECK_EQ(b_ser, 2u);
    CHECK_EQ(p_ser, (VkPipeline)H(0x301));
    CHECK_EQ(p_par, p_ser);
}

/* ---- Counter queries of ranges recorded on several workers at once (stand-in driver: runs under TSan). ---- */

static VkResult f_create_qpool(VkDevice dev, const VkQueryPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkQueryPool *out)
{
    (void)dev, (void)a;
    static uint64_t next = 0x7000;
    *out = (VkQueryPool)(uintptr_t)(next += 0x10 + ci->queryType);
    return VK_SUCCESS;
}
static void f_reset_qpool(VkDevice dev, VkQueryPool p, uint32_t first, uint32_t n) { (void)dev, (void)p, (void)first, (void)n; }
static void f_begin_query(VkCommandBuffer cb, VkQueryPool p, uint32_t q, VkQueryControlFlags f)
{
    note(50);
    MIX(cb), MIX(p), MIX(q), MIX(f);
}
static void f_end_query(VkCommandBuffer cb, VkQueryPool p, uint32_t q)
{
    note(51);
    MIX(cb), MIX(p), MIX(q);
}

#define CQ_RANGES 48u

typedef struct {
    nvn_gfx st;
    nvn_rctx *rc;
    nvn_counters_ctx *cc;
    nvn_rec_seg *seg;
    uint32_t i;
    int ready;
} cq_range;

/** @brief Range i: draws of one queue's state, each opening or keeping the query pair, closed every third draw. */
static void cq_body(nvn_gfx *st, uint32_t i)
{
    for (uint32_t d = 0; d < 3 + i % 5; d++) {
        st->counting = true;
        st->counter_valid = (d + i) % 4 == 0 ? 1u << NVN_COUNTER_SAMPLES_PASSED : 0x7ffeu;
        uint32_t slot = nvn_counters_begin_draw(st, d % 2, false, false);
        CHECK(slot != UINT32_MAX);
        VK(vkCmdDraw)(g.cb, 3 + d, 1, i, 0);
        if (d % 3 == 2)
            nvn_counters_close_query();
    }
    nvn_counters_close_query();
}

typedef struct {
    cq_range *r;
    uint32_t w, nw;
} cq_job;

static void *cq_worker(void *arg)
{
    cq_job *j = arg;
    for (uint32_t i = j->w; i < CQ_RANGES; i += j->nw) {
        cq_range *r = &j->r[i];
        nvn_vk_rctx_use(r->rc);
        nvn_counters_ctx_use(r->cc);
        nvn_rec_seg_begin(r->seg);
        cq_body(&r->st, i);
        nvn_rec_seg_end();
        nvn_counters_ctx_use(NULL);
        nvn_vk_rctx_use(NULL);
        __atomic_store_n(&r->ready, 1, __ATOMIC_RELEASE);
    }
    return NULL;
}

static void cq_run(bool par, uint32_t *queries, uint64_t *hash)
{
    memset(&drv, 0, sizeof drv);
    drv.h = 0xcbf29ce484222325ull;
    drv.main = pthread_self();
    nvn_rec_test_mode(1, true);
    VkCommandBuffer cb = (VkCommandBuffer)H(0x97), saved_cb = g.cb;
    g.cb = cb;
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VK(vkBeginCommandBuffer)(cb, &bi);
    nvn_rec_start(cb);
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    st.counting = true;
    /* the batch's pools exist (made by an earlier counted draw on the replay thread), and the pair is closed */
    CHECK(nvn_counters_begin_draw(&st, 0, false, false) != UINT32_MAX);
    nvn_counters_close_query();
    if (!par) {
        for (uint32_t i = 0; i < CQ_RANGES; i++)
            cq_body(&st, i);
    } else {
        static cq_range rr[CQ_RANGES];
        for (uint32_t i = 0; i < CQ_RANGES; i++) {
            CHECK(nvn_gfx_range_copy(&rr[i].st, &st));
            rr[i].i = i;
            rr[i].ready = 0;
            if (!rr[i].rc)
                rr[i].rc = nvn_vk_rctx_new(), rr[i].cc = nvn_counters_ctx_new(), rr[i].seg = nvn_rec_seg_new();
            CHECK(rr[i].rc && rr[i].cc && rr[i].seg);
            nvn_vk_rctx_copy(rr[i].rc, NULL);
            CHECK(nvn_counters_ctx_start(rr[i].cc));
            nvn_rec_seg_reset(rr[i].seg, cb);
        }
        pthread_t th[SEG_WORKERS];
        cq_job jobs[SEG_WORKERS];
        for (uint32_t w = 0; w < SEG_WORKERS; w++) {
            jobs[w] = (cq_job){ rr, w, SEG_WORKERS };
            CHECK_EQ(pthread_create(&th[w], NULL, cq_worker, &jobs[w]), 0);
        }
        for (uint32_t i = 0; i < CQ_RANGES; i++) {
            while (!__atomic_load_n(&rr[i].ready, __ATOMIC_ACQUIRE))
                sched_yield();
            CHECK(!nvn_counters_ctx_failed(rr[i].cc));
            CHECK(nvn_counters_ctx_join(rr[i].cc, rr[i].seg, &rr[i].st, &st));
            CHECK(nvn_rec_seg_join(rr[i].seg));
            nvn_vk_rctx_adopt(rr[i].rc);
            CHECK(nvn_gfx_range_adopt(&st, &rr[i].st));
        }
        for (uint32_t w = 0; w < SEG_WORKERS; w++)
            pthread_join(th[w], NULL);
    }
    *queries = nvn_counters_begin_draw(&st, 0, false, false);
    nvn_counters_close_query();
    nvn_counters_abandon();
    VK(vkEndCommandBuffer)(cb);
    g.cb = saved_cb;
    nvn_rec_test_mode(-1, true);
    *hash = drv.h;
}

/** Ranges' counter queries recorded on 4 workers at once join as the queries of the ranges replayed in place. */
TEST(nvn_counter_queries_of_ranges_on_several_workers_join_in_place)
{
    vkf_fns saved = g.fns;
    VkDevice saved_dev = g.dev;
    install();
    SET(vkCreateQueryPool, f_create_qpool);
    SET(vkResetQueryPool, f_reset_qpool);
    SET(vkCmdBeginQuery, f_begin_query);
    SET(vkCmdEndQuery, f_end_query);
    bool qok = g.query_ok;
    g.query_ok = true;
    uint32_t q_ser = 0, q_par = 1;
    uint64_t h_ser = 0;
    cq_run(false, &q_ser, &h_ser);
    for (int it = 0; it < 20; it++) {
        uint64_t h = 1;
        cq_run(true, &q_par, &h);
        CHECK_EQ(q_par, q_ser);
        CHECK_EQ(h, h_ser);
    }
    g.query_ok = qok;
    g.dev = saved_dev;
    g.fns = saved;
    /* the queries the ranges opened came before the next draw's: it got the batch's next slot */
    CHECK(q_ser > CQ_RANGES);
}

/* ---- A range's draws' sets made on a worker: its own set memo, hit and missed as the range in place does. ---- */

/** @brief Range k's draws: 40 draws over 7 distinct write lists (arena offsets from the range's start), so the memo hits. */
static void msets_range(replay *r, uint32_t k, uint64_t base)
{
    static const VkDescriptorSetLayout lay[2] = { (VkDescriptorSetLayout)(uintptr_t)0x51, (VkDescriptorSetLayout)(uintptr_t)0x52 };
    for (uint32_t i = 0; i < 40; i++) {
        uint32_t v = (i * 5 + k) % 7;
        nvn_buffer_write w[2] = { { { nvn_vk_arena_buf(), base + v * 256ull, 256 }, 0, 0, 0, 0 },
                                  { { (VkBuffer)H(0x1301), v * 64ull, 64 }, 1, 0, 1, 0 } };
        VkDescriptorSet sets[3] = { NULL, NULL, (VkDescriptorSet)H(0x600) };
        CHECK_EQ(nvn_draw_test_sets(r, lay, w, 2, sets), RL_OK);
        VK(vkCmdBindDescriptorSets)(g.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, (VkPipelineLayout)H(0x700), 0, 3, sets, 0, NULL);
        VK(vkCmdDraw)(g.cb, 3, 1, k * 100 + i, 0);
    }
}

typedef struct {
    replay r;
    nvn_rctx *rc;
    nvn_rec_seg *seg;
    uint32_t k;
    int ready;
} mjob;

static void *msets_worker(void *arg)
{
    mjob *j = arg;
    nvn_vk_rctx_use(j->rc);
    nvn_rec_seg_begin(j->seg);
    msets_range(&j->r, j->k, 0);
    nvn_rec_seg_end();
    nvn_vk_rctx_use(NULL);
    __atomic_store_n(&j->ready, 1, __ATOMIC_RELEASE);
    return NULL;
}

/** @brief 6 ranges in place (each a new memo generation) or on 3 workers, joined in order; the driver's hash. */
static void msets_run(bool par, uint32_t *allocs, uint64_t *hash)
{
    memset(&drv, 0, sizeof drv);
    memset(&ds, 0, sizeof ds);
    drv.h = 0xcbf29ce484222325ull;
    drv.main = pthread_self();
    nvn_rec_test_mode(1, true);
    nvn_rec_sets_test_forget();
    VkCommandBuffer cb = (VkCommandBuffer)H(0x98), saved_cb = g.cb;
    g.cb = cb;
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    nvn_rec_sets_reset(g.slot);
    VK(vkBeginCommandBuffer)(cb, &bi);
    nvn_rec_start(cb);
    static replay r;
    memset(&r, 0, sizeof r);
    if (!par) {
        for (uint32_t k = 0; k < 6; k++) {
            g.memo_gen++;
            msets_range(&r, k, 0);
        }
        (void)msets_worker;
    } else {
        static mjob j[6];
        pthread_t th[6];
        for (uint32_t k = 0; k < 6; k++) {
            if (!j[k].rc)
                j[k].rc = nvn_vk_rctx_new(), j[k].seg = nvn_rec_seg_new();
            j[k].r = r;
            j[k].k = k;
            j[k].ready = 0;
            nvn_vk_rctx_copy(j[k].rc, NULL);
            nvn_rec_seg_reset(j[k].seg, cb);
        }
        for (uint32_t k = 0; k < 6; k++)
            CHECK_EQ(pthread_create(&th[k], NULL, msets_worker, &j[k]), 0);
        for (uint32_t k = 0; k < 6; k++) {
            pthread_join(th[k], NULL);
            CHECK(!nvn_vk_rctx_failed(j[k].rc, NULL));
            /* the range's writes name its upload window: joined at the arena's start, as each range in place starts */
            g.arena_used = 0;
            CHECK(nvn_vk_rctx_join_arena(j[k].rc, j[k].seg));
            CHECK(nvn_rec_seg_join(j[k].seg));
            nvn_vk_rctx_adopt(j[k].rc);
        }
        nvn_rec_drain();
    }
    VK(vkEndCommandBuffer)(cb);
    *allocs = ds.allocs;
    g.cb = saved_cb;
    nvn_rec_sets_test_forget();
    nvn_rec_test_mode(-1, true);
    *hash = drv.h;
}

TEST(nvn_a_ranges_sets_made_on_workers_hit_and_miss_as_in_place)
{
    vkf_fns saved = g.fns;
    install();
    SET(vkCreateDescriptorPool, f_create_pool);
    SET(vkResetDescriptorPool, f_reset_pool);
    SET(vkAllocateDescriptorSets, f_alloc_sets);
    SET(vkUpdateDescriptorSets, f_update_sets);
    SET(vkCmdBindDescriptorSets, f_bind_sets2);
    SET(vkCmdDraw, f_draw2);
    uint32_t a_ser = 0, a_par = 0;
    uint64_t h_ser = 0, h_par = 1;
    msets_run(false, &a_ser, &h_ser);
    for (int it = 0; it < 10; it++) {
        uint32_t a = 0;
        msets_run(true, &a, &h_par);
        CHECK_EQ(h_par, h_ser);
        a_par = a;
    }
    g.fns = saved;
    /* each range made 7 set pairs (its 7 write lists), the other 33 draws hit its own memo */
    CHECK_EQ(a_ser, 6u * 7u);
    CHECK_EQ(a_par, a_ser);
}
