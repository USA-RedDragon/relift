/** @file wii_ax_voice.c
 * @brief Wii AX parameter block decoding and voice rendering.
 */
#include "gc_int.h"
#include "wii_ax.h"
#include <stdlib.h>
#include <string.h>

/* PB offsets in words, in the expanded layout. Guest variants omit fields;
 * never cast RAM to a host structure or write across a missing wire field. */
enum {
    PB_LINK = 0, PB_SRC_TYPE = 4, PB_SRC_BANK = 5, PB_MIX_CTL = 6, PB_RUN = 8, PB_STREAM = 9,
    PB_MIX = 10, PB_ITD = 34, PB_DPOP = 41, PB_UPDATES = 53, PB_ENV = 58,
    PB_LOOP = 60, PB_FORMAT = 61, PB_START = 62, PB_END = 64, PB_CUR = 66,
    PB_COEF = 68, PB_GAIN = 84, PB_PRED = 85, PB_Y1 = 86, PB_Y2 = 87,
    PB_RATIO = 88, PB_FRAC = 90, PB_HIST = 91, PB_LOOP_PRED = 95,
    PB_LPF = 98, PB_BIQUAD = 102, PB_REMOTE = 112, PB_REMOTE_CTL = 113,
    PB_REMOTE_MIX = 114, PB_REMOTE_DPOP = 130, PB_REMOTE_FRAC = 138,
    PB_REMOTE_HIST = 139, PB_REMOTE_IIR = 143, PB_WORDS = RL_WII_AX_PB_WORDS,
    AX_MAX_VOICES = RL_WII_AX_MAX_VOICES, AX_SAMPLES = 96,
};

typedef struct pb_layout {
    bool updates, biquad;
} pb_layout;

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] << 8 | p[1]);
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static uint32_t pair(const uint16_t *w, unsigned i)
{
    return (uint32_t)w[i] << 16 | w[i + 1];
}

static void set_pair(uint16_t *w, unsigned i, uint32_t v)
{
    w[i] = (uint16_t)(v >> 16);
    w[i + 1] = (uint16_t)v;
}

static int32_t signed16(uint16_t w)
{
    return w <= INT16_MAX ? w : (int32_t)w - 65536;
}

enum {
    AX_SRC_BANKS = 3, AX_SRC_PHASES = 128, AX_SRC_TAPS = 4,
    AX_SRC_ROW_BYTES = AX_SRC_TAPS * 2, AX_SRC_BANK_BYTES = AX_SRC_PHASES * AX_SRC_ROW_BYTES,
};

void rl_wii_ax_load_disc_coef(rl_gc *m, const char *disc)
{
    static const char name[] = "dsp_coef.bin";
    m->dsp_coef_loaded = false;
    const char *sep = strrchr(disc, '/');
#if defined(_WIN32)
    const char *back = strrchr(disc, '\\');
    if (back && (!sep || back > sep))
        sep = back;
#endif
    size_t prefix = sep ? (size_t)(sep + 1 - disc) : 0;
    if (prefix > SIZE_MAX - sizeof name)
        return;
    char *path = malloc(prefix + sizeof name);
    if (!path)
        return;
    memcpy(path, disc, prefix);
    memcpy(path + prefix, name, sizeof name);
    rl_wii_ax_load_coef(m, path);
    free(path);
}

bool rl_wii_ax_load_coef(rl_gc *m, const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return false;
    uint8_t image[sizeof m->dsp_coef];
    bool exact = fread(image, 1, sizeof image, file) == sizeof image && fgetc(file) == EOF && !ferror(file);
    fclose(file);
    if (!exact)
        return false;
    for (unsigned row = 0; row < AX_SRC_BANKS * AX_SRC_BANK_BYTES; row += AX_SRC_ROW_BYTES) {
        int32_t sum = 0;
        for (unsigned i = 0; i < AX_SRC_TAPS; i++)
            sum += signed16(get16(image + row + i * 2));
        if (sum < 0x4000 || sum > 0xc000)
            return false;
    }
    memcpy(m->dsp_coef, image, sizeof image);
    m->dsp_coef_loaded = true;
    return true;
}

static int32_t sat16(int64_t v)
{
    return v > INT16_MAX ? INT16_MAX : v < INT16_MIN ? INT16_MIN : (int32_t)v;
}

