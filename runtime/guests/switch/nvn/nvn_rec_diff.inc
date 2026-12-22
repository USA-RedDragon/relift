/**
 * @file nvn_rec_diff.inc
 * @brief Same-build differential tests only. Compare files from two successful, independent runs.
 *
 * The producer brackets a batch while drained. Only the consumer writes its calls, at run_hash (including
 * the contents of joined segments, never a segment pointer or a refused attempt). No address scanning:
 * handles get typed first-use names, NULL stays zero, data and offsets stay literal. This compares aliasing
 * and order, not creation parameters of objects made outside the recorder. The fixtures must keep such
 * objects alive and initialize their contents identically. Use readbacks as a separate oracle.
 *
 * Native endian: u32 command, u32 byte count, exactly that many bytes. Special commands UINT32_MAX, -1,
 * -2 (relative to UINT32_MAX) denote begin, end, and the split pipeline lookup result. Between streams
 * the harness inserts "NVN_DIFF_STREAM!" and a u32 index. Parse at record boundaries, not by substring:
 * buffer data is arbitrary. The environment is fixed before recording; one process owns one output file.
 */
#if defined(RL_CHECKS)
#include "hos.h"
enum diff_type {
    D_COMMAND = 1, D_DEVICE, D_BUFFER, D_IMAGE, D_VIEW, D_SAMPLER, D_TEXEL, D_QUERY,
    D_PIPELINE, D_LAYOUT, D_SET_LAYOUT, D_SET, D_POOL, D_ADDRESS, D_TYPES
};

typedef struct diff_name {
    struct diff_name *next;
    uint64_t bits;
    uint32_t type, serial;
} diff_name;

static struct {
    FILE *file;
    diff_name *names[4096];
    uint32_t last[D_TYPES];
    uint8_t *out;
    size_t used;
    const uint8_t *in;
    size_t left;
    uint64_t calls, base;
    uint32_t cmd, global_sets, local_sets;
    bool active, pending_pipe, saw_call;
} diff;

static void diff_require(bool ok, const char *why)
{
    if (!ok) {
        fprintf(stderr, "NVN_DIFF_TRACE: %s (command %u, batch call %llu)\n", why, diff.cmd,
                (unsigned long long)diff.calls);
        rl_check_fail("nvn", why);
    }
}

static void diff_close(void)
{
    diff_require(!diff.active, "unfinished batch");
    diff_require(diff.saw_call, "no recorder calls");
    diff_require(fclose(diff.file) == 0, "close failed");
    for (size_t i = 0; i < sizeof diff.names / sizeof *diff.names; i++) {
        while (diff.names[i]) {
            diff_name *entry = diff.names[i];
            diff.names[i] = entry->next;
            free(entry);
        }
    }
    free(diff.out);
}

static bool diff_open(void)
{
    if (diff.file)
        return true;
    const char *path = getenv("NVN_DIFF_TRACE");
    if (!path)
        return false;
    diff.file = fopen(path, "wb");
    diff.out = malloc(RECORD_MAX);
    diff_require(diff.file && diff.out && atexit(diff_close) == 0, "cannot initialize trace");
    return true;
}

static void diff_write(const void *p, size_t n)
{
    diff_require(fwrite(p, 1, n, diff.file) == n, "write failed");
}

void nvn_diff_stream(uint32_t index)
{
    if (!diff_open())
        return;
    diff_require(!diff.active, "stream marker inside a batch");
    static const char magic[] = "NVN_DIFF_STREAM!";
    _Static_assert(sizeof magic == 17, "stream marker size");
    diff_write(magic, sizeof magic - 1);
    diff_write(&index, sizeof index);
    diff_require(fflush(diff.file) == 0, "marker flush failed");
}

/* Called after vkEndCommandBuffer drained the consumer and queue handoff
 * succeeded. Distinguish real submits (including chunk submits) from drains. */
void nvn_diff_submit(uint64_t seq, bool chunk)
{
    if (!diff.file)
        return;
    diff_require(!diff.active, "submit inside a batch");
    uint32_t h[] = { UINT32_MAX - 3u, 12, (uint32_t)seq, (uint32_t)(seq >> 32), chunk };
    diff_write(h, sizeof h);
}

