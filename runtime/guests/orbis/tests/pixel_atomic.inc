enum pixel_atomic_case {
    PA_DRAW, PA_EMPTY, PA_BEFORE, PA_NONE, PA_RESTORE, PA_ALIAS, PA_UNMAP, PA_OVERLAP, PA_TAIL, PA_FORMAT,
    PA_PITCH, PA_BOUNDS, PA_COMMANDS, PA_CODE, PA_MASK, PA_DB, PA_BINDING, PA_WIDTH, PA_OP,
    PA_CENTER, PA_CONSERVATIVE, PA_EVAL, PA_PATH, PA_COUNT, PA_READ, PA_CAPABILITY
};

enum { PA_OFFSET = 64, PA_PITCH_WORDS = 64, PA_IMAGE_WORDS = PA_PITCH_WORDS * 16, PA_PS = SHADER + 0x200, PA_COMMAND_BASE = DATA + 0x2000 };

static struct {
    enum pixel_atomic_case test;
    unsigned op, outputs;
    bool replay;
    const char *stop;
    uint64_t page, conflict;
    uint32_t original[PA_IMAGE_WORDS];
} pa;

static uint32_t pa_seed(unsigned i)
{
    uint32_t seed = (i & 1 ? 0xF1230000u : 0x12340000u) + i * 8u;
    return pa.replay ? ~seed : seed;
}

static uint32_t pa_reduce(unsigned op, uint32_t value)
{
    const uint32_t data = 0x80000007u;
    switch (op) {
    case 1: return value | data;
    case 2: return value < data ? value : data;
    case 3: return value > data ? value : data;
    case 4: return value + data + data;
    default: abort();
    }
}

static bool pa_pixels(bool drawn)
{
    uint32_t actual[RL_ORBIS_PAGE / 4];
    if (pa.conflict && (!rl_orbis_read(pa.conflict, actual, sizeof pa.original) ||
                        memcmp(actual, pa.original, sizeof pa.original)))
        return false;
    if (!rl_orbis_read(pa.page, actual, sizeof actual))
        return false;
    for (unsigned i = 0; i < sizeof actual / sizeof *actual; i++) {
        uint32_t expected = pa_seed(i);
        if (drawn && pa.test != PA_EMPTY && i >= PA_OFFSET && i < PA_OFFSET + pa.outputs * PA_IMAGE_WORDS) {
            unsigned word = i - PA_OFFSET, output = word / PA_IMAGE_WORDS;
            unsigned x = word % PA_PITCH_WORDS, y = word % PA_IMAGE_WORDS / PA_PITCH_WORDS;
            bool all = pa.test == PA_BEFORE || (pa.test == PA_RESTORE && output == 1);
            if (pa.test != PA_NONE && (all || x >= 1) && x < 15 && y < 13)
                expected = pa_reduce(output ? 4 : pa.op, expected);
        }
        if (actual[i] != expected) {
            fprintf(stderr, "pixel atomic word %u: %08x != %08x\n", i, actual[i], expected);
            return false;
        }
    }
    return true;
}

static void pa_stopped(const char *kind, const char *text)
{
    if (pa.stop && !strcmp(kind, "orbis-pm4") && strstr(text, pa.stop) && !rl_orbis_ld64(FENCE) && pa_pixels(false))
        fprintf(stderr, "pixel atomic: unchanged page and fence: %s\n", pa.stop);
}

static bool pa_initialize_page(void)
{
    uint32_t words[RL_ORBIS_PAGE / 4];
    for (unsigned i = 0; i < sizeof words / sizeof *words; i++)
        words[i] = pa_seed(i);
    return rl_orbis_write(pa.page, words, sizeof words);
}

