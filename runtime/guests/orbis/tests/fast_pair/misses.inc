#define BAD(change, reason) do { \
    rl_fast_candidate saved_c = c; \
    rl_fast_match saved_m = m; \
    rl_orbis_graphics saved_ps = ps; \
    rl_fast_pair_input saved_d = d; \
    change; \
    refusal(&m, &d, reason, #change); \
    d = saved_d; ps = saved_ps; m = saved_m; c = saved_c; \
} while (0)

static void refusal(const rl_fast_match *match, const rl_fast_pair_input *input, const char *why, const char *what)
{
    rl_fast_pair result;
    unsigned char before[sizeof result];
    memset(&result, 0xa5, sizeof result);
    memcpy(before, &result, sizeof result);
    const char *stop = rl_orbis_fast_pair(match, input, &result);
    if (!stop || strcmp(stop, why) || memcmp(before, &result, sizeof result)) {
        fprintf(stderr, "PAIR miss %s: expected %s got %s\n", what, why, stop ? stop : "accept");
        exit(1);
    }
}

static rl_fast_pair checked(const rl_fast_match *match, const rl_fast_pair_input *input)
{
    rl_fast_pair result;
    const char *stop = rl_orbis_fast_pair(match, input, &result);
    if (stop) {
        fprintf(stderr, "PAIR positive: %s\n", stop);
        exit(1);
    }
    REQUIRE(result.variant == match->variant && result.candidate == match->candidate);
    REQUIRE(result.pixel == input->pixel && result.reader.data == match->candidate->reader.data);
    REQUIRE(result.fragment.data == input->pixel->spv && result.count == input->input_count);
    REQUIRE((input->profile == RL_FAST_PS_CATALOG) == (result.pin != NULL));
    if (result.pin)
        REQUIRE(result.pin->pixel == input->pixel);
    return result;
}

static uint32_t *decoration(uint32_t *module, size_t words, unsigned kind)
{
    for (size_t at = 5; at < words; at += module[at] >> 16) {
        REQUIRE(module[at] >> 16);
        if (module[at] == (4u << 16 | 71u) && module[at + 2] == kind)
            return &module[at + 3];
    }
    exit(1);
}

static bool unexpected_eval(uint32_t id, const void *user, bool (*read_word)(const void *, uint32_t, uint32_t *),
                            uint32_t *out)
{
    return read_word(user, id, out);
}