/* Arithmetic right shift without implementation-defined negative shifts. */
static int64_t fixed_floor(int64_t v, unsigned bits)
{
    return v >= 0 ? v >> bits : -1 - ((-1 - v) >> bits);
}

static void add_wrap(int32_t *bus, int32_t sample)
{
    const uint32_t u = (uint32_t)*bus + (uint32_t)sample;
    *bus = u <= INT32_MAX ? (int32_t)u : -1 - (int32_t)(UINT32_MAX - u);
}

static bool select_layout(uint32_t hash, pb_layout *out)
{
    switch (hash) {
    case 0xfa450138:
    case 0x7699af32:
        *out = (pb_layout){true, false};
        return true;
    case 0xd9c4bf34:
    case 0xadbc06bd:
        *out = (pb_layout){false, false};
        return true;
    case 0x347112ba:
    case 0x4cc52064:
        *out = (pb_layout){false, true};
        return true;
    default:
        return false;
    }
}

static bool wire_has(pb_layout layout, unsigned i)
{
    if (!layout.updates && i >= PB_UPDATES && i < PB_ENV)
        return false;
    return layout.biquad || i < PB_BIQUAD + 4 || i >= PB_REMOTE;
}

static unsigned wire_words(pb_layout layout)
{
    return PB_WORDS - (layout.updates ? 0 : 5) - (layout.biquad ? 0 : 6);
}

static void read_pb(const uint8_t *ptr, pb_layout layout, uint16_t *words)
{
    for (unsigned i = 0; i < PB_WORDS; i++) {
        words[i] = 0;
        if (wire_has(layout, i)) {
            words[i] = get16(ptr);
            ptr += 2;
        }
    }
}

static void write_pb(uint8_t *ptr, pb_layout layout, const uint16_t *words)
{
    for (unsigned i = 0; i < PB_WORDS; i++) {
        if (wire_has(layout, i)) {
            put16(ptr, words[i]);
            ptr += 2;
        }
    }
}

static bool read_source(rl_gc *m, uint16_t *w, int32_t *sample)
{
    *sample = 0;
    if (w[PB_RUN] != 1)
        return true;
    const uint32_t cur = pair(w, PB_CUR);
    const uint32_t end = pair(w, PB_END);
    const bool adpcm = w[PB_FORMAT] == 0;
    const bool pcm8 = w[PB_FORMAT] == 0x19;
    if (cur > end && w[PB_STREAM] != 1)
        return false;

    if (!adpcm && !pcm8 && cur > UINT32_MAX / 2)
        return false;
    const uint32_t byte = adpcm ? cur / 2 : pcm8 ? cur : cur * 2;
    const uint8_t *p = rl_gc_ram(m, byte, adpcm || pcm8 ? 1 : 2);
    if (!p)
        return false;
    const unsigned coef = PB_COEF + 2 * ((w[PB_PRED] >> 4) & 7);
    const int64_t a = (int64_t)signed16(w[coef]) * signed16(w[PB_Y1]);
    const int64_t b = (int64_t)signed16(w[coef + 1]) * signed16(w[PB_Y2]);
    if (adpcm) {
        const int nibble = cur & 1 ? *p & 15 : *p >> 4;
        const int32_t delta = (nibble < 8 ? nibble : nibble - 16) * (1 << (w[PB_PRED] & 15));
        *sample = sat16(delta + fixed_floor(a + b + 1024, 11));
    } else {
        const int32_t raw = pcm8 ? *p : signed16(get16(p));
        const unsigned shift = pcm8 ? 0 : 11;
        const int64_t pcm = fixed_floor((int64_t)signed16(w[PB_GAIN]) * raw, shift) +
                            fixed_floor(a, shift) + fixed_floor(b, shift);
        *sample = signed16((uint16_t)pcm);
    }
    w[PB_Y2] = w[PB_Y1];
    w[PB_Y1] = (uint16_t)*sample;
    uint32_t next = cur + 1;
    if (adpcm && !(next & 15)) {
        const unsigned end_nibble = end & 15;
        if (end_nibble <= 1 && (end & ~15u) == next) {
            /* End in the header itself: the accelerator jumps without an
             * overflow interrupt, leaving predictor and histories intact. */
            set_pair(w, PB_CUR, pair(w, PB_START) + (1 - end_nibble));
            return true;
        }
        /* A decoded frame's last sample latches the next header before the
         * end-of-sample interrupt, even if that interrupt stops the voice. */
        const uint8_t *header = rl_gc_ram(m, next / 2, 1);
        if (!header)
            return false;
        w[PB_PRED] = *header;
        next += 2;
    }
    if (cur == end) {
        next = pair(w, PB_START);
        if (!w[PB_LOOP]) {
            w[PB_RUN] = 0;
        } else {
            w[PB_PRED] = w[PB_LOOP_PRED] & 0x7f;
            if (w[PB_STREAM] != 1) {
                w[PB_Y1] = w[PB_LOOP_PRED + 1];
                w[PB_Y2] = w[PB_LOOP_PRED + 2];
            }
        }
    }
    set_pair(w, PB_CUR, next);
    return true;
}

