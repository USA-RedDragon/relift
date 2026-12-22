/* Included after the indirect pixel fixture in test_nvn_state.c. Run each mode in a
 * fresh process: the queue, recorder and shader caches are deliberately process-wide.
 * The driver compares the raw outputs, not a hash, and minimizes a failing stream
 * by deleting commands with NVN_RANDOM_MASK. The fixed setup and readback remain
 * valid even when every bit is cleared. */
extern void nvn_diff_stream(uint32_t index);

/* Extend indirect_table's two sorted entries with a compute shader. The descriptor
 * for the base at c[0]+16 (storage slot zero) starts at the imported pool's base.
 * SPIR-V 1.0, equivalent to:
 *   layout(local_size_x=1) in;
 *   layout(set=1,binding=130) buffer Counter { uint value; } outbuf;
 *   void main() { atomicAdd(outbuf.value, 1u); }
 * One increment per group gives the dispatches an observable, deterministic result. */
static void random_table(const char *dir, uint64_t code, bool capture)
{
    static const uint32_t cs[] = {
        0x07230203, 0x00010000, 0, 14, 0,
        0x20011, 1,                              /* Shader */
        0x3000e, 0, 1,                           /* Logical GLSL450 */
        0x5000f, 5, 10, 0x6e69616d, 0,           /* GLCompute main */
        0x60010, 10, 17, 1, 1, 1,                /* LocalSize */
        0x50048, 4, 0, 35, 0,                    /* member 0 at Offset 0 */
        0x30047, 4, 3,                           /* BufferBlock */
        0x40047, 6, 34, 1,                       /* DescriptorSet */
        0x40047, 6, 33, NVN_COMPUTE_BASE_BINDING + 2,
        0x20013, 1, 0x30021, 2, 1,               /* void, void() */
        0x40015, 3, 32, 0, 0x3001e, 4, 3,        /* uint, Counter */
        0x40020, 5, 2, 4, 0x4003b, 5, 6, 2,      /* Uniform Counter *outbuf */
        0x4002b, 3, 7, 0, 0x4002b, 3, 8, 1,      /* zero, one */
        0x40020, 9, 2, 3,                        /* Uniform uint * */
        0x50036, 1, 10, 0, 2, 0x200f8, 11,
        0x50041, 9, 12, 6, 7,                    /* &outbuf.value */
        0x700ea, 3, 13, 12, 8, 7, 8,             /* AtomicIAdd Device Relaxed 1 */
        0x100fd, 0x10038
    };
    indirect_table(dir, code);
    /* No SPH identifies compute. Reuse the fixture's terminating instruction. */
    memcpy(t_mem() + code + 512, t_mem() + code + 128, 16);
    char key[65];
    uint64_t len;
    CHECK(nvn_shader_key(t_mem(), code + 512, key, &len));
    CHECK_EQ(nvn_shader_stage(t_mem(), code + 512), NVN_STAGE_COMPUTE);
    uint8_t digest[32];
    for (unsigned j = 0; j < sizeof digest; j++) {
        unsigned byte;
        CHECK_EQ(sscanf(key + 2 * j, "%2x", &byte), 1);
        digest[j] = (uint8_t)byte;
    }
    char vertex[65];
    CHECK(nvn_shader_key(t_mem(), code, vertex, &len));
    uint8_t vs_key[32];
    for (unsigned j = 0; j < sizeof vs_key; j++) {
        unsigned byte;
        CHECK_EQ(sscanf(vertex + 2 * j, "%2x", &byte), 1);
        vs_key[j] = (uint8_t)byte;
    }
    for (unsigned iface = 0; iface < 2; iface++) {
        char path[560];
        snprintf(path, sizeof path, "%s/table.%s", dir, iface ? "rlspi" : "rlspv");
        FILE *file = fopen(path, "rb");
        CHECK(file != NULL);
        uint8_t data[8192 + 40 + sizeof cs];
        size_t n = fread(data, 1, 8192, file);
        CHECK(feof(file) && !ferror(file));
        CHECK_EQ(fclose(file), 0);
        CHECK(n >= 92 && rl_ld32(data, 8) == 2);
        rl_st32(data, 8, 3);
        unsigned insert = 12;
        for (unsigned e = 12; e < 92; e += 40) {
            if (memcmp(data + e, digest, 32) < 0)
                insert += 40;
            if (!iface)
                rl_st32(data, e + 32, rl_ld32(data, e + 32) + 40);
        }
        memmove(data + insert + 40, data + insert, n - insert);
        n += 40;
        memcpy(data + insert, digest, sizeof digest);
        rl_st32(data, insert + 32, iface ? 0 : (uint32_t)n);
        rl_st32(data, insert + 36, iface ? 0 : sizeof cs / 4);
        if (!iface) {
            /* Entries and payloads must both be contiguous in key order. */
            uint32_t at = insert == 92 ? (uint32_t)n : rl_ld32(data, insert + 40 + 32);
            CHECK(at <= n);
            memmove(data + at + sizeof cs, data + at, n - at);
            memcpy(data + at, cs, sizeof cs);
            rl_st32(data, insert + 32, at);
            for (unsigned e = insert + 40; e < 132; e += 40)
                rl_st32(data, e + 32, rl_ld32(data, e + 32) + sizeof cs);
            n += sizeof cs;
        }
        if (capture) {
            unsigned e = 12;
            while (e < 132 && memcmp(data + e, vs_key, 32))
                e += 40;
            CHECK(e < 132);
            if (iface) {
                CHECK_EQ(n, 132);
                rl_st32(data, e + 36, 1);
                for (unsigned next = e + 40; next < 132; next += 40)
                    rl_st32(data, next + 32, 1);
                memcpy(data + n, (uint32_t[]){ NVN_IFACE_XFB, 0, 16, 0 }, 16);
                n += 16;
            } else {
                /* glslc -O delta for indirect_table's vertex shader with
                 * out gl_PerVertex { layout(xfb_offset=0) vec4 gl_Position;
                 *     float gl_PointSize; float gl_ClipDistance[]; float gl_CullDistance[]; };
                 * Insert backwards so the original word positions stay valid. */
                static const struct {
                    unsigned word, count;
                    uint32_t words[8];
                } edits[] = {
                    { 46, 8, { 0x40047, 13, 36, 0, 0x40047, 13, 37, 16 } }, /* XfbBuffer, XfbStride */
                    { 31, 5, { 0x50048, 11, 0, 35, 0 } },                   /* Offset */
                    { 23, 3, { 0x30010, 4, 11 } },                          /* Xfb */
                    { 7, 2, { 0x20011, 53 } },                              /* TransformFeedback */
                };
                for (unsigned j = 0; j < sizeof edits / sizeof edits[0]; j++) {
                    unsigned at = rl_ld32(data, e + 32) + 4 * edits[j].word, size = 4 * edits[j].count;
                    CHECK(at < n && n + size <= sizeof data);
                    memmove(data + at + size, data + at, n - at);
                    memcpy(data + at, edits[j].words, size);
                    rl_st32(data, e + 36, rl_ld32(data, e + 36) + edits[j].count);
                    for (unsigned next = e + 40; next < 132; next += 40)
                        rl_st32(data, next + 32, rl_ld32(data, next + 32) + size);
                    n += size;
                }
            }
        }
        file = fopen(path, "wb");
        CHECK(file != NULL);
        CHECK_EQ(fwrite(data, 1, n, file), n);
        CHECK_EQ(fclose(file), 0);
    }
}

