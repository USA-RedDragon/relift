/** @brief Test-only storage for the authored PixelBinding fixture. Keep the
 * separate source words, row, module and these copies alive through retirement. */
typedef struct {
    rl_fast_ps_pin pin;
    uint32_t header[48], payload[2048], code[2048];
} pair_fixture;

/** @brief Only for the identical fixed test layout emitted by the stage test,
 * not a parser for arbitrary AGC records. The caller supplies the SPIR-V. */
static bool bind_fixture(rl_fast_pair_input *d, rl_orbis_graphics *ps, pair_fixture *f,
                         const uint32_t *raw, size_t words)
{
    if (!raw || words < 48 || raw[16] != 192 || raw[17] % 4 || raw[17] < 24 || raw[17] > 8192)
        return false;
    size_t n = raw[17] / 4, body = n - 2;
    if (words != 48 + n + body || raw[33] > 1 || raw[29] != raw[31] || raw[31] != raw[33] * 2)
        return false;
    f->pin = (rl_fast_ps_pin){ps, {raw, 48}, {raw + 48, n}, {raw + 48 + n, body}};
    memcpy(f->header, raw, sizeof f->header);
    memcpy(f->payload, f->pin.payload.data, n * 4);
    memcpy(f->code, f->pin.reachable.data, body * 4);
    ps->code = f->code;
    ps->code_bytes = body * 4;
    ps->stage = 1;
    ps->wave_size = 64;
    ps->color_format = raw[27];
    ps->rsrc1_mode = raw[41];
    ps->ps_input_addr = raw[31];
    ps->requirements = raw[33] ? RL_ORBIS_PS_FLAT_PARAM0 : RL_ORBIS_PS_NO_LIVE_INPUTS;
    d->version = RL_FAST_PAIR_VERSION;
    d->profile = RL_FAST_PS_CATALOG;
    d->pixel = ps;
    d->pixel_count = 1;
    d->pins = &f->pin;
    d->pin_count = 1;
    d->header = (rl_fast_words){f->header, 48};
    d->original = (rl_fast_words){f->payload, n};
    d->rsrc1 = raw[41];
    d->rsrc2 = raw[43];
    d->input_addr = raw[31];
    d->input_ena = raw[29];
    d->baryc = raw[35];
    d->input_count = raw[33];
    d->input_written = raw[33];
    d->controls[0] = raw[33] << 10;
    return true;
}
