enum { STORE_BASE = DATA + 0x2000, STORE_DESC = DATA + 0x1000, STORE_WORDS = 64 * 16 };

static const uint64_t gpu_store = UINT64_C(0x200012000);

static bool pixstore_pixels(bool written)
{
    uint32_t words[STORE_WORDS + 2];
    if (!rl_orbis_read(STORE_BASE - 4, words, sizeof words))
        return false;
    if (words[0] != 0xA55A0000u || words[STORE_WORDS + 1] != 0xA55A0000u + STORE_WORDS + 1)
        return false;
    for (unsigned i = 0; i < STORE_WORDS; i++) {
        unsigned x = i % 64, y = i / 64;
        bool live = written && x >= 1 && x < 15 && y < 13;
        uint32_t want = live ? 0x00FF00FFu : 0xA55A0000u + i + 1;
#if defined(RL_ORBIS_TEST_STORE_PARTITION)
        if (live && (x == 1 || x == 3))
            want = 0xFF00FF00u;
#endif
        if (words[i + 1] != want) {
            fprintf(stderr, "pixstore (%u,%u): %08x != %08x\n", x, y, words[i + 1], want);
            return false;
        }
    }
    return true;
}

static void pixstore_stop(const char *kind, const char *text)
{
    if (!strcmp(kind, "orbis-pm4") && strstr(text, "pixel store requires independent readable writable image") &&
        !rl_orbis_ld64(FENCE)) {
        uint32_t words[STORE_WORDS + 2];
        if (!rl_orbis_agc_read(gpu_store - 4, words, sizeof words))
            return;
        for (unsigned i = 0; i < STORE_WORDS + 2; i++)
            if (words[i] != 0xA55A0000u + i)
                return;
        fprintf(stderr, "pixstore: GPU-only view refused; unchanged image, guards and fence\n");
    }
    if (!strcmp(kind, "orbis-pm4") && strstr(text, "pixel store descriptor") &&
        !rl_orbis_ld64(FENCE) && pixstore_pixels(false))
        fprintf(stderr, "pixstore: malformed descriptor refused; unchanged image, guards and fence\n");
}

static uint64_t pixstore_submit(rl_ctx *c, uint8_t *mem)
{
    if (rl_ld32(mem, STORE_DESC) == gpu_store >> 8) {
        const uint64_t tile = 65536, root = gpu_store & ~(tile - 1);
        uint64_t io = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
        uint32_t words[STORE_WORDS + 2];
        if (!io || rl_orbis_direct_allocate(tile, 2 * tile, tile, tile, 12, io) ||
            !rl_orbis_write(io, &root, sizeof root) || rl_orbis_reserve_range(io, tile, true, false, 0) ||
            rl_orbis_direct_map_gpu(io, tile) || !rl_orbis_agc_accessible(gpu_store, STORE_WORDS * 4, RL_VM_RW) ||
            rl_orbis_guest_accessible(gpu_store, STORE_WORDS * 4, RL_VM_R) ||
            !rl_orbis_read(STORE_BASE - 4, words, sizeof words) || !rl_orbis_agc_write(gpu_store - 4, words, sizeof words))
            return rl_guest_fatal(c, "test", "GPU-only store setup failed");
    }
    rl_orbis_set_stop_hook(pixstore_stop);
    c->r[RL_X64_RDI] = DCB;
    CALL_SLOT(SLOT_MISSING, CODE + 0x10, CODE);
    bool ok = !c->r[RL_X64_RAX] && rl_ld64(mem, FENCE) == 0x12345678 && pixstore_pixels(true);
    if (ok)
        fprintf(stderr, "pixstore: exact RGBA8, killed column, partial quads, guards and fence on %s\n", rl_vkdev_active_name());
    c->r[RL_X64_RDI] = ok ? 33 : 34;
    CALL_SLOT(SLOT_EXIT, CODE + 0x20, CODE + 0x10);
    return rl_guest_fatal(c, "test", "_exit returned");
}