/* Counter-based generation: deleting command i cannot change command i+1 or
 * any later stream. FIRST can also reproduce an index without warming a prefix. */
static uint32_t random_word(uint32_t x)
{
    x = (x ^ (x >> 16)) * 0x7feb352du;
    x = (x ^ (x >> 15)) * 0x846ca68bu;
    return x ^ (x >> 16);
}

static bool random_option(const char *name, uint32_t fallback, uint32_t *out)
{
    const char *s = getenv(name);
    *out = fallback;
    if (!s)
        return true;
    char *end;
    unsigned long long value = strtoull(s, &end, 0);
    if (!*s || *end || value > UINT32_MAX)
        return false;
    *out = (uint32_t)value;
    return true;
}

TEST(nvn_random_streams)
{
    const char *path = getenv("NVN_RANDOM_OUT");
    if (!T_PREREQUISITE("NVN_RANDOM_OUT is unset", path != NULL))
        return;
    uint32_t seed, first, count, worker, mask, dump, scenario, completion;
    CHECK(random_option("NVN_RANDOM_COMPLETION_AT", UINT32_MAX, &completion));
    enum { MIXED, PREDICATE, INDEXED_COUNT, SHARED_QUEUES, FEEDBACK, POOLS, UNIFORM, NESTED, EVENTS };
    CHECK(random_option("NVN_RANDOM_SCENARIO", MIXED, &scenario) && scenario <= EVENTS);
    CHECK(random_option("NVN_RANDOM_SEED", 0x4e564e31u, &seed));
    CHECK(random_option("NVN_RANDOM_FIRST", 0, &first));
    CHECK(random_option("NVN_RANDOM_COUNT", 10000, &count) && count && count - 1 <= UINT32_MAX - first);
    CHECK(random_option("NVN_RANDOM_WORKER", 0, &worker) && worker <= 1);
    CHECK(random_option("NVN_RANDOM_MASK", 0xffff, &mask) && mask <= 0xffff);
    CHECK(random_option("NVN_RANDOM_DUMP", 0, &dump));
    /* Only deterministic forced chunk requests, never a device-busy or wall-clock decision. */
    CHECK_EQ(setenv("RELIFT_NVN_CHUNK_MS", "0", 1), 0);
    RECORDING(c, heap, cb);
    char dir[512];
    const char *base = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/relift-random-XXXXXX", base && *base ? base : ".");
    CHECK(mkdtemp(dir) != NULL);
    CHECK_EQ(setenv("RELIFT_NVN_SHADERS", dir, 1), 0);
    CHECK_EQ(setenv("RELIFT_NVN_TABLES", dir, 1), 0);
    uint64_t mem = heap + 0x100000, pool = heap + 0x100;
    random_table(dir, mem + 0x6000, scenario == FEEDBACK);
    CHECK(nvn_pool_make(pool, mem, 0x10000, 0x18c));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu && gpu != mem);
    uint64_t graphics = heap + 0x4000, compute = heap + 0x4400, stages = heap + 0x5000, ctl = heap + 0x5800;
    memset(t_mem() + ctl, 0, 0x100);
    rl_st32(t_mem(), ctl, 0x98761234u);
    t_mem()[ctl + NVN_GLSLC_STAGE_BYTE] = NVN_STAGE_COMPUTE;
    for (unsigned i = 0; i < 3; i++) {
        rl_st64(t_mem(), stages + 16 * i, gpu + 0x6000 + 256 * i);
        rl_st64(t_mem(), stages + 16 * i + 8, i == 2 ? ctl : 0);
        rl_st32(t_mem(), ctl + 0x58 + 4 * i, 1);
    }
    t_mem()[ctl + 0xb2] = 1;    /* one storage buffer */
    t_mem()[ctl + 0xba] = 0x20; /* c[0]: 16 bytes of dimensions, 16 bytes of storage binding */
    for (unsigned i = 0; i < 2; i++) {
        uint64_t prog = i ? compute : graphics;
        CHECK_EQ(call(c, nvnh_nvnProgramInitialize, prog, heap, 0, 0), RET);
        CHECK_EQ(c->x[0], 1);
        CHECK_EQ(call(c, nvnh_nvnProgramSetShaders, prog, i ? 1 : 2, stages + 32 * i, 0), RET);
        CHECK_EQ(c->x[0], 1);
    }
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 16, .height = 8, .depth = 1, .levels = 1,
                       .swizzle = { 2, 3, 4, 5 }, .pool = pool, .offset = 0x8000 };
    CHECK(nvn_tex_layout(&d));
    uint64_t tex = heap + 0x3000, region = heap + 0x600, list = heap + 0x700, color = heap + 0x740;
    nvn_region rg = { 0, 0, 0, 16, 8, 1 };
    memcpy(t_mem() + region, &rg, sizeof rg);
    rl_st64(t_mem(), list, tex);
    CHECK(nvn_texture_record(tex, &d, NULL));
    uint64_t textures = heap + 0x7000, samplers = heap + 0x7200;
    if (scenario == POOLS) {
        for (unsigned i = 0; i < 2; i++) {
            CHECK_EQ(call(c, nvnh_nvnTexturePoolInitialize, textures + 256 * i, pool, 0x2000 + i * 0x1000, 64), RET);
            CHECK_EQ(c->x[0], 1);
            CHECK_EQ(call(c, nvnh_nvnSamplerPoolInitialize, samplers + 256 * i, pool, 0x4000 + i * 0x1000, 64), RET);
            CHECK_EQ(c->x[0], 1);
        }
    }
    FILE *out = fopen(path, "wb");
    CHECK(out != NULL);
    nvn_vk_test_prefix_only(getenv("NVN_RANDOM_PREFIX_ONLY") != NULL);
    nvn_vk_par_force((int)worker, 1);
    nvn_rec_test_mode(2, true);
    for (uint32_t k = 0; k < count; k++) {
        uint32_t index = first + k, key = random_word(seed + index * 0x9e3779b9u);
        uint32_t keep = k + 1 == count ? mask : 0xffff;
        bool verbose = dump && k + 1 == count;
        nvn_diff_stream(index);
        nvn_vk_chunk_force_due((key & 3) == 0);
        if (verbose)
            t_note("seed=%#x index=%u keep=%#x chunk=%d\n", seed, index, keep, (key & 3) == 0);
        if (k) {
            CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0, 0x4000), RET);
            CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
        }
        memset(t_mem() + color, 0, 16);
        rl_st32(t_mem(), color + 8, (uint32_t)bits((float)(key >> 24) / 255.0f));
        uint64_t child = 0, handles = heap + 0xc000;
        if (scenario == NESTED) {
            c->x[4] = c->x[5] = 0;
            CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderTargets, cb, 1, list, 0), RET);
            /* With a full clear the child can discard the pending attachment.
             * Without it sync_alias must publish stamps on the owner. Exercise
             * both outcomes here and after the event pair. */
            if (index & 8)
                CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, color, 15), RET);
            c->x[4] = 8;
            CHECK_EQ(call(c, nvnh_nvnCommandBufferSetScissor, cb, 8, 0, 8), RET);
            CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArrays, cb, 4, 6, 6), RET);
            CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArrays, cb, 4, 6, 6), RET);
            FINISHED(inner, c, cb);
            child = c->x[0];
            rl_st64(t_mem(), handles, child);
            CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0x8000, 0x4000), RET);
            CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
        }
        memset(t_mem() + mem, 0, 256);
        memset(t_mem() + mem + 0x1000, 0xcd, 512);
        memcpy(t_mem() + mem + 16, (uint32_t[]){ 3, 1, (key & 4) ? 6 : 0, 0 }, 16);
        CHECK_EQ(call(c, nvnh_nvnCommandBufferBindProgram, cb, graphics, 3, 0), RET);
        CHECK_EQ(call(c, nvnh_nvnCommandBufferBindProgram, cb, compute, 1u << NVN_STAGE_COMPUTE, 0), RET);
        c->x[4] = 4;
        CHECK_EQ(call(c, nvnh_nvnCommandBufferBindStorageBuffer, cb, NVN_STAGE_COMPUTE, 0, gpu), RET);
        /* Input assembly vertices: deterministic even when the rasterizer clips everything. */
        CHECK_EQ(call(c, nvnh_nvnCommandBufferResetCounter, cb, 2, 0, 0), RET);
        c->x[4] = c->x[5] = 0;
        CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderTargets, cb, 1, list, 0), RET);
        c->x[4] = 8;
        CHECK_EQ(call(c, nvnh_nvnCommandBufferSetViewport, cb, 0, 0, 16), RET);
        c->x[4] = 8;
        CHECK_EQ(call(c, nvnh_nvnCommandBufferSetScissor, cb, 0, 0, 16), RET);
        CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderEnable, cb, 1, 0, 0), RET);
        CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, color, 15), RET);
        uint32_t groups = 0, slots = 0, reports = 0;
        uint64_t queue = heap + 0x800;
        if (scenario) {
            CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArrays, cb, 4, 0, 3), RET);
            /* End the common draw's range before the scenario. On half the streams
             * a barrier keeps the prefix serial, so the single worker segment is
             * available regardless of how fast the recorder drains it. */
            if (index & 4)
                CHECK_EQ(call(c, nvnh_nvnCommandBufferBarrier, cb, 0, 0, 0), RET);
            if (scenario != NESTED && scenario != EVENTS) {
                c->x[4] = c->x[5] = 0;
                CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderTargets, cb, 1, list, 0), RET);
                if (scenario <= SHARED_QUEUES)
                    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, color, 15), RET);
            }
            if (scenario == PREDICATE || scenario == INDEXED_COUNT) {
                /* Alternate CPU and ordered GPU writes, and exercise both values on each. */
                uint32_t value = (index & 1) + (scenario == INDEXED_COUNT);
                if (index & 2)
                    rl_st32(t_mem(), mem + 32, value);
                else
                    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu + 32, 4, value), RET);
            }
            switch (scenario) {
            case PREDICATE:
                rl_st64(t_mem(), mem + 48, 1);
                CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderEnableConditional, cb, 0, gpu + 32, 0), RET);
                CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArrays, cb, 4, 6, 6), RET);
                CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderEnable, cb, 1, 0, 0), RET);
                break;
            case INDEXED_COUNT:
                for (unsigned j = 0; j < 12; ++j)
                    rl_st32(t_mem(), mem + 128 + 4 * j, j);
                memcpy(t_mem() + mem + 64, (uint32_t[]){ 6, 1, 0, 0, 0 }, 20);
                memcpy(t_mem() + mem + 96, (uint32_t[]){ 6, 1, 6, 0, 0 }, 20);
                c->x[4] = gpu + 64;
                c->x[5] = gpu + 32;
                c->x[6] = 2;
                c->x[7] = 32;
                CHECK_EQ(call(c, nvnh_nvnCommandBufferMultiDrawElementsIndirectCount, cb, 4, 2, gpu + 128), RET);
                c->x[4] = gpu + 96;
                CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawElementsIndirect, cb, 4, 2, gpu + 128), RET);
                break;
            case SHARED_QUEUES:
                queue += (index & 1) * 0x400;
                c->x[4] = 8;
                CHECK_EQ(call(c, nvnh_nvnCommandBufferSetScissor, cb, (index & 1) * 8, 0, 8), RET);
                CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArraysIndirect, cb, 4, gpu + 16, 0), RET);
                CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArrays, cb, 4, 6, 6), RET);
                break;
            case FEEDBACK:
                /* Capture the six right-hand vertices into the compared guest span. */
                memset(t_mem() + mem + 64, 0xcd, 20);
                CHECK_EQ(call(c, nvnh_nvnCommandBufferBindTransformFeedbackBuffer, cb, 0, gpu + 128, 96), RET);
                CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginTransformFeedback, cb, gpu + 64, 0, 0), RET);
                CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArrays, cb, 4, 6, 6), RET);
                if (key & 8) {
                    CHECK_EQ(call(c, nvnh_nvnCommandBufferPauseTransformFeedback, cb, gpu + 64, 0, 0), RET);
                    CHECK_EQ(call(c, nvnh_nvnCommandBufferResumeTransformFeedback, cb, gpu + 64, 0, 0), RET);
                }
                CHECK_EQ(call(c, nvnh_nvnCommandBufferEndTransformFeedback, cb, gpu + 64, 0, 0), RET);
                /* On alternating streams, first consume the pending count on
                 * the owner. The later range can then read it without a wait. */
                if (index & 8) {
                    c->x[4] = 1;
                    c->x[5] = 16;
                    CHECK_EQ(call(c, nvnh_nvnCommandBufferMultiDrawArraysIndirectCount, cb, 4, gpu + 16, gpu + 68), RET);
                }
                break;
            case POOLS:
                for (unsigned j = 0; j < 2; j++) {
                    uint64_t tex_pool = textures + 256 * ((key ^ j) & 1);
                    uint64_t smp_pool = samplers + 256 * (((key >> 1) ^ j) & 1);
                    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetTexturePool, cb, tex_pool, 0, 0), RET);
                    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetSamplerPool, cb, smp_pool, 0, 0), RET);
                    if (j) {
                        c->x[4] = c->x[5] = 0;
                        CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderTargets, cb, 1, list, 0), RET);
                        CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, color, 15), RET);
                    }
                    CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArrays, cb, 4, 6 * j, 6), RET);
                }
                break;
            case NESTED:
                CHECK_EQ(call(c, nvnh_nvnCommandBufferCallCommands, cb, 1, handles, 0), RET);
                break;
            case EVENTS:
                /* The signal supplies the following indirect draw's vertex count. */
                rl_st32(t_mem(), mem + 16, 0);
                record_event(c, cb, false, 3);
                record_event(c, cb, true, 3);
                break;
            case UNIFORM:
                /* A halfword cannot use vkCmdUpdateBuffer. Consume the CPU write
                 * as the following range's indirect vertex count. */
                rl_st32(t_mem(), mem + 32, (key & 8) ? 6 : 3);
                rl_st32(t_mem(), mem + 16, 0);
                update_uniform_buffer(c, cb, gpu, 16, mem + 32, 2);
                break;
            }
            if (scenario == FEEDBACK || scenario == POOLS || scenario == UNIFORM ||
                scenario == NESTED || scenario == EVENTS) {
                /* Cross an explicit range boundary
                 * and exercise the resulting state on the worker, not a random tail. */
                c->x[4] = c->x[5] = 0;
                CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderTargets, cb, 1, list, 0), RET);
                if (scenario != NESTED && (scenario != EVENTS || (index & 8)))
                    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, color, 15), RET);
                if (scenario == FEEDBACK) {
                    /* Capture and its counters are owner-only. Feed the byte count
                     * written by EndTransformFeedback to a worker draw (max one). */
                    c->x[4] = 1;
                    c->x[5] = 16;
                    CHECK_EQ(call(c, nvnh_nvnCommandBufferMultiDrawArraysIndirectCount, cb, 4, gpu + 16, gpu + 68), RET);
                } else {
                    CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArraysIndirect, cb, 4, gpu + 16, 0), RET);
                }
            }
            CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArrays, cb, 4, 0, 3), RET);
        }
        for (unsigned i = 0; !scenario && i < 16; i++) {
            uint32_t w = random_word(key + (i + 1) * 0x9e3779b9u), arg = w >> 8;
            /* Allocate before applying the deletion mask: a later report must
             * keep its original address even if an earlier report is cut. */
            unsigned op = w & 15;
            bool report = op == 14 && (arg & 3) && slots < 11;
            unsigned slot = slots;
            slots += report;
            if (!(keep & (1u << i)))
                continue;
            static const char *const names[] = {
                "draw", "draw", "draw", "indirect", "indirect", "fill-count", "fill", "copy",
                "dispatch", "dispatch", "scissor", "enable", "bind", "barrier", "query", "clear"
            };
            if (verbose)
                t_note("  %2u %-12s arg=%#x\n", i, names[op], arg);
            switch (op) {
            case 0: case 1: case 2:
                CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArrays, cb, 4, (arg & 1) * 6, (arg & 2) ? 6 : 3), RET);
                break;
            case 3: case 4:
                CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArraysIndirect, cb, 4, gpu + 16, 0), RET);
                break;
            case 5:
                /* A following indirect read has to flush the GPU write before decoding the record. */
                CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu + 16, 4, (arg & 1) ? 6 : 3), RET);
                break;
            case 6:
                CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu + 32 + (arg & 3) * 4, 4, arg), RET);
                break;
            case 7:
                CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToBuffer, cb, gpu + 32, gpu + 48, 16), RET);
                break;
            case 8: case 9:
                groups += 1 + (arg & 3);
                CHECK_EQ(call(c, nvnh_nvnCommandBufferDispatchCompute, cb, 1 + (arg & 3), 1, 1), RET);
                break;
            case 10:
                c->x[4] = 8;
                CHECK_EQ(call(c, nvnh_nvnCommandBufferSetScissor, cb, (arg & 1) * 8, 0, 8), RET);
                break;
            case 11:
                CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderEnable, cb, arg & 1, 0, 0), RET);
                break;
            case 12:
                CHECK_EQ(call(c, nvnh_nvnCommandBufferBindProgram, cb, (arg & 1) ? graphics : compute,
                              (arg & 1) ? 3 : 1u << NVN_STAGE_COMPUTE, 0), RET);
                break;
            case 13:
                CHECK_EQ(call(c, nvnh_nvnCommandBufferBarrier, cb, 1u << (arg & 3), 0, 0), RET);
                break;
            case 14:
                if (report) {
                    CHECK_EQ(call(c, nvnh_nvnCommandBufferReportCounter, cb, 2, gpu + 64 + 16 * slot, 0), RET);
                    reports |= 1u << slot;
                } else {
                    CHECK_EQ(call(c, nvnh_nvnCommandBufferResetCounter, cb, 2, 0, 0), RET);
                }
                break;
            case 15:
                CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, color, 15), RET);
                break;
            }
        }
        copy_texture_to_buffer(c, cb, tex, region, gpu + 0x1000);
        CHECK_EQ(call(c, nvnh_nvnCommandBufferReportCounter, cb, 2, gpu + 240, 0), RET);
        FINISHED(s, c, cb);
        uint64_t handle = c->x[0], t0, j0, sp0, t1, j1, sp1, deferred, made;
        if (scenario == NESTED || scenario == EVENTS) {
            unsigned calls = 0, signals = 0, waits = 0;
            for (unsigned i = 0; i < s->n; i++) {
                nvn_cmd *cmd = (nvn_cmd *)&s->cmds[i];
                calls += cmd->op == NVN_CMD_CALL_COMMANDS;
                signals += cmd->op == NVN_CMD_SIGNAL_EVENT;
                waits += cmd->op == NVN_CMD_WAIT_EVENT;
                if (cmd->op == NVN_CMD_SIGNAL_EVENT || cmd->op == NVN_CMD_WAIT_EVENT)
                    cmd->x[1] = mem + 16;
            }
            CHECK_EQ(calls, scenario == NESTED);
            CHECK_EQ(signals, scenario == EVENTS);
            CHECK_EQ(waits, scenario == EVENTS);
        }
        /* Locate the operation independently of the worker, in the same flattened
         * coordinate system as sched_exec. Never substitute a later tail draw. */
        uint32_t target = 0, capture = 0;
        nvn_test_ranges ranges = { 0 };
        if (scenario) {
            nvn_sched_item *items;
            uint32_t n;
            uint64_t bad;
            CHECK_EQ(nvn_sched_flatten(s, &items, &n, &bad), 0);
            CHECK(n > 10 && n <= 32);
            CHECK_EQ(items[9].e->op, NVN_CMD_DRAW_ARRAYS);
            uint32_t pools = 0;
            for (uint32_t i = 10; i < n && !target; i++) {
                uint32_t op = items[i].e->op;
                pools += op == NVN_CMD_SET_SAMPLER_POOL;
                if (op == NVN_CMD_BIND_TRANSFORM_FEEDBACK_BUFFER)
                    capture = 1u << i;
                if ((scenario == PREDICATE && op == NVN_CMD_DRAW_ARRAYS &&
                     items[i - 1].e->op == NVN_CMD_SET_RENDER_ENABLE_CONDITIONAL) ||
                    (scenario == INDEXED_COUNT && op == NVN_CMD_MULTI_DRAW_ELEMENTS_INDIRECT_COUNT) ||
                    (scenario == NESTED && items[i].s == nvn_cmdset_of(child) && op == NVN_CMD_DRAW_ARRAYS) ||
                    (scenario == POOLS && pools == 2 && op == NVN_CMD_DRAW_ARRAYS &&
                     items[i - 1].e->op == NVN_CMD_CLEAR_COLOR) ||
                    (scenario == FEEDBACK && op == NVN_CMD_MULTI_DRAW_ARRAYS_INDIRECT_COUNT &&
                     items[i - 1].e->op == NVN_CMD_CLEAR_COLOR) ||
                    ((scenario == SHARED_QUEUES || scenario == UNIFORM || scenario == EVENTS) &&
                     op == NVN_CMD_DRAW_ARRAYS_INDIRECT))
                    target = 1u << i;
            }
            CHECK(target && (scenario != FEEDBACK || capture));
            nvn_sched_items_release(items, n);
            free(items);
            nvn_vk_test_ranges(&ranges);
        }
        bool interleave = worker && index == completion && completion != UINT32_MAX;
        if (interleave) {
            ranges.hold_completion = true;
            nvn_vk_test_ranges(&ranges);
            nvn_counters_test_hold(true);
        }
        nvn_vk_par_counts(&t0, &j0);
        nvn_vk_chunk_split_counts(&sp0, &deferred, &made);
        CHECK_EQ(nvn_vk_run(c, t_mem(), queue, s), RL_OK);
        CHECK(nvn_vk_settle());
        nvn_vk_test_ranges(NULL);
        nvn_vk_par_counts(&t1, &j1);
        if (interleave) {
            CHECK(ranges.completed_after_copy);
            CHECK_EQ(j1 - j0, 1u);
        }
        nvn_vk_chunk_split_counts(&sp1, &deferred, &made);
        nvn_cmdset_free(handle);
        if (scenario == NESTED)
            nvn_cmdset_free(child);
        if (scenario == EVENTS)
            CHECK_EQ(rl_ld32(t_mem(), mem + 16), 3);
        /* Native little-endian Linux: <IIII256s512s7I. Compare every deterministic
         * byte; never modify guest memory to erase a report's timestamp. */
        uint32_t header[] = { index, (uint32_t)(t1 - t0), (uint32_t)(j1 - j0), (uint32_t)(sp1 - sp0) };
        uint8_t bytes[256];
        memcpy(bytes, t_mem() + mem, sizeof bytes);
        for (unsigned i = 0; i < slots; i++)
            if (reports & (1u << i))
                memset(bytes + 72 + 16 * i, 0, 8);
        memset(bytes + 248, 0, 8);
        CHECK_EQ(fwrite(header, sizeof header, 1, out), 1);
        CHECK_EQ(fwrite(bytes, sizeof bytes, 1, out), 1);
        CHECK_EQ(fwrite(t_mem() + mem + 0x1000, 512, 1, out), 1);
        uint32_t coverage[] = { target, ranges.attempted, ranges.joined, ranges.alias_sync,
                                capture, ranges.owner_only, scenario };
        CHECK_EQ(fwrite(coverage, sizeof coverage, 1, out), 1);
        CHECK_EQ(fflush(out), 0);
        if (scenario == UNIFORM)
            CHECK_EQ(rl_ld32(bytes, 16), rl_ld32(bytes, 32));
        if (scenario == FEEDBACK) {
            CHECK_EQ(rl_ld32(bytes, 64), 16); /* stride and six captured vec4 positions */
            CHECK_EQ(rl_ld32(bytes, 68), 96);
            for (unsigned i = 2; i < 5; i++)
                CHECK_EQ(rl_ld32(bytes, 64 + 4 * i), 0);
            for (unsigned i = 0; i < 6; i++)
                CHECK_EQ(rl_ld32(bytes, 128 + i * 16 + 12), 0x3f800000); /* w == 1 */
        }
        CHECK_EQ(rl_ld32(bytes, 0), groups);
    }
    nvn_vk_chunk_force_due(0);
    nvn_rec_test_mode(-1, true);
    nvn_vk_test_prefix_only(false);
    nvn_vk_par_force(-1, 4);
    CHECK_EQ(fclose(out), 0);
    CHECK_EQ(nftw(dir, remove_entry, 16, FTW_DEPTH | FTW_PHYS), 0);
}