static bool pa_prepare(void)
{
    const uint64_t page = RL_ORBIS_PAGE, io = DATA + 0x1000;
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    if (rl_orbis_direct_allocate(page, 2 * page, page, page, RL_ORBIS_DIRECT_CACHED_SHARED, io) ||
        rl_orbis_direct_map(io + 8, page, rw, 0, page, page))
        return false;
    pa.page = rl_orbis_ld64(io + 8);
    if (!pa.page || !pa_initialize_page())
        return false;
    if (pa.test == PA_ALIAS || pa.test == PA_UNMAP) {
        if (rl_orbis_direct_map(io + 16, page, rw, 0, page, page))
            return false;
        uint64_t alias = rl_orbis_ld64(io + 16);
        if (!alias || alias == pa.page || (uint32_t)rl_orbis_ld64(alias + 4 * PA_OFFSET) != pa_seed(PA_OFFSET) ||
            (pa.test == PA_UNMAP && rl_orbis_munmap(alias, page)))
            return false;
    }
    uint32_t users = 8 * pa.outputs;
    const uint32_t setup[] = {
        0xC0002F00, 2, 0xC0017A00, 0x10000242, 4,
        0xC0047600, 0x48, SHADER >> 8, 0, 0x38F0000, 0,
        0xC0047600 | (users << 16), 8, PA_PS >> 8, 0, 0xC0000, users << 1,
    };
    const uint32_t draw[] = {
        0xC0016900, 0x019, 0, 0xC0016900, 0x212, 0, 0xC0017900, 0x263, 0,
        0xC0016900, 0x2A6, 0, 0xC0016900, 0x2D5, 1u << 23, 0xC0016900, 0x1C5, 0,
        0xC0026900, 0x1B3, 0x302, 0x302, 0xC0016900, 0x1B6, 0, 0xC0016900, 0x1B8, 0,
        0xC0036900, 0x204, 1u << 19, 0, 0x43F,
        0xC0066900, 0x10F, 0x41000000, 0x41000000, 0x41000000, 0x41000000, 0x3F800000, 0,
        0xC0026900, 0x0C, 0, 0x00100010, 0xC0026900, 0x81, 0x80000000, 0x00100010,
        0xC0026900, 0x90, 0x80000000, pa.test == PA_EMPTY ? 0x000D0001 : 0x000D000F,
        0xC0016900, 0x2F9, pa.test == PA_CENTER ? 0x2C : 0x2D,
        0xC0016900, 0x313, pa.test == PA_CONSERVATIVE ? 1 : 0,
        0xC0026900, 0x30E, pa.test == PA_MASK ? 0 : UINT32_MAX, UINT32_MAX,
        0xC0026900, 0x8E, 0, 0, 0xC0016900, 0x200, 0, 0xC0026900, 0x202, 0, pa.test == PA_DB ? 0x10 : 0,
        0xC0012D00, 3, 2,
        0xC0064900, 0x514, 1u << 29, FENCE, 0, 0x12345678, 0, 0,
    };
    pa.conflict = pa.test == PA_COMMANDS ? PA_COMMAND_BASE : pa.test == PA_CODE ? PA_PS : 0;
    uint32_t descriptor[16] = { 0 };
    for (unsigned i = 0; i < pa.outputs; i++) {
        uint64_t addr = pa.page + PA_OFFSET * 4 + i * PA_IMAGE_WORDS * 4;
        if (i && pa.conflict)
            addr = pa.conflict;
        if (i && pa.test == PA_OVERLAP)
            addr -= PA_IMAGE_WORDS * 4;
        if (i && pa.test == PA_TAIL)
            addr -= 256;
        uint32_t *t = descriptor + i * 8;
        t[0] = (uint32_t)(addr >> 8);
        t[1] = (3u << 30) | (20u << 20) | (uint32_t)(addr >> 40);
        t[2] = (1u << 31) | (15u << 14) | 3u;
        t[3] = 0x90000204u;
        t[4] = i ? 0 : 63;
    }
    if (pa.test == PA_FORMAT)
        descriptor[9] ^= 1u << 20;
    if (pa.test == PA_PITCH)
        descriptor[12] = 62;
    if (pa.test == PA_BOUNDS)
        descriptor[1] &= ~(3u << 30);
    uint64_t start = PA_COMMAND_BASE, descriptors = start + sizeof setup, tail = descriptors + 4 * users;
    uint32_t count = (sizeof setup + sizeof draw) / 4 + users;
    return rl_orbis_write(DCB, &start, sizeof start) && rl_orbis_write(DCB + 8, &count, sizeof count) &&
           rl_orbis_write(start, setup, sizeof setup) && rl_orbis_write(descriptors, descriptor, 4 * users) &&
           rl_orbis_write(tail, draw, sizeof draw) &&
           (!pa.conflict || rl_orbis_read(pa.conflict, pa.original, sizeof pa.original));
}