/* nvn_pool_spans enumerates by host GPU address, which varies even across
 * serial runs. Order this snapshot only by its guest keys; preserve duplicate
 * spans, every page flag and byte, and the order of successive snapshots. */
static int diff_span_order(const void *lhs, const void *rhs)
{
    const nvn_span *a = lhs, *b = rhs;
    if (a->memory != b->memory)
        return a->memory < b->memory ? -1 : 1;
    return (a->size > b->size) - (a->size < b->size);
}

/* At fixture waits compare complete imported pool spans, including all
 * texture readbacks. The generated tests use their smaller explicit ABI. */
void nvn_diff_readback(const uint8_t *mem)
{
    uint32_t count;
    nvn_pool_spans(NULL, 0, &count);
    if (!count)
        return;
    nvn_span *spans = calloc(count, sizeof *spans);
    diff_require(spans != NULL, "pool list");
    uint32_t n;
    nvn_pool_spans(spans, count, &n);
    diff_require(n == count, "pool list changed during fixture readback");
    qsort(spans, n, sizeof *spans, diff_span_order);
    FILE *file = fopen(getenv("NVN_FIXTURE_MEMORY"), "ab");
    diff_require(file && fwrite(&n, sizeof n, 1, file) == 1, "open readback");
    for (uint32_t i = 0; i < n; i++) {
        uint64_t where[] = { spans[i].memory, spans[i].size };
        diff_require(fwrite(where, sizeof where, 1, file) == 1, "guest span");
        /* The mirror tests can revoke pages before landing. Record the
         * holes as well as the bytes, without faulting pages back in. */
        uint64_t hp = NVN_VM_HOST_PAGE;
        for (uint64_t at = where[0], end = at + where[1]; at < end;) {
            uint64_t next = (at / hp + 1) * hp;
            if (next > end)
                next = end;
            int readable = (nvn_vm_host_prot(at) & 1) != 0; /* PROT_READ */
            diff_require(fputc(readable, file) != EOF, "page state");
            if (readable)
                diff_require(fwrite(mem + at, 1, next - at, file) == next - at, "guest memory");
            at = next;
        }
    }
    free(spans);
    diff_require(!fclose(file), "close readback");
}

static void diff_finish(uint32_t cmd)
{
    uint32_t header[] = { cmd, (uint32_t)diff.used };
    diff_write(header, sizeof header);
    diff_write(diff.out, diff.used);
    diff.used = 0;
}

static void diff_put(const void *p, size_t n)
{
    diff_require(n <= RECORD_MAX - diff.used, "oversized normalized record");
    memcpy(diff.out + diff.used, p, n);
    diff.used += n;
}

/* The recorder aligns arrays, not their elements. Do not emit the gaps or struct padding. */
static const void *diff_take(size_t stride, uint64_t count)
{
    diff_require(count <= diff.left / stride, "short record");
    const void *p = diff.in;
    size_t n = A8(stride * (size_t)count);
    diff_require(n <= diff.left, "short aligned record");
    diff.in += n;
    diff.left -= n;
    return p;
}

static void diff_array(size_t stride, uint64_t count)
{
    const void *p = diff_take(stride, count);
    diff_put(p, stride * (size_t)count);
}

/* Keep names across batches. Explicit set allocations start a new lifetime even if a pool recycled a
 * handle. Destroyed views lose their name. Equal bit patterns of different object types never alias. */
static void diff_handle(enum diff_type type, uint64_t bits, bool fresh, bool retire)
{
    uint32_t value = 0;
    if (bits) {
        size_t bucket = (size_t)(((bits ^ (bits >> 32)) * UINT64_C(0x9e3779b97f4a7c15)) >> 52);
        diff_name *entry = diff.names[bucket];
        while (entry && (entry->bits != bits || entry->type != (uint32_t)type))
            entry = entry->next;
        if (!entry) {
            entry = calloc(1, sizeof *entry);
            diff_require(entry != NULL, "out of names");
            entry->bits = bits;
            entry->type = (uint32_t)type;
            entry->next = diff.names[bucket];
            diff.names[bucket] = entry;
        }
        if (!entry->serial || fresh) {
            entry->serial = ++diff.last[type];
            diff_require(entry->serial < (1u << 24), "handle id overflow");
        }
        value = ((uint32_t)type << 24) | entry->serial;
        if (retire)
            entry->serial = 0;
    }
    diff_put(&value, sizeof value);
}