TEST(pixstore_coverage)
{
#include "graphics_spv.inc"
#include <pixstore_catalog.inc>
    CHECK_EQ(Pixel[0], 0x07230203u);
    CHECK_EQ(sizeof graphics / sizeof *graphics, 1);
    CHECK(graphics[0].code_bytes <= STORE_DESC - SHADER - 0x200);
    static const uint32_t vs[] = {
        0x36020081, 0x2c040081, 0x4c020280, 0x4c040480, 0x360202ff, 0xffc00000, 0x360404ff, 0xffc00000,
        0x3a0202f3, 0x3a0404f3, 0x7e060280, 0x7e0802f2, 0xf80008cf, 0x04030201, 0xbf810000,
    };
    static const uint32_t commands[] = {
        0xC0002F00, 1, 0xC0017A00, 0x10000242, 4,
        0xC0047600, 0x48, SHADER >> 8, 0, 0x8F0000, 0,
        0xC0087600, 8, (SHADER + 0x200) >> 8, 0, 0xC0000, 8, STORE_DESC, 0, 0, 0,
        0xC0016900, 0x019, 0, 0xC0016900, 0x212, 0, 0xC0017900, 0x263, 0,
        0xC0016900, 0x2D5, 1u << 23, 0xC0016900, 0x1C5, 0,
        0xC0026900, 0x1B3, 0x302, 0x302, 0xC0016900, 0x1B6, 0, 0xC0016900, 0x1B8, 0,
        0xC0036900, 0x204, 1u << 19, 0, 0x43F,
        0xC0066900, 0x10F, 0x41000000, 0x41000000, 0x41000000, 0x41000000, 0x3F800000, 0,
        0xC0026900, 0x0C, 0, 0x00100010, 0xC0026900, 0x81, 0x80000000, 0x00100010,
        0xC0026900, 0x90, 0x80000000, 0x000D000F, 0xC0026900, 0x8E, 0, 0,
        0xC0016900, 0x200, 0, 0xC0026900, 0x202, 0, 0, 0xC0012D00, 3, 2,
        0xC0064900, 0x514, 1u << 29, FENCE, 0, 0x12345678, 0, 0,
    };
    const rl_orbis_graphics rows[] = {
        graphics[0], { vs, Vertex, sizeof vs, sizeof Vertex, 3, 0, 0x8F0000, 0, 0, 32, .source = SHADER },
    };
    rl_orbis_segment segs[2];
    fill_segments(segs);
    uint8_t memory[0x4000] = { 0 };
    segs[1].data = memory;
    segs[1].data_size = sizeof memory;
    uint64_t nid;
    CHECK(rl_orbis_nid_parse("UglJIZjGssM", &nid));
    rl_orbis_import imports[] = { { SLOT_MISSING, nid, "libSceAgcDriver", "libSceAgcDriver" },
                                  { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" } };
    rl_orbis_program p = make_program(segs, imports, 2, NULL, 0);
    const rl_fn_entry entry = { CODE, 0x30, 0, pixstore_submit };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    p.gfx10 = true;
    p.graphics = rows;
    p.graphics_count = 2;
#if defined(RL_ORBIS_TEST_STORE_INDIRECT)
    p.indirect = indirect;
    p.indirect_count = sizeof indirect / sizeof *indirect;
#endif
    const uint64_t addr = WORDS;
    const uint32_t count = sizeof commands / 4;
    memcpy(memory + (DCB - DATA), &addr, 8);
    memcpy(memory + (DCB - DATA) + 8, &count, 4);
    memcpy(memory + (WORDS - DATA), commands, sizeof commands);
    memcpy(memory + (SHADER - DATA), vs, sizeof vs);
    memcpy(memory + (SHADER - DATA) + 0x200, graphics[0].code, graphics[0].code_bytes);
    for (unsigned i = 0; i < STORE_WORDS + 2; i++) {
        uint32_t seed = 0xA55A0000u + i;
        memcpy(memory + (STORE_BASE - DATA) - 4 + 4 * i, &seed, 4);
    }
    uint32_t descriptor[] = { STORE_BASE >> 8, (3u << 30) | (56u << 20), (1u << 31) | (15u << 14) | 15u,
                              0x90000FAC, 0, 0, 0, 0 };
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbisXXXXXX"));
    run_args a = { &p, dir.path };
    const char *expected[] = { "pixstore: exact RGBA8", "pixstore: malformed descriptor refused", "pixstore: GPU-only view refused" };
    for (unsigned i = 0; i < 3; i++) {
        descriptor[3] = 0x90000FACu ^ (i == 1);
        if (i == 2)
            descriptor[0] = (uint32_t)(gpu_store >> 8);
        memcpy(memory + (STORE_DESC - DATA), descriptor, sizeof descriptor);
        char out[8192];
        int rc = in_child(run_it, &a, out, sizeof out);
        fprintf(stderr, "%s\n", out);
        CHECK_EQ(rc, i ? 70 : 33);
        CHECK(strstr(out, expected[i]));
    }
}
