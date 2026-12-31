/** @brief Included in fast_draw.c so the private log never escapes the
 * raster transaction. Inputs and targets come only from prior grants. */
const char *rl_fast_unit_store(rl_ps_ownership mode, const rl_fast_unit_draw_input *unit,
                               const rl_fast_inputs *in, const rl_fast_store_plan *plan,
                               const rl_ps_draw_range ranges[3])
{
    if (mode != RL_PS_ISOLATED_FIXTURE || !unit || !unit->match || !unit->match->pin ||
        unit->match->pin->adapter != RL_FAST_UNIT_STORE ||
        !in || in->count != 1 || !in->cancelled || !plan || !ranges)
        return "FAST store unit";
    const uint32_t *values = unit->match->start.values;
    uint64_t table = values[3] | ((uint64_t)values[4] << 32);
    if (in->span[0].addr != table || in->span[0].bytes != 16 || ranges[0].target || ranges[0].addr != table ||
        ranges[0].bytes != 16 || !ranges[1].target || !ranges[2].target || ranges[2].addr != plan->picture)
        return "FAST store table grants";
    if (plan->waves != 1 || plan->capacity != 1 || plan->mask[0] != 1 || plan->mask[1])
        return "FAST store participants";
    rl_fast_pair pair;
    const char *why = rl_fast_unit_pair(unit, NULL, &pair);
    if (why)
        return why;
    if (plan->bytes != (size_t)pair.width * pair.height * 4)
        return "FAST store picture size";
    rl_fast_store_owner *owner = NULL;
    why = rl_fast_store_begin(&owner, mode, plan, ranges, 3);
    if (why)
        return why;
    uint8_t *seed = malloc(plan->bytes);
    rl_fast_target target = { seed, plan->bytes, true, true };
    rl_fast_pixels pixels = { 0 };
    uint32_t tail[RL_FAST_STORE_TAIL];
    if (!seed || !rl_orbis_agc_read(plan->picture, seed, plan->bytes))
        why = "FAST store picture seed";
    else
        why = draw_private(unit, NULL, &unit->raster, in, &target, &pixels, tail);
    const char *finish = rl_fast_store_finish(&owner, !why, in->cancelled, why ? NULL : tail,
                                              RL_FAST_STORE_TAIL, pixels.pixels, pixels.bytes);
    free(pixels.pixels);
    free(seed);
    return why ? why : finish;
}
