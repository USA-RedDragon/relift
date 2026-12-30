static unsigned draw_path_reads;
static unsigned skipped_evaluations;

static bool skipped_sampler(uint32_t id, const void *data,
                            bool (*read_word)(const void *, uint32_t, uint32_t *), uint32_t *out)
{
    skipped_evaluations++;
    return read_word(data, id, out);
}

static bool draw_path_poison(uint64_t address, void *dst, size_t bytes)
{
    if (address == BASE && bytes == 32) {
        draw_path_reads++;
        return false;
    }
    return read_mem(address, dst, bytes);
}

TEST(pm4_pixel_draw_path)
{
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    const rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->ordered_memory = true;
    p->read = draw_path_poison;
    uint32_t user[] = { BASE, 0, 1 }, flat[128], count = 0;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, user, 3));
    rl_orbis_draw_test tests[] = { { 3, 0, 1 }, { 33, 0, 1 }, { 3, 2, 0 } };
    const rl_orbis_draw_path path = { tests, 3 };
    const rl_orbis_pixel_load load = { .root = 1, .words = 8, .guard = UINT32_MAX, .value = 1, .equal = 1 };
    const rl_orbis_graphics ps = { .stage = 1, .wave_size = 64, .user_sgprs = 3, .requirements = RL_ORBIS_PS_ARITHMETIC,
        .pixel_paths = &path, .pixel_path_count = 1, .pixel_loads = &load, .pixel_load_count = 1 };
    rl_orbis_indirect record = { .version = 7, .load_count = 1,
        .samples = { { .dimension = 1, .inline_sampler = { 8 }, .path_id = 1 } } };
    const rl_orbis_graphics_pair pair = { .pixel = &ps, .pixel_snapshot_images = &record };
    rl_orbis_texture slot = { 0 };
    draw_path_reads = 0;
    CHECK(rl_orbis_pixel_snapshot(p, &packet, &draw, &pair, user, &slot, flat, &count));
    CHECK_EQ(count, 1);
    CHECK(slot.internal_zero);
    CHECK_EQ(draw_path_reads, 0);
    rl_orbis_graphics computed = ps;
    computed.pixel_eval = skipped_sampler;
    const rl_orbis_graphics_pair inactive = { .pixel = &computed, .pixel_snapshot_images = &record };
    const uint32_t image[8] = { 0x80000002u, 34, 35, 36, 37, 38, 39, 40 };
    record.samples[0].image_sgpr = UINT32_MAX;
    record.samples[0].image_ids = &image;
    record.samples[0].computed_sampler = true;
    record.samples[0].inline_sampler[0] = 0x80000001u;
    skipped_evaluations = 0;
    CHECK(rl_orbis_pixel_snapshot(p, &packet, &draw, &inactive, user, &slot, flat, &count));
    CHECK(slot.internal_zero);
    CHECK_EQ(skipped_evaluations, 0);
    CHECK_EQ(draw_path_reads, 0);
    record.samples[0].image_sgpr = 0;
    record.samples[0].image_ids = NULL;
    record.samples[0].computed_sampler = false;
    record.samples[0].inline_sampler[0] = 8;
    record.samples[0].path_id = 2;
    CHECK(!rl_orbis_pixel_snapshot(p, &packet, &draw, &pair, user, &slot, flat, &count));
    CHECK(strstr(p->error, "PS snapshot image draw path"));
    p->error[0] = p->detail[0] = 0;
    user[2] = 0;
    CHECK(!rl_orbis_pixel_loads(p, &packet, &draw, &ps, user, flat));
    CHECK(strstr(p->error, "PS scalar draw path"));
    CHECK_EQ(draw_path_reads, 0);
    p->error[0] = p->detail[0] = 0;
    tests[1].source = 2;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(BASE, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    CHECK(!rl_orbis_pixel_loads(p, &packet, &draw, &ps, user, flat));
    CHECK(strstr(p->error, "PS scalar values unreadable"));
    CHECK_EQ(draw_path_reads, 1);
    rl_orbis_pm4_free(p);
}
