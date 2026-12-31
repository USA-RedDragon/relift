/** @file pix1_issue_test.h
 * @brief Final-graph fixtures on the private triangle, without hand-packed ranges. */

static bool issue_memory(uint64_t addr, const uint32_t words[20])
{
    uint64_t io = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    uint64_t offset = 65536 + RL_ORBIS_PAGE;
    uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    return io && rl_orbis_write(io, &addr, sizeof addr) &&
           !rl_orbis_direct_map2_inferred(io, RL_ORBIS_PAGE, rw, RL_ORBIS_MAP_FIXED, offset, RL_ORBIS_PAGE) &&
           rl_orbis_write(addr, words, 80) && !rl_orbis_munmap(addr, RL_ORBIS_PAGE) &&
           rl_orbis_write(io, &addr, sizeof addr) &&
           !rl_orbis_direct_map2_inferred(io, RL_ORBIS_PAGE, RL_ORBIS_PROT_GPU_READ, RL_ORBIS_MAP_FIXED,
                                         offset, RL_ORBIS_PAGE);
}

static void issue_triangle(const char *manifest, const char *module, unsigned count, uint64_t authorized)
{
    CHECK(fixture(false));
    size_t n = load(manifest, meta, sizeof meta);
    size_t fs = load(module, fragment, sizeof fragment);
    CHECK(fs && count <= 2 && n > 8 + 12 * count);
    CHECK(meta[0] == 2 && meta[1] == 3 && meta[2] == count && !meta[3] && meta[4] == 8);
    CHECK(meta[5] == count && !meta[6]);
    size_t pos = 8;
    rl_pix1_demand demands[2];
    for (unsigned i = 0; i < count; ++i, pos += 12) {
        const uint32_t *m = meta + pos;
        sites[i] = (rl_pix1_site){ m[0], m[1], m[2], m[3] };
        demands[i] = (rl_pix1_demand){ m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11] };
    }
    row.key.original = (rl_pix1_words){ meta + pos, n - pos };
    row.key.limits.ranges = meta[2];
    row.requirements.site_count = meta[5];
    row.requirements.sites = count ? sites : NULL;
    row.fragment = (rl_pix1_words){ fragment, fs };
    candidate = row;
    request.code = row.key.original;
    request.input_count = 2 + count;
    request.ticket = 71;
    spans[0].bytes = 4 * (n - pos);
    uint64_t addr = base + 2 * RL_ORBIS_PAGE;
    uint64_t child = addr + 64;
    const uint32_t words[20] = {
        [4] = 19, [5] = 27, [6] = (uint32_t)child, [7] = (uint32_t)(child >> 32),
        [16] = 31, [17] = 0x00003c00, [18] = 0x3c000000, [19] = 47
    };
    if (count) {
        CHECK(issue_memory(addr, words));
        CHECK(witness());
        const uint32_t user[] = { (uint32_t)addr, (uint32_t)(addr >> 32) };
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, user, 2));
        spans[1 + count] = (rl_pix1_span){ addr + 68, 8, 4, RL_ORBIS_PAGE + 68 };
        if (count == 2)
            spans[2] = (rl_pix1_span){ addr + 16, 16, 4, RL_ORBIS_PAGE + 16 };
    }
    rl_pix1_link link;
    const char *why = rl_orbis_graphics_pix1(&program, p, &packet, &draw, &request, &link);
    rl_ps_draw_range target = { base, sizeof seed, true };
    rl_pix1_program job = { .authored = true, .isolated = true, .known = &target, .known_count = 1,
                            .max_storage_bytes = 4096 };
    rl_pix1_issue plan = { &row, request.ticket, authorized, meta[7], count, count ? demands : NULL };
    if (!why)
        why = rl_pix1_convert(&link, &plan, &job);
    rl_pix1_set *set = NULL;
    if (!why)
        why = rl_pix1_resolve(&job, &set);
    if (why)
        fprintf(stderr, "PIXISSUE_STOP %s\n", why);
    CHECK(!why && set);
    const rl_pix1_inputs *sealed = rl_pix1_projection(set);
    CHECK(sealed && sealed->source.range_count == count);
    for (unsigned i = 0; i < count; ++i) {
        const rl_pix1_range *r = rl_pix1_at(set, i + 1);
        const rl_pix1_span *expected = &spans[2 + i];
        CHECK(r && r->addr == expected->address && r->bytes == expected->bytes);
        CHECK(!memcmp(r->copy, words + (expected->address - addr) / 4, r->bytes));
    }
    rl_pix1_fixture f = { .link = &link, .inputs = sealed, .owner = &owner, .draw = &draw, .cancelled = &cancelled };
    why = rl_pix1_vk(&f);
    rl_pix1_release(set);
    if (why)
        fprintf(stderr, "PIXISSUE_STOP %s\n", why);
    CHECK(!why && submits == 1 && waits == 1 && invalidations == 2);
    CHECK(rl_orbis_agc_read(base, seen, sizeof seen));
    uint32_t color = count ? 0xff0000ff : 0;
    for (unsigned i = 0; i < 4096; ++i)
        CHECK(seen[i] == (i % 64 + i / 64 < 63 ? color : seed[i]));
    fprintf(stderr, "PIXISSUE_EXACT %s %u 4096\n", module, count);
    orbis_ci_test_device(NULL);
    rl_orbis_pm4_free(p);
}

TEST(orbis_pix_issue_empty) { issue_triangle("empty.meta", "empty.spv", 0, 0); }
TEST(orbis_pix_issue_direct) { issue_triangle("direct.meta", "direct.spv", 1, 1); }
TEST(orbis_pix_issue_hop) { issue_triangle("hop.meta", "hop.spv", 2, 3); }