static void misses(rl_fast_candidate c, rl_orbis_graphics ps, rl_fast_pair_input d,
                   uint32_t *reader, uint32_t *fragment)
{
    rl_fast_match m = *d.match;
    m.candidate = &c;
    m.variant = &c.variants[0];
    d.match = &m;
    d.candidate = &c;
    d.variant = m.variant;
    d.pixel = &ps;
    rl_fast_ps_pin pins[2] = {0};
    if (d.pins) {
        pins[0] = *d.pins;
        pins[0].pixel = &ps;
        pins[1] = pins[0];
        d.pins = pins;
    }
    checked(&m, &d);
    if (d.clip) {
        BAD(d.clip_distance = 0, "clip device");
        BAD(d.max_outputs = 4 * d.input_count + (d.clip == 1 ? 4 : 7), "FAST maxVertexOutputComponents");
        BAD(d.max_clip = d.clip == 1 ? 0 : 3, "clip device");
        BAD(d.max_combined = d.clip == 1 ? 0 : 3, "clip device");
        BAD(d.clip = 0, "clip");
        BAD(c.vs_out_cntl |= 0x100, "clip");
        BAD(c.link_key[1] = 3, "clip");
        BAD(m.launch.pos_format = 4, "clip");
        BAD(c.pos_format = 4, "clip");
        BAD(c.publication_words -= 512, "ABI");
        BAD((c.link_key[1] = d.clip = 3, c.vs_out_cntl = 0x400003), "clip");
        bool mutated = false;
        for (size_t at = 5; at < c.reader.count; at += reader[at] >> 16) {
            if (reader[at] == (2u << 16 | 17u) && reader[at + 1] == 32) {
                reader[at + 1] = 1;
                refusal(&m, &d, "incomplete interface", "missing ClipDistance capability");
                reader[at + 1] = 32;
                mutated = true;
            }
        }
        REQUIRE(mutated);
        BAD((c.link_key[1] = d.clip = d.clip == 1 ? 15 : 1, c.vs_out_cntl = 0x400000 | d.clip,
             d.max_outputs = 8 + 4 * d.input_count), "clip array");
    }
    if (d.input_count == 32) {
        BAD(d.version ^= 1, "schema");
        BAD(d.complete ^= 1, "schema");
        BAD(d.unknown ^= 1, "schema");
        BAD(d.match = NULL, "identity");
        BAD(d.pixel = NULL, "identity");
        BAD(d.variant = NULL, "identity");
        BAD(d.candidate = NULL, "identity");
        BAD(d.reader.data = NULL, "identity");
        BAD(d.reader.count ^= 1, "identity");
        BAD(d.fragment.data = NULL, "identity");
        BAD(d.fragment.count ^= 1, "identity");
        BAD(d.pixel_count ^= 1, "identity");
        BAD(ps.spv_bytes -= 4, "identity");
        BAD(c.version ^= 1, "geometry");
        BAD(c.stage ^= 1, "geometry");
        BAD(c.wave_size ^= 1, "geometry");
        BAD(c.variants[0].waves ^= 1, "geometry");
        BAD(m.launch.stages ^= 1, "geometry");
        BAD(m.launch.primitive ^= 1, "geometry");
        BAD(m.launch.count ^= 1, "geometry");
        BAD(m.launch.instances ^= 1, "geometry");
        BAD(m.launch.out_primitive ^= 1, "geometry");
        BAD(m.launch.idx_format ^= 1, "geometry");
        BAD(m.launch.pos_format ^= 1, "geometry");
        BAD(m.launch.out_config ^= 1, "geometry");
        BAD(c.idx_format ^= 1, "geometry");
        BAD(c.out_config ^= 1, "geometry");
        BAD(m.launch.wave_size ^= 1, "geometry");
        BAD(c.pos_format ^= 1, "clip");
        BAD(c.vs_out_cntl ^= 1, "clip");
        BAD(c.link_key[1] ^= 1, "clip");
        BAD(d.clip ^= 1, "clip");
        BAD(d.topology ^= 1, "triangle order");
        BAD(d.reversed ^= 1, "triangle order");
        BAD(d.restart ^= 1, "triangle order");
        BAD(d.base_vertex ^= 1, "triangle order");
        BAD(d.first_index ^= 1, "triangle order");
        BAD(d.first_instance ^= 1, "triangle order");
        BAD(d.primitive_id ^= 1, "primitive ID");
        BAD(d.samples ^= 1, "samples");
        BAD(d.sample_mask ^= 1, "samples");
        BAD(d.sample_shading ^= 1, "samples");
        BAD(d.alpha_to_coverage ^= 1, "samples");
        BAD(d.effects ^= 1, "effects");
        BAD(d.queries ^= 1, "effects");
        BAD(d.streamout ^= 1, "effects");
        BAD(d.predication ^= 1, "effects");
        BAD(d.logic_op ^= 1, "effects");
        BAD(d.raster.provoking_last = !d.raster.provoking_last, "provoking vertex");
        BAD(d.raster.clockwise = !d.raster.clockwise, "winding");
        BAD(d.raster.cull_front = !d.raster.cull_front, "culling");
        BAD(d.raster.cull_back = !d.raster.cull_back, "culling");
        BAD(d.raster.viewport_enabled = !d.raster.viewport_enabled, "viewport");
        BAD(d.raster.w0_format = !d.raster.w0_format, "viewport");
        BAD(d.raster.x = !d.raster.x, "viewport");
        BAD(d.raster.y = !d.raster.y, "viewport");
        BAD(d.raster.width = !d.raster.width, "viewport");
        BAD(d.raster.height = !d.raster.height, "viewport");
        BAD(d.raster.min_depth = !d.raster.min_depth, "viewport");
        BAD(d.raster.max_depth = !d.raster.max_depth, "viewport");
        BAD(d.viewport_index ^= 1, "viewport");
        BAD(d.raster.left = !d.raster.left, "scissor");
        BAD(d.raster.top = !d.raster.top, "scissor");
        BAD(d.raster.right = !d.raster.right, "scissor");
        BAD(d.raster.bottom = !d.raster.bottom, "scissor");
        BAD(d.raster.dx_clip = !d.raster.dx_clip, "raster");
        BAD(d.raster.wireframe = !d.raster.wireframe, "raster");
        BAD(d.raster.discard = !d.raster.discard, "raster");
        BAD(d.raster.depth_clamp = !d.raster.depth_clamp, "raster");
        BAD(d.raster.bias_slope = !d.raster.bias_slope, "raster");
        BAD(d.raster.bias_constant = !d.raster.bias_constant, "raster");
        BAD(d.vrs ^= 1, "raster");
        BAD(d.depth ^= 1, "depth");
        BAD(d.stencil ^= 1, "depth");
        BAD(d.depth_format ^= 1, "depth");
        BAD(ps.depth_format ^= 1, "depth");
        BAD(d.colors ^= 1, "color");
        BAD(d.color_format ^= 1, "color");
        BAD(d.target_mask ^= 1, "color");
        BAD(d.shader_mask ^= 1, "color");
        BAD(d.unorm8 ^= 1, "color");
        BAD(d.blend ^= 1, "color");
        BAD(d.srgb ^= 1, "color");
        BAD(d.swap_rb ^= 1, "color");
        BAD(d.layer ^= 1, "color");
        BAD(ps.color_format ^= 1, "color");
        BAD(ps.shader_mask ^= 1, "color");
        BAD(d.rsrc1 ^= 1, "pixel launch");
        BAD(d.rsrc2 ^= 1, "pixel launch");
        BAD(d.input_addr ^= 1, "pixel launch");
        BAD(d.input_ena ^= 1, "pixel launch");
        BAD(d.baryc ^= 1, "pixel launch");
        BAD(ps.stage ^= 1, "pixel launch");
        BAD(ps.wave_size ^= 1, "pixel launch");
        BAD(ps.user_sgprs ^= 1, "pixel launch");
        BAD(ps.rsrc1_mode ^= 1, "pixel launch");
        BAD(ps.ps_input_addr ^= 1, "pixel launch");
        BAD(ps.dx10_clamp_key ^= 1, "pixel launch");
        BAD(ps.pixel_store = !ps.pixel_store, "PS side effects");
        BAD(ps.write_count ^= 1, "PS side effects");
        BAD(ps.pixel_load_count ^= 1, "PS side effects");
        BAD(ps.pixel_predicate_count ^= 1, "PS side effects");
        BAD(ps.pixel_path_count ^= 1, "PS side effects");
        BAD(ps.logexp_abi ^= 1, "PS side effects");
        BAD(ps.packed_inputs ^= 1, "PS side effects");
        BAD(ps.depth_compare_sample = !ps.depth_compare_sample, "PS side effects");
        BAD(ps.unit_depth_samples = !ps.unit_depth_samples, "PS side effects");
        BAD(ps.texture_explicit_lod = !ps.texture_explicit_lod, "PS side effects");
        BAD(ps.local_native_center = !ps.local_native_center, "PS side effects");
        BAD(ps.store_pair ^= 1, "PS side effects");
        BAD(ps.store_offset ^= 1, "PS side effects");
        BAD(ps.raw_pair ^= 1, "PS side effects");
        BAD(ps.formatted_fetch ^= 1, "PS side effects");
        BAD(ps.raw_quads ^= 1, "PS side effects");
        BAD(ps.multiplier.user_pair ^= 1, "PS side effects");
        BAD(ps.typed_end[7] ^= 1, "PS side effects");
        BAD(ps.ngg_wide[6] ^= 1, "PS side effects");
        BAD(ps.raw_extra[6][4] ^= 1, "PS side effects");
        BAD(ps.requirements ^= 1, "PS flags");
        BAD(d.width++, "viewport");
        BAD(d.height++, "viewport");
        BAD(ps.raw_base_lshift++, "PS side effects");
        BAD(ps.raw_size_word++, "PS side effects");
        BAD(ps.raw_size_lshift++, "PS side effects");
        BAD(ps.raw_size_rshift++, "PS side effects");
        BAD(ps.multiplier.pointer_offset++, "PS side effects");
        BAD(ps.multiplier.value_offset++, "PS side effects");
        BAD(ps.param_spv = reader, "PS side effects");
        BAD(ps.param_spv_bytes++, "PS side effects");
        BAD(ps.param_error = "unavailable", "PS side effects");
        BAD(ps.rect_param_spv = reader, "PS side effects");
        BAD(ps.rect_param_spv_bytes++, "PS side effects");
        BAD(ps.rect_param_error = "unavailable", "PS side effects");
        BAD(ps.writes[0].sgpr++, "PS side effects");
        BAD(ps.writes[1].binding++, "PS side effects");
        BAD(ps.writes[0].op++, "PS side effects");
        BAD(ps.writes[0].width++, "PS side effects");
        BAD(ps.writes[0].dim++, "PS side effects");
        rl_orbis_checked_pixel checked_pixel = {0};
        rl_orbis_trig_bank bank = {0};
        rl_orbis_vertex_tables tables = {0};
        rl_orbis_pixel_load load = {0};
        rl_orbis_pixel_predicate predicate = {0};
        rl_orbis_draw_path path = {0};
        BAD(ps.checked = &checked_pixel, "PS side effects");
        BAD(ps.trig = &bank, "PS side effects");
        BAD(ps.tables = &tables, "PS side effects");
        BAD(ps.pixel_loads = &load, "PS side effects");
        BAD(ps.pixel_predicates = &predicate, "PS side effects");
        BAD(ps.pixel_paths = &path, "PS side effects");
        BAD(ps.pixel_eval = unexpected_eval, "PS side effects");
        BAD(ps.code = reader, "PS flags");
        BAD(ps.code_bytes = 4, "PS flags");
        BAD(d.original.data = reader, "PS flags");
        BAD(d.original.count = 1, "PS flags");
        BAD(d.profile = 0, "PS flags");
        BAD(d.input_count ^= 1, "input count");
        BAD(d.input_written ^= 1, "input count");
        BAD(c.publication_abi ^= 1, "ABI");
        BAD(c.link_key[0] ^= 1, "ABI");
        BAD(c.scratch_words ^= 1, "ABI");
        BAD(c.publication_words ^= 1, "ABI");
        BAD(c.link_key[2] = 33, "link count");
        BAD(c.link_key[5] = 33, "link count");
        BAD(d.max_outputs = 131, "FAST maxVertexOutputComponents");
        BAD(d.max_inputs = 127, "device");
        BAD(c.link_key[6] ^= 1, "FLAT_SHADE");
        BAD(ps.flat_params ^= 1, "FLAT_SHADE");
        BAD(c.link_key[3] ^= 1, "channels");
        BAD(c.link_key[4] ^= 1, "channels");
        BAD(c.link_key[7] ^= 1, "channels");
        BAD(c.link_key[8] ^= 1, "channels");
        BAD(c.link_extension[0] ^= 1, "channels");
        BAD(c.link_extension[1] ^= 1, "channels");
        BAD(c.link_extension[2] ^= 1, "channels");
        BAD(c.link_extension[3] ^= 1, "channels");
        BAD(ps.param_channels[3] ^= 1, "channels");
        BAD(d.variant = &c.variants[1], "identity");
        BAD(d.controls[31] |= 32, "DEFAULT_VAL");
        BAD(d.controls[0] |= 256, "DEFAULT_VAL");
        BAD(d.controls[0] |= 1u << 19, "input mode");
        BAD(d.controls[31] ^= 1024, "FLAT_SHADE");
        BAD(d.controls[0] ^= 1, "OFFSET");
        BAD(c.link_extension[1] ^= 1u << 28, "channels");
        BAD(c.link_extension[3] ^= 1u << 28, "channels");
        BAD(d.topology = RL_ORBIS_PRIM_TRIANGLE_STRIP, "triangle order");
        uint32_t *location = decoration(fragment, ps.spv_bytes / 4, 30);
        uint32_t saved = *location;
        *location = 32;
        refusal(&m, &d, "location", "unknown fragment location");
        *location = saved;
    } else if (d.profile == RL_FAST_PS_CATALOG) {
        BAD(d.version = 1, "schema");
        BAD(d.pixel_count = 2, "identity");
        BAD(d.pin_count = 2, "PS duplicate");
        BAD(d.pin_count = 0, "PS pins");
        BAD(d.pin_count = 1025, "PS pins");
        BAD(d.pins = NULL, "PS pins");
        BAD(d.original.count--, "PS extent");
        BAD(d.original.count = 2049, "PS extent");
        BAD(d.header.count--, "PS header");
        BAD(d.header.data = NULL, "PS header");
        BAD(d.rsrc1 ^= 1, "pixel launch");
        BAD(d.rsrc2 ^= 1, "pixel launch");
        BAD(d.input_ena ^= 1, "pixel launch");
        BAD(d.input_addr ^= 2, "pixel launch");
        BAD(ps.ps_input_addr ^= 2, "pixel launch");
        BAD((d.input_ena ^= 2, d.input_addr ^= 2, ps.ps_input_addr ^= 2), "pixel launch");
        BAD(ps.code_bytes -= 4, "PS code");
        BAD(d.int64 = 0, "PS capability");
        BAD(d.controls[1] = 1, "undeclared control");
        BAD(ps.requirements |= RL_ORBIS_PS_DISCARD, "PS flags");
        BAD(ps.param_channels[0] = 1, "channels");
        uint32_t altered[2048], header[1024];
        size_t n = ps.code_bytes / 4;
        memcpy(header, d.header.data, d.header.count * 4);
        header[d.header.count - 1] ^= 1;
        BAD(d.header.data = header, "PS original");
        memcpy(altered, d.original.data, d.original.count * 4);
        altered[d.original.count - 1] ^= 1;
        BAD(d.original.data = altered, "PS original");
        pins[1].payload.data = altered;
        d.pin_count = 2;
        REQUIRE(checked(&m, &d).pin == &pins[0]);
        d.original.data = altered;
        REQUIRE(checked(&m, &d).pin == &pins[1]);
        d.original = pins[0].payload;
        d.pin_count = 1;
        pins[1] = pins[0];
        pins[1].reachable.count--;
        BAD(d.pins = &pins[1], "PS code");
        pins[1] = pins[0];
        pins[1].pixel = NULL;
        BAD(d.pins = &pins[1], "PS row");
        pins[1] = pins[0];
        altered[d.original.count - 1] ^= 1;
        altered[n - 1] ^= 1;
        pins[1].reachable.data = altered;
        BAD((d.pins = &pins[1], ps.code = altered), "PS code");
        pins[1].payload.data = altered;
        BAD((d.pins = &pins[1], d.original.data = altered, ps.code = altered), "PS export");
        altered[n - 1] ^= 1;
        altered[n - 2] |= 255;
        BAD((d.pins = &pins[1], d.original.data = altered, ps.code = altered), "PS undefined source");
        altered[1] = 0;
        BAD((d.pins = &pins[1], d.original.data = altered, ps.code = altered), "PS instruction");
        BAD(d.fragment_atomics = 0, "PS capability");
        BAD(d.private_abi = 0, "PS capability");
        uint32_t *set = decoration(fragment, ps.spv_bytes / 4, 34);
        uint32_t *binding = decoration(fragment, ps.spv_bytes / 4, 33);
        uint32_t saved = *binding;
        *set = 0;
        *binding = 2;
        refusal(&m, &d, "descriptor collision", "fragment overlaps reader");
        *set = 1;
        *binding = saved;
        if (!d.input_count) {
            BAD(d.input_count = 1, "input count");
            BAD(c.link_extension[3] = 1, "channels");
        }
    }
    uint32_t *set = decoration(reader, c.reader.count, 34);
    uint32_t *binding = decoration(reader, c.reader.count, 33);
    *set = 1;
    refusal(&m, &d, "reader descriptor", "reader set");
    *set = 0;
    *binding = 3;
    refusal(&m, &d, "reader descriptor", "reader binding");
    *binding = 2;
    checked(&m, &d);
}