static uint64_t pa_submit(rl_ctx *c, uint8_t *mem)
{
    if (!pa_prepare())
        return rl_guest_fatal(c, "test", "pixel atomic setup failed");
    rl_orbis_set_stop_hook(pa_stopped);
    c->r[RL_X64_RDI] = DCB;
    CALL_SLOT(SLOT_MISSING, CODE + 0x10, CODE);
    bool ok = !pa.stop && !c->r[RL_X64_RAX] && rl_ld64(mem, FENCE) == 0x12345678 && pa_pixels(true);
    if (ok && pa.op == 4 && (pa.test == PA_DRAW || pa.test == PA_UNMAP)) {
        bool redraw = pa.test == PA_UNMAP;
        if (!redraw) {
            uint32_t dwords = rl_ld32(mem, DCB + 8);
            if (dwords < 8)
                return rl_guest_fatal(c, "test", "pixel atomic release packet missing");
            rl_st64(mem, DCB, PA_COMMAND_BASE + (dwords - 8) * 4);
            rl_st32(mem, DCB + 8, 8);
        }
        pa.replay = true;
        if (!pa_initialize_page())
            return rl_guest_fatal(c, "test", "pixel atomic CPU overwrite failed");
        rl_st64(mem, FENCE, 0);
        c->r[RL_X64_RDI] = DCB;
        CALL_SLOT(SLOT_MISSING, CODE + 0x10, CODE);
        ok = !c->r[RL_X64_RAX] && rl_ld64(mem, FENCE) == 0x12345678 && pa_pixels(redraw);
        if (ok)
            fprintf(stderr, "pixel atomic: seeded ADD twice per pixel, CPU overwrite then %s\n",
                    redraw ? "exact redraw" : "release without republication");
    }
    if (ok)
        fprintf(stderr, "pixel atomic: exact R32_UINT op=%u outputs=%u case=%u guards and fence on %s\n",
                pa.op, pa.outputs, (unsigned)pa.test, rl_vkdev_active_name());
    c->r[RL_X64_RDI] = ok ? 33 : 34;
    CALL_SLOT(SLOT_EXIT, CODE + 0x20, CODE + 0x10);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static bool pa_unexpected_eval(uint32_t id, const void *context, bool (*read_word)(const void *, uint32_t, uint32_t *), uint32_t *out)
{
    (void)id;
    (void)context;
    (void)read_word;
    (void)out;
    abort();
}

TEST(orbis_gfx10_pixel_atomic)
{
#include "graphics_spv.inc"
#include "pixel_atomic_spv.inc"
    CHECK_EQ(Pixel[0], 0x07230203u);
    char probe[8192];
    int status = in_child(scanout_probe_device, NULL, probe, sizeof probe);
    if (status != 1)
        fputs(probe, stderr);
    if (!T_NEED_VK(status))
        return;
    static const uint32_t vs[] = {
        0x36020081, 0x2c040081, 0x4c020280, 0x4c040480, 0x360202ff, 0xffc00000, 0x360404ff, 0xffc00000,
        0x3a0202f3, 0x3a0404f3, 0x7e060280, 0x7e0802f2, 0xf80008cf, 0x04030201, 0xbf810000,
    };
    const struct {
        const rl_orbis_graphics *row;
        unsigned op, outputs;
    } stages[] = {
        { atomic_or_row, 1, 1 }, { atomic_umin_row, 2, 1 }, { atomic_umax_row, 3, 1 }, { atomic_add_row, 4, 1 },
        { atomic_two_row, 1, 2 }, { atomic_before_row, 4, 1 }, { atomic_empty_row, 4, 1 }, { atomic_restore_row, 1, 2 },
    };
    const char *mask = getenv("RELIFT_TEST_PIXEL_ATOMIC_MASK"), *capability = NULL;
    if (mask) {
        if (!strcmp(mask, "fault"))
            capability = "pixel shader fault 0x1";
        else if (!strcmp(mask, "fragment"))
            capability = "storage draw requires fragmentStoresAndAtomics";
        else if (!strcmp(mask, "format"))
            capability = "Vulkan lacks R32_UINT fragment storage atomics or transfers";
        else if (!strcmp(mask, "stage") || !strcmp(mask, "set"))
            capability = "pixel atomic storage descriptor limits";
        CHECK(capability);
    }
    const struct { unsigned stage; enum pixel_atomic_case test; const char *stop; } cases[] = {
        { 0, PA_DRAW, NULL }, { 1, PA_DRAW, NULL }, { 2, PA_DRAW, NULL }, { 3, PA_DRAW, NULL }, { 4, PA_DRAW, NULL },
        { 5, PA_BEFORE, NULL }, { 6, PA_NONE, NULL }, { 7, PA_RESTORE, NULL },
        { 3, PA_EMPTY, NULL }, { 3, PA_UNMAP, NULL },
        { 3, PA_ALIAS, "pixel atomic physical alias" },
        { 4, PA_OVERLAP, "pixel atomic output overlap" }, { 4, PA_TAIL, "pixel atomic output overlap" },
        { 4, PA_FORMAT, "pixel atomic descriptor requires linear single-level R32_UINT" },
        { 4, PA_PITCH, "pixel atomic descriptor address or pitch" },
        { 3, PA_BOUNDS, "pixel atomic scissor exceeds output" },
        { 4, PA_COMMANDS, "pixel atomic output overlaps command buffer" },
        { 4, PA_CODE, "pixel atomic output overlaps shader code" },
        { 3, PA_MASK, "pixel atomic PA_SC_AA_MASK" },
        { 3, PA_DB, "pixel atomic requires colorless wave64 XY without reads or tests" },
        { 4, PA_BINDING, "pixel atomic descriptor contract" },
        { 4, PA_WIDTH, "pixel atomic descriptor contract" },
        { 4, PA_OP, "pixel atomic descriptor contract" },
        { 3, PA_CENTER, "pixel atomic requires center-sampled nonconservative rasterization" },
        { 3, PA_CONSERVATIVE, "pixel atomic requires center-sampled nonconservative rasterization" },
        { 4, PA_EVAL, "pixel atomic snapshot paths" },
        { 4, PA_PATH, "pixel atomic snapshot paths" },
        { 4, PA_COUNT, "pixel atomic snapshot paths" },
        { 4, PA_READ, "pixel atomic buffer inputs" },
        { 4, PA_CAPABILITY, capability },
    };
    rl_orbis_segment segs[2];
    fill_segments(segs);
    uint64_t nid;
    CHECK(rl_orbis_nid_parse("UglJIZjGssM", &nid));
    rl_orbis_import imports[] = { { SLOT_MISSING, nid, "libSceAgcDriver", "libSceAgcDriver" },
                                  { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" } };
    rl_orbis_program p = make_program(segs, imports, 2, NULL, 0);
    const rl_fn_entry entry = { CODE, 0x30, 0, pa_submit };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    p.gfx10 = true;
    rl_orbis_graphics rows[2] = {
        { vs, Vertex, sizeof vs, sizeof Vertex, 3, 0, 0x8F0000, 0, 0, 32, .source = SHADER },
    };
    p.graphics = rows;
    p.graphics_count = 2;
    memcpy(g_data + (SHADER - DATA), vs, sizeof vs);
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbisXXXXXX"));
    run_args a = { &p, dir.path };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        if ((cases[i].test == PA_CAPABILITY) != (capability != NULL))
            continue;
        unsigned s = cases[i].stage;
        pa.test = cases[i].test;
        pa.stop = cases[i].stop;
        pa.op = stages[s].op;
        pa.outputs = stages[s].outputs;
        rows[1] = stages[s].row[0];
        rows[1].source = PA_PS;
        CHECK(rows[1].code && rows[1].code_bytes && rows[1].code_bytes <= sizeof g_data - (PA_PS - DATA));
        CHECK(rows[1].spv && rows[1].spv_bytes >= 20 && rows[1].spv[0] == 0x07230203u);
        CHECK_EQ(rows[1].user_sgprs, 8 * pa.outputs);
        CHECK_EQ(rows[1].write_count, pa.outputs);
        CHECK(!rows[1].pixel_store);
        for (unsigned j = 0; j < pa.outputs; j++) {
            const rl_orbis_pixel_write *w = &rows[1].writes[j];
            CHECK_EQ(w->sgpr, 8 * j);
            CHECK_EQ(w->binding, 132 + j);
            CHECK_EQ(w->op, j ? 4 : pa.op);
            CHECK_EQ(w->width, 32);
            CHECK_EQ(w->dim, 1);
        }
        memcpy(g_data + (PA_PS - DATA), rows[1].code, rows[1].code_bytes);
        if (pa.test == PA_BINDING)
            rows[1].writes[1].binding = 8;
        if (pa.test == PA_WIDTH)
            rows[1].writes[1].width = 64;
        if (pa.test == PA_OP)
            rows[1].writes[1].op = 5;
        static const rl_orbis_draw_path path = { 0 };
        if (pa.test == PA_EVAL)
            rows[1].pixel_eval = pa_unexpected_eval;
        if (pa.test == PA_PATH)
            rows[1].pixel_paths = &path;
        if (pa.test == PA_COUNT)
            rows[1].pixel_path_count = 1;
        if (pa.test == PA_READ)
            rows[1].raw_pair = 1;
        char out[16384];
        int rc = in_child(run_it, &a, out, sizeof out);
        fprintf(stderr, "pixel atomic case %u: %s\n", i, out);
        CHECK_EQ(rc, pa.stop ? 70 : 33);
        CHECK(strstr(out, pa.stop ? "pixel atomic: unchanged page and fence:" : "pixel atomic: exact R32_UINT"));
    }
}