#define D_HANDLE(type, x) diff_handle(D_##type, (uint64_t)(x), false, false)
#define D_PUT(x) diff_put(&(x), sizeof(x))
#define D_GET(T, count) ((const T *)diff_take(sizeof(T), (count)))
#define D_ARRAY(T, count) diff_array(sizeof(T), (count))

static void diff_begin(void)
{
    if (!diff_open())
        return;
    diff_require(!diff.active && R.check && R.ring_on && R.cb, "need an active check-mode recorder");
    /* Views and non-recorder descriptor sets can be freed by a slot reset
     * outside the recorder. Never mistake allocator address reuse for an alias
     * across batches. Within a batch they remain live until retirement. */
    for (size_t i = 0; i < sizeof diff.names / sizeof *diff.names; i++)
        for (diff_name *e = diff.names[i]; e; e = e->next)
            if (e->type == D_VIEW || e->type == D_SET)
                e->serial = 0;
    diff.active = true;
    diff.calls = 0;
    diff.global_sets = diff.local_sets = 0;
    diff.base = R.st.calls;
    D_HANDLE(COMMAND, R.cb);
    diff_finish(UINT32_MAX);
}

static void diff_end(void)
{
    if (!diff.file)
        return;
    diff_require(diff.active && !diff.pending_pipe, "incomplete batch");
    diff_require(!R.st.direct && !R.st.others, "unrecorded command");
    diff_require(diff.global_sets == V.next, "missing descriptor allocations");
    diff_require(R.check && R.h_enc == R.h_run && R.n_enc == R.n_run && diff.calls == R.n_run &&
                     diff.calls == R.st.calls - diff.base, "recorder check failed");
    diff_require(!__atomic_load_n(&V.failed, __ATOMIC_ACQUIRE) && !nvn_rec_pipe_failed(), "recorder failure");
    D_PUT(diff.calls);
    diff_finish(UINT32_MAX - 1u);
    diff_require(fflush(diff.file) == 0, "batch flush failed");
    diff.active = false;
}

static void diff_pipe(VkPipeline pl, bool bind)
{
    if (!diff.file)
        return;
    diff_require(diff.active && diff.pending_pipe && pl, "unexpected pipeline result");
    D_HANDLE(PIPELINE, pl);
    D_PUT(bind);
    diff_finish(UINT32_MAX - 2u);
    diff.pending_pipe = false;
}

static void diff_buffer_info(const VkDescriptorBufferInfo *info)
{
    D_HANDLE(BUFFER, info->buffer);
    D_PUT(info->offset);
    D_PUT(info->range);
}

static void diff_writes(uint32_t count)
{
    diff_require(count <= NVN_DRAW_WRITES, "invalid compact write count");
    D_PUT(count);
    const nvn_buffer_write *w = D_GET(nvn_buffer_write, count);
    for (uint32_t i = 0; i < count; i++) {
        diff_require(w[i].set < 2, "invalid compact set index");
        D_PUT(w[i].set);
        D_PUT(w[i].binding);
        D_PUT(w[i].element);
        D_PUT(w[i].storage);
        diff_buffer_info(&w[i].info);
    }
}

static void diff_sets(void)
{
    const A_sets *a = D_GET(A_sets, 1);
    diff_require(a->local == (uint32_t)(rec_seg != NULL) && a->slot < NVN_SLOTS, "bad allocation scope");
    uint32_t cap = rec_seg ? rec_seg->nsets : VSET_CAP;
    diff_require(cap >= 2 && a->id <= cap - 2, "bad allocation index");
    /* New segments restart numbering. Track allocated prefixes, not the replay thread's V.next,
     * which can be ahead of the consumer. Never resolve a stale entry from a previous batch. */
    uint32_t *next = rec_seg ? &diff.local_sets : &diff.global_sets;
    if (rec_seg && !a->id)
        *next = 0;
    diff_require(a->id == *next, "out-of-order descriptor allocation");
    *next += 2;
    const VkDescriptorSet *sets = (rec_seg ? rec_seg->map : V.map) + a->id;
    diff_require(sets[0] && sets[1] && sets[0] != sets[1], "invalid allocated sets");
    D_HANDLE(DEVICE, g.dev);
    D_PUT(a->slot);
    uint32_t pool = V.pools[a->slot].cur;
    diff_require(pool < V.pools[a->slot].n, "invalid descriptor pool");
    D_HANDLE(POOL, V.pools[a->slot].p[pool]);
    for (unsigned i = 0; i < 2; i++) {
        D_HANDLE(SET_LAYOUT, a->layouts[i]);
        diff_handle(D_SET, vset_bits(sets[i]), true, false);
    }
    diff_writes(a->n);
}