static void push_history(uint16_t hist[4], int32_t sample)
{
    for (unsigned i = 0; i < 3; i++)
        hist[i] = hist[i + 1];
    hist[3] = (uint16_t)sample;
}

static int32_t polyphase(const uint8_t *bank, const uint16_t hist[4], uint32_t phase)
{
    const uint8_t *row = bank + (phase >> 9) * AX_SRC_ROW_BYTES;
    int64_t sum = 0;
    for (unsigned i = 0; i < AX_SRC_TAPS; i++)
        sum += (int64_t)signed16(hist[i]) * signed16(get16(row + i * 2));
    return sat16(fixed_floor(sum, 15));
}

static int32_t interpolate(const uint16_t hist[4], uint32_t phase)
{
    const int32_t a = signed16(hist[0]);
    const int32_t b = signed16(hist[1]);
    return a + (int32_t)fixed_floor((int64_t)(b - a) * phase, 16);
}

static int32_t lowpass(uint16_t *f, int32_t x)
{
    const int64_t q = (int64_t)f[2] * x + (int64_t)signed16(f[3]) * signed16(f[1]);
    const int32_t y = sat16(fixed_floor(q, 15));
    f[1] = (uint16_t)y;
    return y;
}

static int32_t biquad(uint16_t *f, int32_t x)
{
    const int64_t q = (int64_t)signed16(f[5]) * x +
                      (int64_t)signed16(f[6]) * signed16(f[1]) +
                      (int64_t)signed16(f[7]) * signed16(f[2]) +
                      (int64_t)signed16(f[8]) * signed16(f[3]) +
                      (int64_t)signed16(f[9]) * signed16(f[4]);
    /* Signed Q14 coefficients, with half-way results rounded to even. */
    const int64_t lo = fixed_floor(q, 14);
    const int64_t residue = q - lo * 16384;
    const int32_t y = sat16(lo + (residue > 8192 || (residue == 8192 && lo % 2 != 0)));
    f[2] = f[1];
    f[1] = (uint16_t)x;
    f[4] = f[3];
    f[3] = (uint16_t)y;
    return y;
}

static void send_sample(int32_t *out, int32_t sample, uint16_t *gain, uint16_t *dpop, bool ramp)
{
    const int32_t mixed = sat16(fixed_floor((int64_t)sample * gain[0], 15));
    add_wrap(out, mixed);
    *dpop = (uint16_t)mixed;
    if (ramp)
        gain[0] = (uint16_t)(gain[0] + gain[1]);
}

/* In the PB, gains are grouped by L/R pairs, depop by speaker position,
 * and enable/ramp controls by bus. Convert all three to the AX bus order. */
static const struct bus_map {
    uint8_t gain, dpop, enable_bit, ramp_bit;
} regular[12] = {
    {0, 0, 0, 2}, {2, 4, 1, 2}, {16, 8, 3, 4},
    {4, 1, 16, 18}, {6, 5, 17, 18}, {18, 9, 19, 20},
    {8, 2, 21, 23}, {10, 6, 22, 23}, {20, 10, 24, 25},
    {12, 3, 26, 28}, {14, 7, 27, 28}, {22, 11, 29, 30},
};

