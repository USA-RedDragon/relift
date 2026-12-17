#include "wii_ax.h"
#include "hollywood.h"

enum {
    AX_SAMPLES = 96,
    AX_REMOTE_SAMPLES = 18,
    AX_PLANE_BYTES = 4 * AX_SAMPLES,
    AX_REGULAR_BUSES = 12,
    AX_BUSES = 20,
};

static uint32_t address(const uint16_t *words)
{
    return (uint32_t)words[0] << 16 | words[1];
}

static uint16_t read16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] << 8 | p[1]);
}

static uint32_t read32(const uint8_t *p)
{
    return (uint32_t)read16(p) << 16 | read16(p + 2);
}

static int32_t signed32(uint32_t bits)
{
    return bits <= INT32_MAX ? (int32_t)bits : -1 - (int32_t)(UINT32_MAX - bits);
}

static void start(rl_wii_ax *ax)
{
    if (!ax->initialized) {
        ax->main_volume = 0x8000;
        for (unsigned i = 0; i < 3; ++i)
            ax->aux_volume[i] = 0x8000;
        ax->initialized = true;
    }
}

static bool setup(rl_gc *m, rl_wii_ax *ax, uint32_t addr)
{
    const uint8_t *p = rl_gc_ram(m, addr, 6 * AX_BUSES);
    if (!p)
        return false;
    for (unsigned bus = 0; bus < AX_BUSES; ++bus, p += 6) {
        uint32_t value = read32(p);
        uint32_t delta = read16(p + 4);
        if (!value)
            delta = 0;
        else if (delta & 0x8000)
            delta -= 0x10000;
        unsigned count = bus < AX_REGULAR_BUSES ? AX_SAMPLES : AX_REMOTE_SAMPLES;
        for (unsigned i = 0; i < count; ++i, value += delta)
            ax->bus[bus][i] = signed32(value);
    }
    return true;
}

static bool add_lr(rl_gc *m, rl_wii_ax *ax, unsigned op, uint32_t addr)
{
    const uint8_t *p = rl_gc_ram(m, addr, op == 3 ? 2 * AX_PLANE_BYTES : AX_PLANE_BYTES);
    if (!p)
        return false;
    for (unsigned i = 0; i < AX_SAMPLES; ++i, p += 4) {
        uint32_t left = read32(p);
        uint32_t right = op == 3 ? read32(p + AX_PLANE_BYTES) : left;
        ax->bus[0][i] = signed32((uint32_t)ax->bus[0][i] + (op == 2 ? 0u - left : left));
        ax->bus[1][i] = signed32((uint32_t)ax->bus[1][i] + (op == 3 ? 0u - right : right));
    }
    return true;
}

static void write16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)value;
}

static void upload(uint8_t *p, const int32_t *samples)
{
    for (unsigned i = 0; i < AX_SAMPLES; ++i, p += 4) {
        uint32_t bits = (uint32_t)samples[i];
        write16(p, (uint16_t)(bits >> 16));
        write16(p + 2, (uint16_t)bits);
    }
}

/* The first sample already advances one step, and the last is at target. */
static uint16_t volume_at(uint16_t last, uint16_t target, unsigned sample)
{
    unsigned advance = sample + 1;
    return (uint16_t)((last * (AX_SAMPLES - advance) + target * advance) / AX_SAMPLES);
}

static int64_t q15(int32_t sample, uint16_t volume)
{
    int64_t product = (int64_t)sample * volume;
    /* Round toward negative infinity, as in a signed DSP shift. */
    return (product < 0 ? product - 32767 : product) / 32768;
}

static void mix_plane(int32_t *out, const uint8_t *in, uint16_t last, uint16_t volume, int32_t *scratch)
{
    for (unsigned i = 0; i < AX_SAMPLES; ++i, in += 4) {
        int32_t sample = signed32(read32(in));
        if (scratch)
            scratch[i] = sample;
        int64_t gain = q15(sample, volume_at(last, volume, i));
        out[i] = signed32((uint32_t)out[i] + (uint32_t)gain);
    }
}

static bool mix_aux(rl_gc *m, rl_wii_ax *ax, unsigned aux, const uint16_t *args)
{
    uint32_t send_addr = address(args + 1);
    uint8_t *send = send_addr ? rl_gc_ram(m, send_addr, 3 * AX_PLANE_BYTES) : NULL;
    const uint8_t *ret = rl_gc_ram(m, address(args + 3), 3 * AX_PLANE_BYTES);
    if ((send_addr && !send) || !ret)
        return false;
    start(ax);
    if (send) {
        for (unsigned ch = 0; ch < 3; ++ch)
            upload(send + ch * AX_PLANE_BYTES, ax->bus[3 + 3 * aux + ch]);
    }
    for (unsigned ch = 0; ch < 3; ++ch)
        mix_plane(ax->bus[ch], ret + ch * AX_PLANE_BYTES, ax->aux_volume[aux], args[0], NULL);
    ax->aux_volume[aux] = args[0];
    return true;
}