static void diff_update(bool buffers)
{
    D_PUT(buffers); /* x_update and x_buffers have the same command id, different schemas. */
    if (buffers) {
        const A_buffers *a = D_GET(A_buffers, 1);
        D_HANDLE(DEVICE, a->dev);
        D_HANDLE(SET, a->sets[0]);
        D_HANDLE(SET, a->sets[1]);
        diff_writes(a->n);
        return;
    }
    const A_update *a = D_GET(A_update, 1);
    D_HANDLE(DEVICE, a->dev);
    D_PUT(a->n);
    const VkWriteDescriptorSet *w = D_GET(VkWriteDescriptorSet, a->n);
    for (uint32_t i = 0; i < a->n; i++, w++) {
        diff_require(!w->pNext && !w->pImageInfo && !w->pBufferInfo && !w->pTexelBufferView, "descriptor pointers");
        D_PUT(w->sType);
        D_HANDLE(SET, w->dstSet);
        D_PUT(w->dstBinding);
        D_PUT(w->dstArrayElement);
        D_PUT(w->descriptorType);
        D_PUT(w->descriptorCount);
        int kind = write_kind(w->descriptorType);
        diff_require(kind >= 1 && kind <= 3, "unknown descriptor type");
        const void *info = diff_take(info_size(kind), w->descriptorCount);
        for (uint32_t j = 0; j < w->descriptorCount; j++) {
            if (kind == 1) {
                const VkDescriptorImageInfo *im = (const VkDescriptorImageInfo *)info + j;
                D_HANDLE(SAMPLER, im->sampler);
                D_HANDLE(VIEW, im->imageView);
                D_PUT(im->imageLayout);
            } else if (kind == 2) {
                diff_buffer_info((const VkDescriptorBufferInfo *)info + j);
            } else {
                D_HANDLE(TEXEL, ((const VkBufferView *)info)[j]);
            }
        }
    }
}

static void diff_barriers(const A_vkCmdPipelineBarrier *a)
{
    D_PUT(a->src);
    D_PUT(a->dst);
    D_PUT(a->dep);
    D_PUT(a->nm);
    D_PUT(a->nb);
    D_PUT(a->ni);
    const VkMemoryBarrier *m = D_GET(VkMemoryBarrier, a->nm);
    const VkBufferMemoryBarrier *b = D_GET(VkBufferMemoryBarrier, a->nb);
    const VkImageMemoryBarrier *im = D_GET(VkImageMemoryBarrier, a->ni);
    for (uint32_t i = 0; i < a->nm; i++, m++) {
        diff_require(!m->pNext, "memory barrier chain");
        D_PUT(m->sType);
        D_PUT(m->srcAccessMask);
        D_PUT(m->dstAccessMask);
    }
    for (uint32_t i = 0; i < a->nb; i++, b++) {
        diff_require(!b->pNext, "buffer barrier chain");
        D_PUT(b->sType);
        D_PUT(b->srcAccessMask);
        D_PUT(b->dstAccessMask);
        D_PUT(b->srcQueueFamilyIndex);
        D_PUT(b->dstQueueFamilyIndex);
        D_HANDLE(BUFFER, b->buffer);
        D_PUT(b->offset);
        D_PUT(b->size);
    }
    for (uint32_t i = 0; i < a->ni; i++, im++) {
        diff_require(!im->pNext, "image barrier chain");
        D_PUT(im->sType);
        D_PUT(im->srcAccessMask);
        D_PUT(im->dstAccessMask);
        D_PUT(im->oldLayout);
        D_PUT(im->newLayout);
        D_PUT(im->srcQueueFamilyIndex);
        D_PUT(im->dstQueueFamilyIndex);
        D_HANDLE(IMAGE, im->image);
        D_PUT(im->subresourceRange);
    }
}