static void mix_regular(rl_wii_ax *ax, uint16_t *w, const int32_t *samples,
                        unsigned offset, unsigned count)
{
    const uint32_t control = pair(w, PB_MIX_CTL);
    for (unsigned bus = 0; bus < 12; bus++) {
        const struct bus_map route = regular[bus];
        const bool ramp = (control >> route.ramp_bit) & 1;
        uint16_t *dpop = w + PB_DPOP + route.dpop;
        *dpop = 0;
        if (!ramp && !(control & (1u << route.enable_bit)))
            continue;
        for (unsigned i = 0; i < count; i++)
            send_sample(&ax->bus[bus][offset + i], samples[i],
                        w + PB_MIX + route.gain, dpop, ramp);
    }
}

static void mix_remote(rl_wii_ax *ax, uint16_t *w, int32_t *samples, unsigned offset, unsigned count)
{
    for (unsigned i = 0; i < 8; i++)
        w[PB_REMOTE_DPOP + i] = 0;
    if (!w[PB_REMOTE])
        return;
    /* IIR is at the source rate, even if SRC does not consume the final input. */
    if (w[PB_REMOTE_IIR] == 1) {
        for (unsigned i = 0; i < count; i++)
            samples[i] = lowpass(w + PB_REMOTE_IIR, samples[i]);
    } else if (w[PB_REMOTE_IIR] == 2) {
        for (unsigned i = 0; i < count; i++)
            samples[i] = biquad(w + PB_REMOTE_IIR, samples[i]);
    }
    unsigned i = 0;
    uint32_t phase = w[PB_REMOTE_FRAC];
    for (unsigned j = 0; j < count / 32 * 6; j++) {
        phase += 0x55555; /* Q16 32 kHz / 6 kHz */
        while (phase >= 65536) {
            push_history(w + PB_REMOTE_HIST, samples[i++]);
            phase -= 65536;
        }
        const int32_t y = interpolate(w + PB_REMOTE_HIST, phase);
        for (unsigned b = 0; b < 8; b++) {
            const unsigned mode = (w[PB_REMOTE_CTL] >> (2 * b)) & 3u;
            if (mode) {
                send_sample(&ax->bus[12 + b][offset / 32 * 6 + j], y,
                            w + PB_REMOTE_MIX + b * 2,
                            w + PB_REMOTE_DPOP + b / 2 + (b % 2) * 4, mode & 2);
            }
        }
    }
    w[PB_REMOTE_FRAC] = (uint16_t)phase;
}

static bool render(rl_gc *m, rl_wii_ax *ax, pb_layout layout, uint16_t *w, unsigned offset, unsigned count)
{
    if (w[PB_RUN] != 1)
        return true;
    const uint8_t *bank = NULL;
    if (w[PB_SRC_TYPE] == 0) {
        if (!m->dsp_coef_loaded || w[PB_SRC_BANK] >= AX_SRC_BANKS)
            return false;
        bank = m->dsp_coef + w[PB_SRC_BANK] * AX_SRC_BANK_BYTES;
    }
    /* No positive ITD enabling oracle or legacy short-HPF semantics yet. */
    if ((w[PB_FORMAT] != 10 && w[PB_FORMAT] != 0x19 && w[PB_FORMAT] != 0) ||
        w[PB_ITD] || w[PB_SRC_TYPE] > 2 ||
        (w[PB_MIX_CTL + 1] & ~0x1fu) || (!layout.biquad && w[PB_BIQUAD]) ||
        (w[PB_REMOTE] && w[PB_REMOTE_IIR] && (!layout.biquad || w[PB_REMOTE_IIR] > 2)))
        return false;
    int32_t samples[AX_SAMPLES];
    uint32_t phase = w[PB_FRAC];
    const bool bypass = w[PB_SRC_TYPE] == 2;
    const uint32_t ratio = pair(w, PB_RATIO);
    /* Loading a PB into the accelerator masks the explicit predictor write;
     * the accelerator's own frame-header fetch retains the entire byte. */
    w[PB_PRED] &= 0x7f;
    for (unsigned i = 0; i < count; i++) {
        if (bypass) {
            if (!read_source(m, w, samples + i))
                return false;
            push_history(w + PB_HIST, samples[i]);
        } else {
            /* Explicit linear SRC uses the two oldest input samples. */
            phase += ratio;
            while (phase >= 65536) {
                int32_t next;
                if (!read_source(m, w, &next))
                    return false;
                push_history(w + PB_HIST, next);
                phase -= 65536;
            }
            samples[i] = bank ? polyphase(bank, w + PB_HIST, phase) : interpolate(w + PB_HIST, phase);
        }
    }
    w[PB_FRAC] = (uint16_t)phase;
    for (unsigned i = 0; i < count; i++) {
        const int32_t sample = sat16(fixed_floor((int64_t)samples[i] * w[PB_ENV], 15));
        w[PB_ENV] = (uint16_t)(w[PB_ENV] + w[PB_ENV + 1]);
        int32_t y = w[PB_LPF] ? lowpass(w + PB_LPF, sample) : sample;
        if (w[PB_BIQUAD])
            y = biquad(w + PB_BIQUAD, y);
        samples[i] = y;
    }
    mix_regular(ax, w, samples, offset, count);
    mix_remote(ax, w, samples, offset, count);
    return true;
}