static bool mix_lrsc(rl_gc *m, rl_wii_ax *ax, unsigned aux, const uint16_t *args)
{
    uint8_t *send_lrs = rl_gc_ram(m, address(args + 1), 3 * AX_PLANE_BYTES);
    uint8_t *send_c = rl_gc_ram(m, address(args + 3), AX_PLANE_BYTES);
    if (!send_lrs || !send_c)
        return false;
    const uint8_t *ret[4];
    for (unsigned i = 0; i < 4; ++i) {
        ret[i] = rl_gc_ram(m, address(args + 5 + 2 * i), AX_PLANE_BYTES);
        if (!ret[i])
            return false;
    }
    start(ax);
    unsigned aux_left = 3 + 3 * aux;
    for (unsigned ch = 0; ch < 3; ++ch)
        upload(send_lrs + ch * AX_PLANE_BYTES, ax->bus[aux_left + ch]);
    upload(send_c, ax->bus[10 + aux]);
    const unsigned destination[] = { 0, 1, 2, 9 };
    /* The fourth return remains in the selected AUX left scratch plane. */
    for (unsigned i = 0; i < 4; ++i)
        mix_plane(ax->bus[destination[i]], ret[i], ax->aux_volume[aux], args[0], ax->bus[aux_left]);
    ax->aux_volume[aux] = args[0];
    return true;
}

static bool compress(rl_gc *m, rl_wii_ax *ax, const uint16_t *args)
{
    int32_t threshold = args[0];
    bool attack = false;
    for (unsigned ch = 0; ch < 2 && !attack; ++ch) {
        for (unsigned i = 0; i < AX_SAMPLES; ++i) {
            int32_t sample = ax->bus[ch][i];
            if (sample > threshold || sample < -threshold) {
                attack = true;
                break;
            }
        }
    }
    if (!attack && !ax->release) {
        start(ax);
        return true;
    }
    uint16_t next = attack ? args[1] : ax->release - 1;
    unsigned frame = attack ? ax->release : 11u + next;
    uint64_t addr = (uint64_t)address(args + 2) + frame * (2 * AX_SAMPLES);
    if (addr > UINT32_MAX)
        return false;
    const uint8_t *curve = rl_gc_ram(m, (uint32_t)addr, 2 * AX_SAMPLES);
    if (!curve)
        return false;
    for (unsigned i = 0; i < AX_SAMPLES; ++i) {
        uint16_t gain = read16(curve + 2 * i);
        for (unsigned ch = 0; ch < 2; ++ch)
            ax->bus[ch][i] = signed32((uint32_t)q15(ax->bus[ch][i], gain));
    }
    start(ax);
    ax->release = next;
    return true;
}

static int16_t pcm16(int64_t sample)
{
    if (sample > INT16_MAX)
        return INT16_MAX;
    if (sample < INT16_MIN)
        return INT16_MIN;
    return (int16_t)sample;
}

static bool render_main(rl_gc *m, rl_wii_ax *ax, const uint16_t *args, bool dpl2)
{
    uint8_t *surround = rl_gc_ram(m, address(args + 1), (dpl2 ? 2 : 1) * AX_PLANE_BYTES);
    uint8_t *stereo = rl_gc_ram(m, address(args + 3), 4 * AX_SAMPLES);
    if (!surround || !stereo)
        return false;
    start(ax);
    upload(surround, ax->bus[2]);
    if (dpl2)
        upload(surround + AX_PLANE_BYTES, ax->bus[9]);
    for (unsigned i = 0; i < AX_SAMPLES; ++i, stereo += 4) {
        uint16_t gain = volume_at(ax->main_volume, args[0], i);
        int16_t left = pcm16(q15(ax->bus[0][i], gain));
        int16_t right = pcm16(q15(ax->bus[1][i], gain));
        ax->bus[0][i] = left;
        ax->bus[1][i] = right;
        write16(stereo, (uint16_t)right);
        write16(stereo + 2, (uint16_t)left);
    }
    ax->main_volume = args[0];
    ++ax->syncs;
    return true;
}

static bool render_remotes(rl_gc *m, rl_wii_ax *ax, const uint16_t *args)
{
    uint8_t *out[4];
    for (unsigned i = 0; i < 4; ++i) {
        out[i] = rl_gc_ram(m, address(args + 2 * i), 2 * AX_REMOTE_SAMPLES);
        if (!out[i])
            return false;
    }
    for (unsigned i = 0; i < 4; ++i) {
        const int32_t *in = ax->bus[AX_REGULAR_BUSES + 2 * i];
        for (unsigned j = 0; j < AX_REMOTE_SAMPLES; ++j)
            write16(out[i] + 2 * j, (uint16_t)pcm16(in[j]));
    }
    start(ax);
    return true;
}

bool rl_wii_ax_command(rl_gc *m, rl_wii_ax *ax, unsigned op, const uint16_t *args, unsigned words)
{
    static const uint8_t lengths[] = { 2, 2, 2, 2, 0, 5, 5, 5, 13, 13, 4, 5, 5, 8 };
    if (!m || !ax || !args || op >= sizeof lengths || !lengths[op] || words < lengths[op])
        return false;
    bool ok;
    switch (op) {
    case 0:
        ok = setup(m, ax, address(args));
        break;
    case 1:
    case 2:
    case 3:
        ok = add_lr(m, ax, op, address(args));
        break;
    case 5:
    case 6:
    case 7:
        return mix_aux(m, ax, op - 5, args);
    case 8:
    case 9:
        return mix_lrsc(m, ax, op - 8, args);
    case 10:
        return compress(m, ax, args);
    case 11:
    case 12:
        return render_main(m, ax, args, op == 12);
    case 13:
        return render_remotes(m, ax, args);
    default:
        return false;
    }
    if (ok)
        start(ax);
    return ok;
}