static void diff_rendering(const A_vkCmdBeginRendering *a)
{
    const VkRenderingInfo *ri = &a->ri;
    diff_require(!ri->pNext && !ri->pColorAttachments && !ri->pDepthAttachment && !ri->pStencilAttachment,
                 "rendering pointers");
    D_PUT(ri->sType);
    D_PUT(ri->flags);
    D_PUT(ri->renderArea);
    D_PUT(ri->layerCount);
    D_PUT(ri->viewMask);
    D_PUT(ri->colorAttachmentCount);
    D_PUT(a->depth);
    D_PUT(a->stencil);
    uint64_t n = (uint64_t)ri->colorAttachmentCount + a->depth + a->stencil;
    const VkRenderingAttachmentInfo *v = D_GET(VkRenderingAttachmentInfo, n);
    for (uint64_t i = 0; i < n; i++, v++) {
        diff_require(!v->pNext, "attachment chain");
        D_PUT(v->sType);
        D_HANDLE(VIEW, v->imageView);
        D_PUT(v->imageLayout);
        D_PUT(v->resolveMode);
        D_HANDLE(VIEW, v->resolveImageView);
        D_PUT(v->resolveImageLayout);
        D_PUT(v->loadOp);
        D_PUT(v->storeOp);
        D_PUT(v->clearValue);
    }
}

static void diff_bind_sets(const A_vkCmdBindDescriptorSets *a)
{
    D_PUT(a->at);
    D_HANDLE(LAYOUT, a->layout);
    D_PUT(a->first);
    D_PUT(a->n);
    D_PUT(a->nd);
    const VkDescriptorSet *sets = D_GET(VkDescriptorSet, a->n);
    for (uint32_t i = 0; i < a->n; i++) {
        uint64_t bits = vset_bits(sets[i]);
        if ((bits & UINT64_C(0xffff000000000000)) == VSET_TAG) {
            bool local = (bits & VSET_LOCAL) != 0;
            uint64_t index = bits & ~(VSET_TAG | VSET_LOCAL);
            diff_require(a->n <= 16 && (local ? rec_seg && index < rec_seg->nsets && index < diff.local_sets
                                             : index < diff.global_sets),
                         "unresolvable virtual set");
            diff_require(vset_bits(vset_real(sets[i])) != 0, "missing virtual set");
        }
        D_HANDLE(SET, vset_real(sets[i]));
    }
    D_ARRAY(uint32_t, a->nd);
}

static void diff_buffers(uint32_t count)
{
    const VkBuffer *bufs = D_GET(VkBuffer, count);
    for (uint32_t i = 0; i < count; i++)
        D_HANDLE(BUFFER, bufs[i]);
}

/* Only named fields become handles. In particular a scalar, push constant, marker or inline update
 * that happens to equal a host handle is still data. All supported command records start with cb. */
#define D_CB(T)                                         \
    const T *a = D_GET(T, 1);                            \
    diff_require(a->cb == R.cb, "wrong command buffer"); \
    D_HANDLE(COMMAND, a->cb)
#define D_CASE(name, ...)           \
    case VKG_##name: {              \
        D_CB(A_##name);             \
        __VA_ARGS__;                \
        break;                      \
    }
#define D_ONE(name) D_CASE(name, D_PUT(a->a1))
#define D_TWO(name) D_CASE(name, D_PUT(a->a1); D_PUT(a->a2))
#define D_THREE(name) D_CASE(name, D_PUT(a->a1); D_PUT(a->a2); D_PUT(a->a3))
#define D_FOUR(name) D_CASE(name, D_PUT(a->a1); D_PUT(a->a2); D_PUT(a->a3); D_PUT(a->a4))
#define D_FIVE(name) D_CASE(name, D_PUT(a->a1); D_PUT(a->a2); D_PUT(a->a3); D_PUT(a->a4); D_PUT(a->a5))
#define D_BUFFER_FOUR(name) D_CASE(name, D_HANDLE(BUFFER, a->a1); D_PUT(a->a2); D_PUT(a->a3); D_PUT(a->a4))