static bool render_pb(rl_gc *m, rl_wii_ax *ax, pb_layout layout, uint16_t *w)
{
    unsigned updates[3] = {w[PB_UPDATES], w[PB_UPDATES + 1], w[PB_UPDATES + 2]};
    const unsigned total = updates[0] + updates[1] + updates[2];
    if (!total)
        return render(m, ax, layout, w, 0, AX_SAMPLES);
    if (total > 32)
        return false;
    const uint32_t addr = pair(w, PB_UPDATES + 3);
    const uint8_t *p = rl_gc_ram(m, addr, 4 * total);
    if ((addr & 1) || !p)
        return false;
    unsigned index[32];
    uint16_t value[32];
    for (unsigned i = 0; i < total; i++) {
        index[i] = get16(p + 4 * i);
        value[i] = get16(p + 4 * i + 2);
        if (index[i] < PB_SRC_TYPE || index[i] >= PB_WORDS - 2 || !wire_has(layout, index[i]))
            return false;
    }
    unsigned cursor = 0;
    for (unsigned ms = 0; ms < 3; ms++) {
        for (unsigned n = 0; n < updates[ms]; n++, cursor++)
            w[index[cursor]] = value[cursor];
        if (!render(m, ax, layout, w, ms * 32, 32))
            return false;
    }
    return true;
}

bool rl_wii_ax_voices(rl_gc *m, rl_wii_ax *ax, uint32_t address)
{
    pb_layout layout;
    if (m->wii_ax_transaction.active || m->model != RL_GC_WII ||
        !select_layout(m->dsp_hash, &layout))
        return false;
    uint8_t *list[AX_MAX_VOICES];
    unsigned count = 0;
    const unsigned bytes = 2 * wire_words(layout);
    while (address) {
        if (count == AX_MAX_VOICES || (address & 1))
            return false;
        uint8_t *p = rl_gc_ram(m, address, bytes);
        if (!p)
            return false;
        for (unsigned i = 0; i < count; i++) {
            const uintptr_t a = (uintptr_t)list[i], b = (uintptr_t)p;
            if ((a < b ? b - a : a - b) < bytes)
                return false;
        }
        list[count++] = p;
        address = (uint32_t)get16(p + 2 * PB_LINK) << 16 | get16(p + 2 * (PB_LINK + 1));
    }
    if (!count)
        return true;
    /* Validation above is read-only and PB wire spans are disjoint. Save
     * their original union before the first write. Render synchronously in
     * the existing order so later samples/updates can alias earlier PB
     * writebacks. No callback or yield observes intermediate writes. */
    m->wii_ax_transaction.active = true;
    memcpy(&m->wii_ax_transaction.before, ax, sizeof *ax);
    for (unsigned i = 0; i < count; i++)
        memcpy(m->wii_ax_transaction.pb[i], list[i], bytes);
    for (unsigned i = 0; i < count; i++) {
        uint16_t w[PB_WORDS];
        read_pb(list[i], layout, w);
        if (!render_pb(m, ax, layout, w)) {
            /* write_pb is the only guest-memory writer in this path. Restore
             * the complete original union, including any source/update aliases. */
            for (unsigned j = 0; j < count; j++)
                memcpy(list[j], m->wii_ax_transaction.pb[j], bytes);
            memcpy(ax, &m->wii_ax_transaction.before, sizeof *ax);
            m->wii_ax_transaction.active = false;
            return false;
        }
        write_pb(list[i], layout, w);
    }
    m->wii_ax_transaction.active = false;
    return true;
}