static void diff_record(uint32_t id, const void *p, size_t n, bool buffers)
{
    if (!diff.file)
        return;
    diff.cmd = id;
    diff_require(diff.active && !diff.pending_pipe && p && n && n <= RECORD_MAX, "bad replay record");
    diff_require(!buffers || id == VKG_vkUpdateDescriptorSets, "unexpected compact payload");
    diff.in = p;
    diff.left = n;
    switch (id) {
    D_FOUR(vkCmdDraw)
    D_FIVE(vkCmdDrawIndexed)
    D_BUFFER_FOUR(vkCmdDrawIndirect)
    D_BUFFER_FOUR(vkCmdDrawIndexedIndirect)
    D_CASE(vkCmdDrawIndirectCount, D_HANDLE(BUFFER, a->a1); D_PUT(a->a2); D_HANDLE(BUFFER, a->a3);
           D_PUT(a->a4); D_PUT(a->a5); D_PUT(a->a6))
    D_CASE(vkCmdDrawIndexedIndirectCount, D_HANDLE(BUFFER, a->a1); D_PUT(a->a2); D_HANDLE(BUFFER, a->a3);
           D_PUT(a->a4); D_PUT(a->a5); D_PUT(a->a6))
    D_THREE(vkCmdDispatch)
    D_CASE(vkCmdDispatchIndirect, D_HANDLE(BUFFER, a->a1); D_PUT(a->a2))
    D_CASE(vkCmdBindIndexBuffer, D_HANDLE(BUFFER, a->a1); D_PUT(a->a2); D_PUT(a->a3))
    D_BUFFER_FOUR(vkCmdFillBuffer)
    D_CASE(vkCmdEndRendering, (void)a)
    D_CASE(vkCmdWriteTimestamp, D_PUT(a->a1); D_HANDLE(QUERY, a->a2); D_PUT(a->a3))
    D_CASE(vkCmdBeginQuery, D_HANDLE(QUERY, a->a1); D_PUT(a->a2); D_PUT(a->a3))
    D_CASE(vkCmdEndQuery, D_HANDLE(QUERY, a->a1); D_PUT(a->a2))
    D_CASE(vkCmdResetQueryPool, D_HANDLE(QUERY, a->a1); D_PUT(a->a2); D_PUT(a->a3))
    D_CASE(vkCmdCopyQueryPoolResults, D_HANDLE(QUERY, a->a1); D_PUT(a->a2); D_PUT(a->a3);
           D_HANDLE(BUFFER, a->a4); D_PUT(a->a5); D_PUT(a->a6); D_PUT(a->a7))
    D_TWO(vkCmdSetStencilWriteMask)
    D_TWO(vkCmdSetStencilReference)
    D_TWO(vkCmdSetStencilCompareMask)
    D_FIVE(vkCmdSetStencilOp)
    D_ONE(vkCmdSetStencilTestEnable)
    D_ONE(vkCmdSetRasterizerDiscardEnable)
    D_ONE(vkCmdSetLineWidth)
    D_ONE(vkCmdSetFrontFace)
    D_ONE(vkCmdSetDepthWriteEnable)
    D_ONE(vkCmdSetDepthTestEnable)
    D_ONE(vkCmdSetDepthCompareOp)
    D_TWO(vkCmdSetDepthBounds)
    D_ONE(vkCmdSetDepthBiasEnable)
    D_THREE(vkCmdSetDepthBias)
    D_ONE(vkCmdSetCullMode)
    D_ONE(vkCmdSetAlphaToCoverageEnableEXT)
    D_ONE(vkCmdSetDepthClampEnableEXT)
    D_CASE(vkCmdBindPipeline, D_PUT(a->at); D_HANDLE(PIPELINE, a->p))
    D_CASE(vkCmdSetBlendConstants, D_PUT(a->c))
    case VKG_vkCmdPushConstants: {
        D_CB(A_vkCmdPushConstants);
        D_HANDLE(LAYOUT, a->layout);
        D_PUT(a->stages);
        D_PUT(a->off);
        D_PUT(a->size);
        /* The fixture's fixed_push and untile params contain device addresses,
         * not data. Only normalize their typed address fields. */
        const uint8_t *bytes = D_GET(uint8_t, a->size);
        if (!a->off && a->size == 80) {
            diff_put(bytes, 16);
            for (unsigned j = 16; j < 72; j += 8) {
                uint64_t value;
                memcpy(&value, bytes + j, sizeof value);
                if (j == 48)
                    D_PUT(value);
                else
                    D_HANDLE(ADDRESS, value);
            }
            diff_put(bytes + 72, 8);
        } else if (!a->off && a->stages == VK_SHADER_STAGE_COMPUTE_BIT && a->size == 24) {
            /* cond_compute: predicate address followed by the comparison literal. */
            uint64_t predicate;
            memcpy(&predicate, bytes, 8);
            D_HANDLE(ADDRESS, predicate);
            diff_put(bytes + 8, 16);
        } else if (!a->off && a->stages == VK_SHADER_STAGE_COMPUTE_BIT && a->size == 56) {
            uint64_t src, dst;
            memcpy(&src, bytes, 8);
            memcpy(&dst, bytes + 48, 8);
            D_HANDLE(ADDRESS, src);
            diff_put(bytes + 8, 40);
            D_HANDLE(ADDRESS, dst);
        } else {
            diff_put(bytes, a->size);
        }
        break;
    }
    D_CASE(vkCmdPipelineBarrier, diff_barriers(a))
    D_CASE(vkCmdBindDescriptorSets, diff_bind_sets(a))
    D_CASE(vkCmdBindVertexBuffers, D_PUT(a->first); D_PUT(a->n); diff_buffers(a->n); D_ARRAY(VkDeviceSize, a->n))
    case VKG_vkCmdSetViewport:
    case VKG_vkCmdSetScissor:
    case VKG_vkCmdSetViewportWithCount:
    case VKG_vkCmdSetScissorWithCount: {
        D_CB(A_viewports);
        D_PUT(a->first);
        D_PUT(a->n);
        if (id == VKG_vkCmdSetViewport || id == VKG_vkCmdSetViewportWithCount)
            D_ARRAY(VkViewport, a->n);
        else
            D_ARRAY(VkRect2D, a->n);
        break;
    }
    D_CASE(vkCmdCopyBuffer, D_HANDLE(BUFFER, a->src); D_HANDLE(BUFFER, a->dst); D_PUT(a->n);
           D_ARRAY(VkBufferCopy, a->n))
    case VKG_vkCmdCopyImageToBuffer:
    case VKG_vkCmdCopyBufferToImage: {
        D_CB(A_bufimg);
        D_HANDLE(IMAGE, a->img);
        D_HANDLE(BUFFER, a->buf);
        D_PUT(a->layout);
        D_PUT(a->n);
        D_ARRAY(VkBufferImageCopy, a->n);
        break;
    }
    case VKG_vkCmdCopyImage:
    case VKG_vkCmdBlitImage: {
        D_CB(A_imgimg);
        D_HANDLE(IMAGE, a->src);
        D_HANDLE(IMAGE, a->dst);
        D_PUT(a->sl);
        D_PUT(a->dl);
        D_PUT(a->n);
        if (id == VKG_vkCmdCopyImage) {
            D_ARRAY(VkImageCopy, a->n);
        } else {
            D_PUT(a->filter);
            D_ARRAY(VkImageBlit, a->n);
        }
        break;
    }
    D_CASE(vkCmdUpdateBuffer, D_HANDLE(BUFFER, a->buf); D_PUT(a->off); D_PUT(a->size); D_ARRAY(uint8_t, a->size))
    case VKG_vkCmdClearColorImage:
    case VKG_vkCmdClearDepthStencilImage: {
        D_CB(A_clearimg);
        D_HANDLE(IMAGE, a->img);
        D_PUT(a->layout);
        D_PUT(a->n);
        diff_put(a->value, id == VKG_vkCmdClearColorImage ? sizeof(VkClearColorValue) : sizeof(VkClearDepthStencilValue));
        D_ARRAY(VkImageSubresourceRange, a->n);
        break;
    }
    D_CASE(vkCmdClearAttachments, D_PUT(a->na); D_PUT(a->nr); D_ARRAY(VkClearAttachment, a->na);
           D_ARRAY(VkClearRect, a->nr))
    D_CASE(vkCmdBeginRendering, diff_rendering(a))
    case VKG_vkUpdateDescriptorSets:
        diff_update(buffers);
        break;
    case VKG_vkAllocateDescriptorSets:
        diff_sets();
        break;
    case VKG_vkDestroyImageView: {
        const A_destroy_view *a = D_GET(A_destroy_view, 1);
        D_HANDLE(DEVICE, a->dev);
        diff_handle(D_VIEW, (uint64_t)a->view, false, true);
        break;
    }
    case VKG_vkCreateGraphicsPipelines: {
        D_CB(A_pipe_packed);
        D_PUT(a->has);
        D_PUT(a->keys);
        D_PUT(a->len);
        /* Unlike put(), this encoder leaves the flexible array unaligned at the end of the record. */
        diff_require(a->len == diff.left && a->len <= sizeof(nvn_pipe_key), "bad packed pipeline");
        diff_put(a->pk, a->len);
        diff.left = 0;
        diff.pending_pipe = true;
        break;
    }
    case X_BEGIN_COND: {
        D_CB(A_begin_cond);
        diff_require(!a->ci.pNext, "conditional rendering chain");
        D_PUT(a->ci.sType);
        D_HANDLE(BUFFER, a->ci.buffer);
        D_PUT(a->ci.offset);
        D_PUT(a->ci.flags);
        break;
    }
    case X_END_COND: {
        D_CB(A_cb);
        break;
    }
    case X_MESH: {
        D_CB(A_mesh);
        D_PUT(a->x);
        D_PUT(a->y);
        D_PUT(a->z);
        break;
    }
    case X_MESH_IND:
    case X_MESH_IND_COUNT: {
        D_CB(A_mesh_ind);
        D_HANDLE(BUFFER, a->buf);
        D_PUT(a->off);
        if (id == X_MESH_IND_COUNT) {
            D_HANDLE(BUFFER, a->buf2);
            D_PUT(a->off2);
        }
        D_PUT(a->max);
        D_PUT(a->stride);
        break;
    }
    case X_SRI: {
        D_CB(A_sri);
        D_HANDLE(VIEW, a->view);
        D_PUT(a->layout);
        break;
    }
    case X_PALETTE: {
        D_CB(A_palette);
        D_PUT(a->first);
        D_PUT(a->n);
        const uint32_t *counts = D_GET(uint32_t, a->n);
        for (uint32_t i = 0; i < a->n; i++) {
            D_PUT(counts[i]);
            D_ARRAY(uint32_t, counts[i]);
        }
        break;
    }
    case X_BIND_XFB:
    case X_BEGIN_XFB:
    case X_END_XFB: {
        D_CB(A_xfb);
        D_PUT(a->first);
        D_PUT(a->n);
        D_PUT(a->has);
        if (a->has[0])
            diff_buffers(a->n);
        if (a->has[1])
            D_ARRAY(VkDeviceSize, a->n);
        if (a->has[2])
            D_ARRAY(VkDeviceSize, a->n);
        break;
    }
    case X_MARKER: {
        D_CB(A_marker);
        D_HANDLE(BUFFER, a->buf);
        D_PUT(a->off);
        D_PUT(a->stage);
        D_PUT(a->value);
        break;
    }
    case X_CHECKPOINT: {
        D_CB(A_checkpoint);
        D_PUT(a->marker); /* nvn_crumb: literal number carried in the pointer */
        break;
    }
    default:
        diff_require(false, "unknown command");
    }
    diff_require(!diff.left, "trailing command bytes");
    diff_finish(id);
    diff.calls++;
    diff.saw_call = true;
}

#undef D_CB
#undef D_CASE
#undef D_ONE
#undef D_TWO
#undef D_THREE
#undef D_FOUR
#undef D_FIVE
#undef D_BUFFER_FOUR
#undef D_HANDLE
#undef D_PUT
#undef D_GET
#undef D_ARRAY
#endif
