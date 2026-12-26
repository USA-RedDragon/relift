/**
 * @file compare.c
 * @brief Replays a PokeMini trace (harness.c) against relift's Pokémon Mini
 * machine (runtime/guests/pokemini) and reports the difference in numbers.
 *
 * Every register write is applied at its clock and every read compared with
 * the oracle's value. The interrupt controller is checked on its own: every
 * flag the oracle raised is raised in relift's controller at the same clock,
 * so its register reads and its choice at each interrupt the oracle's CPU
 * took test the controller alone. The timer block is checked on its own
 * too: the flags it raises are paired with the oracle's by source (nearest
 * in time) and their clock errors counted.
 *
 *     pokemini-compare TRACE.bin exact|oracle-rates|oracle [MAX_LISTED]
 *
 * exact runs the timers as the hardware counts (pm_rates_exact).
 * oracle-rates keeps that counting at the rates PokeMini counts at (its
 * oscillator 2 prescalers and 256 Hz timer are approximations). oracle
 * also counts periods as PokeMini does (step_at_once), so what still
 * differs there is neither rate nor period rule.
 *
 * Prints, per register class, reads compared, equal, and for the counters
 * how many differ by one count; per timer source, flags paired, their clock
 * error (max, mean) and flags only one side raised; per interrupt taken,
 * whether relift's controller chose the same source, else why not: the
 * oracle chose by group order ignoring the priority levels, or another
 * source was pending at the same level when the oracle latched its vector.
 * Up to MAX_LISTED mismatched reads and entries are listed.
 *
 * A video trace (harness.c video) also replays the CPU's RAM writes, with
 * the cartridge IMAGE loaded, and checks the PRC and LCD controller: the
 * PRC's flags ($03, $04) paired as the timers' are, each frame copy's $300
 * bytes and each LCD refresh's 96 x 64 panel against the oracle's in order
 * (pixels as relift's luminance against 255 minus PokeMini's level), each
 * CPU stall's end, and the display RAM at the end. In video traces the
 * modes also choose the PRC's counting: exact (pm_prc_timing_exact) and the
 * LCD controller's datasheet rules, oracle-rates PokeMini's counter rate,
 * oracle also PokeMini's stall, power-on divider and LCD rules
 * (PM_LCD_PM_ALL); oracle-lcd=RULES is oracle with only the LCD rules in
 * the mask RULES, so each rule's share of the difference can be measured.
 *
 * A sound trace (harness.c sound) also checks the sound device: at each
 * sample PokeMini's direct PWM engine made, relift's level at that clock
 * (pm_audio_level) against PokeMini's sample, and relift's stream at
 * PokeMini's rate (4000000 x 184969 / 2^24 Hz, started at clock 0, each
 * sample the mean of the level over its span) against PokeMini's samples in
 * order: max abs error and RMS error. exact and oracle-rates use relift's
 * output rules, oracle PokeMini's (PM_AUDIO_PM_ALL), oracle-audio=RULES
 * oracle with only the rules in the mask RULES. With PM_AUDIO_PM_COUNT16
 * the low count's steps change the level between timer events, so the
 * machine is caught up clock by clock.
 *
 * A port trace (harness.c port) also checks the input and I/O port
 * devices: each key and shock event is applied to relift's machine at its
 * clock, and the key and shock flags relift raises (sources $0F, $10,
 * $15-$1C, never taken from the oracle) are paired with the oracle's as the
 * timers' are; every rumble and IR transmitter change the oracle made is
 * checked against relift's pins after the same write, the changes relift
 * made are counted, and the EEPROM is compared byte by byte at the end.
 * exact and oracle-rates run the datasheet's chip (eeprom.h) and relift's
 * register rules, oracle PokeMini's (PM_EEPROM_PM_ALL and
 * POKEMINI_PM_FALLTHROUGH), oracle-eeprom=RULES oracle with only the EEPROM
 * rules in the mask RULES.
 *
 *     pokemini-compare TRACE.bin exact|oracle-rates|oracle|oracle-lcd=RULES|oracle-audio=RULES|
 *                      oracle-eeprom=RULES [MAX_LISTED [IMAGE.min]]
 */
#include "pokemini.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { CLASSES = 17, SOURCES = 0x20, MAX_EVENTS = 1u << 20, FB = 0x300, PANEL = PM_LCD_WIDTH * PM_LCD_HEIGHT };

static const char *const class_name[CLASSES] = {"system", "rtc",      "timer-config", "irq",   "timer1",
                                                "timer2", "256hz",    "timer3",       "open-bus", "later",
                                                "other",  "prc",      "lcd",          "audio", "input",
                                                "port",   "unknown"};

static unsigned class_of(uint8_t reg)
{
    if (reg >= 0x80u && reg <= 0x8Fu)
        return 11;
    if (reg >= 0xFEu)
        return 12;
    if (reg <= 0x02u)
        return 0;
    if (reg == 0x70u || reg == 0x71u)
        return 13;
    if (pokemini_io_class(reg) == POKEMINI_IO_INPUT)
        return 14;
    if (pokemini_io_class(reg) == POKEMINI_IO_PORT)
        return 15;
    if (pokemini_io_class(reg) == POKEMINI_IO_UNKNOWN)
        return 16;
    if (reg >= 0x08u && reg <= 0x0Bu)
        return 1;
    if (reg >= 0x18u && reg <= 0x1Du)
        return 2;
    if (reg >= 0x20u && reg <= 0x2Au)
        return 3;
    if (reg >= 0x30u && reg <= 0x37u)
        return 4;
    if (reg >= 0x38u && reg <= 0x3Fu)
        return 5;
    if (reg == 0x40u || reg == 0x41u)
        return 6;
    if (reg >= 0x48u && reg <= 0x4Fu)
        return 7;
    if (pokemini_io_class(reg) == POKEMINI_IO_OPEN)
        return 8;
    if (pokemini_io_class(reg) == POKEMINI_IO_LATER)
        return 9;
    return 10;
}

static int is_counter(uint8_t reg)
{
    return reg == 0x09u || reg == 0x41u || reg == 0x36u || reg == 0x37u || reg == 0x3Eu || reg == 0x3Fu ||
           reg == 0x4Eu || reg == 0x4Fu;
}

typedef struct events {
    uint64_t *t;
    size_t n;
} events;

static events oracle_ev[SOURCES], ours_ev[SOURCES];

static void push(events *e, uint64_t when)
{
    if (!e->t)
        e->t = malloc(sizeof(uint64_t) * MAX_EVENTS);
    if (e->t && e->n < MAX_EVENTS)
        e->t[e->n++] = when;
}

static void our_irq(void *opaque, uint8_t irq, uint64_t when)
{
    (void)opaque;
    if (irq < SOURCES)
        push(&ours_ev[irq], when);
}

typedef struct shots {
    uint8_t *b;
    uint64_t *t;
    size_t n, cap, size;
} shots;

static shots oracle_fb = {.size = FB}, ours_fb = {.size = FB}, oracle_panel = {.size = PANEL},
             ours_panel = {.size = PANEL};

static void shot(shots *s, const uint8_t *data, uint64_t when)
{
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2u : 64u;
        uint8_t *b = realloc(s->b, cap * s->size);
        uint64_t *t = realloc(s->t, cap * sizeof *t);
        if (!b || !t) {
            free(b ? b : s->b);
            free(t ? t : s->t);
            s->b = NULL;
            s->t = NULL;
            s->n = s->cap = 0;
            return;
        }
        s->b = b;
        s->t = t;
        s->cap = cap;
    }
    memcpy(s->b + s->n * s->size, data, s->size);
    s->t[s->n++] = when;
}

static void our_prc_irq(void *opaque, uint8_t irq, uint64_t when)
{
    pokemini *mm = opaque;
    if (irq == PM_PRC_IRQ_COPY)
        shot(&ours_fb, mm->mem + POKEMINI_RAM_BASE, when);
    our_irq(opaque, irq, when);
}

static void our_frame(void *opaque, const uint8_t *frame, uint64_t when)
{
    (void)opaque;
    shot(&ours_panel, frame, when);
}

static void compare_shots(const char *what, const shots *o, const shots *u, int invert)
{
    size_t n = o->n < u->n ? o->n : u->n, differing = 0, bytes = 0;
    unsigned max = 0;
    uint64_t terr = 0, tsum = 0, sum = 0;
    for (size_t i = 0; i < n; i++) {
        const uint8_t *a = o->b + i * o->size, *b = u->b + i * u->size;
        size_t d = 0;
        for (size_t k = 0; k < o->size; k++) {
            unsigned want = invert ? 255u - a[k] : a[k];
            unsigned e = want > b[k] ? want - b[k] : b[k] - want;
            if (e) {
                d++;
                sum += e;
                if (e > max)
                    max = e;
            }
        }
        bytes += d;
        differing += d != 0;
        uint64_t dt = u->t[i] > o->t[i] ? u->t[i] - o->t[i] : o->t[i] - u->t[i];
        tsum += dt;
        if (dt > terr)
            terr = dt;
    }
    printf("video %s oracle=%zu ours=%zu compared=%zu differing=%zu cells-differing=%zu cells=%zu max-error=%u "
           "error-sum=%llu clock-max-error=%llu clock-mean-error=%.3f\n",
           what, o->n, u->n, n, differing, bytes, n * o->size, max, (unsigned long long)sum,
           (unsigned long long)terr, n ? (double)tsum / (double)n : 0.0);
}

/** @brief The rates PokeMini counts at, in relift's parts: 2^24 / x per clock, times 15625. */
static const pm_rates oracle_rates = {
    .osc1 = {PM_UNIT / 2u, PM_UNIT / 8u, PM_UNIT / 32u, PM_UNIT / 64u, PM_UNIT / 128u, PM_UNIT / 256u,
             PM_UNIT / 1024u, PM_UNIT / 4096u},
    .osc2 = {15625u * (16777216u / 122u), 15625u * (16777216u / 244u), 15625u * (16777216u / 488u),
             15625u * (16777216u / 977u), 15625u * (16777216u / 1953u), 15625u * (16777216u / 3906u),
             15625u * (16777216u / 7812u), 15625u * (16777216u / 15625u)},
    .t256_unit = 16777216u,
    .t256_step = 16777216u / 15625u,
    .step_at_once = 0u,
};

/** @brief oracle_rates with PokeMini's period rule. */
static pm_rates oracle_counting;

static uint8_t group_order_choice(const pm_irq *c)
{
    static const uint8_t order[] = {0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10,
                                    0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F};
    for (size_t i = 0; i < sizeof order; i++) {
        if (!pm_irq_active(c, order[i]))
            continue;
        pm_irq one = *c;
        memset(one.act, 0, sizeof one.act);
        pm_irq_raise(&one, order[i]);
        if (pm_irq_pending(&one, NULL))
            return order[i];
    }
    return 0;
}

static uint8_t level_of(const pm_irq *c, uint8_t irq)
{
    pm_irq one = *c;
    memset(one.act, 0, sizeof one.act);
    pm_irq_raise(&one, irq);
    return pm_irq_pending(&one, NULL);
}

static uint64_t gap(const events *e, size_t i)
{
    uint64_t g = UINT64_MAX;
    if (i > 0)
        g = e->t[i] - e->t[i - 1];
    if (i + 1 < e->n && e->t[i + 1] - e->t[i] < g)
        g = e->t[i + 1] - e->t[i];
    return g == UINT64_MAX ? g : g / 2u;
}

static unsigned listed, shown;

static void unpaired(const char *side, unsigned s, uint64_t when)
{
    if (shown++ < listed)
        printf("flag-unpaired side=%s source=0x%02x clock=%llu\n", side, s, (unsigned long long)when);
}

static void pair(unsigned s, uint64_t *paired_total, uint64_t *unpaired_total, uint64_t *max_total, double *sum_total)
{
    events *o = &oracle_ev[s], *u = &ours_ev[s];
    size_t i = 0, j = 0, pairs = 0, only_o = 0, only_u = 0, exact = 0;
    uint64_t max = 0, sum = 0;
    while (i < o->n && j < u->n) {
        uint64_t d = u->t[j] > o->t[i] ? u->t[j] - o->t[i] : o->t[i] - u->t[j];
        if (d <= gap(o, i)) {
            pairs++;
            sum += d;
            exact += d == 0;
            if (d > max)
                max = d;
            i++;
            j++;
        } else if (o->t[i] < u->t[j]) {
            unpaired("oracle", s, o->t[i]);
            only_o++;
            i++;
        } else {
            unpaired("ours", s, u->t[j]);
            only_u++;
            j++;
        }
    }
    for (; i < o->n; i++, only_o++)
        unpaired("oracle", s, o->t[i]);
    for (; j < u->n; j++, only_u++)
        unpaired("ours", s, u->t[j]);
    printf("flags source=0x%02x oracle=%zu ours=%zu paired=%zu exact=%zu max-error=%llu mean-error=%.3f "
           "only-oracle=%zu only-ours=%zu\n",
           s, o->n, u->n, pairs, exact, (unsigned long long)max, pairs ? (double)sum / (double)pairs : 0.0, only_o,
           only_u);
    *paired_total += pairs;
    *unpaired_total += only_o + only_u;
    if (max > *max_total)
        *max_total = max;
    *sum_total += (double)sum;
}

static int input_source(uint8_t irq) { return irq == 0x0Fu || irq == 0x10u || (irq >= 0x15u && irq <= 0x1Cu); }

static void input_flags(pokemini *mm, uint8_t act2, uint8_t act3, uint64_t when)
{
    for (unsigned s = 0x0F; s <= 0x1C; s++)
        if (input_source((uint8_t)s) && pm_irq_active(&mm->irq, (uint8_t)s))
            push(&ours_ev[s], when);
    mm->irq.act[2] |= act2;
    mm->irq.act[3] |= act3;
}

static void input_begin(pokemini *mm, uint8_t *act2, uint8_t *act3)
{
    *act2 = mm->irq.act[2];
    *act3 = mm->irq.act[3] & 0xC0u;
    mm->irq.act[2] = 0;
    mm->irq.act[3] &= 0x3Fu;
}

int main(int argc, char **argv)
{
    if (argc < 3 || argc > 5) {
        fprintf(stderr, "usage: pokemini-compare TRACE.bin exact|oracle-rates|oracle|oracle-lcd=RULES|"
                        "oracle-audio=RULES|oracle-eeprom=RULES [MAX_LISTED [IMAGE.min]]\n");
        return 2;
    }
    int lcd_rules = !strncmp(argv[2], "oracle-lcd=", 11);
    int audio_rules = !strncmp(argv[2], "oracle-audio=", 13);
    int eeprom_rules = !strncmp(argv[2], "oracle-eeprom=", 14);
    if (strcmp(argv[2], "exact") != 0 && strcmp(argv[2], "oracle-rates") != 0 && strcmp(argv[2], "oracle") != 0 &&
        !lcd_rules && !audio_rules && !eeprom_rules) {
        fprintf(stderr, "pokemini-compare: unknown mode %s\n", argv[2]);
        return 2;
    }
    listed = argc > 3 ? (unsigned)strtoul(argv[3], NULL, 0) : 10u;
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 1;
    uint8_t *rom = NULL;
    size_t rom_len = 0;
    if (argc > 4) {
        FILE *img = fopen(argv[4], "rb");
        if (!img)
            return 1;
        rom = malloc(POKEMINI_MEM_SIZE);
        if (!rom)
            return 1;
        rom_len = fread(rom, 1, POKEMINI_MEM_SIZE, img);
        fclose(img);
    }
    uint8_t *mem = malloc(POKEMINI_MEM_SIZE);
    static pokemini m;
    if (!mem || pokemini_init(&m, mem, rom, rom_len) != 0)
        return 1;
    m.timers.irq = our_irq;
    m.prc.irq = our_prc_irq;
    m.prc.frame = our_frame;
    static const pm_prc_timing prc_rates = {.num = UINT64_C(16777216), .den = 19622u, .stall_end = 0x03u,
                                            .stall_step = 1u};
    if (!strcmp(argv[2], "oracle-rates"))
        m.prc.timing = &prc_rates;
    else if (!strcmp(argv[2], "oracle") || lcd_rules || audio_rules || eeprom_rules) {
        m.prc.timing = &pm_prc_timing_pokemini;
        pm_lcd_reset(&m.lcd, lcd_rules ? (uint8_t)strtoul(argv[2] + 11, NULL, 0) : PM_LCD_PM_ALL);
        m.audio.rules = audio_rules ? (uint8_t)strtoul(argv[2] + 13, NULL, 0) : PM_AUDIO_PM_ALL;
        m.rules = POKEMINI_PM_FALLTHROUGH;
        pm_port_reset(&m.port, m.port.dir, m.port.data, m.port.reg62,
                      eeprom_rules ? (uint8_t)strtoul(argv[2] + 14, NULL, 0) : PM_EEPROM_PM_ALL);
    }
    if (pm_audio_start(&m.audio, UINT64_C(4000000) * 184969u, UINT64_C(1) << 24) != 0)
        return 1;
    oracle_counting = oracle_rates;
    oracle_counting.step_at_once = 1u;
    if (!strcmp(argv[2], "oracle-rates"))
        m.timers.rates = &oracle_rates;
    else if (!strcmp(argv[2], "oracle") || audio_rules || eeprom_rules)
        m.timers.rates = &oracle_counting;
    uint64_t reads[CLASSES] = {0}, bad[CLASSES] = {0}, near[CLASSES] = {0};
    uint64_t writes = 0, raised = 0, last = 0;
    uint64_t entries = 0, entry_bad = 0, entry_levels = 0, entry_latch = 0;
    uint64_t stalls = 0, stall_paired = 0, stall_max = 0, stall_sum = 0, stall_unmatched = 0, in_stall = 0;
    uint64_t stall_ours = PM_NEVER, stall_at = 0;
    int video = 0;
    uint64_t snd = 0, snd_level_bad = 0, snd_level_max = 0, pcm_n = 0, pcm_bad = 0, pcm_max = 0, pcm_ours = 0;
    double pcm_sq = 0;
    int port = 0;
    uint64_t rumble_n = 0, rumble_bad = 0, tx_n = 0, tx_bad = 0, keys_n = 0, shock_n = 0, ee_bad = 0;
    int16_t pcm[PM_AUDIO_RING];
    static uint8_t payload[PANEL];
    static uint8_t oracle_ram[PM_LCD_PAGES * PM_LCD_PITCH];
    uint8_t r[8];
    while (fread(r, 1, sizeof r, f) == sizeof r) {
        uint64_t t = (uint64_t)r[0] | (uint64_t)r[1] << 8 | (uint64_t)r[2] << 16 | (uint64_t)r[3] << 24;
        last = t;
        if (m.audio.rules & PM_AUDIO_PM_COUNT16)
            for (uint64_t c = m.timers.now + 1u; c < t; c++)
                pokemini_catch_up(&m, c);
        if ((r[4] == 'R' || r[4] == 'W' || r[4] == 'M') && t >= m.prc.stall_from && t < m.prc.stall_to)
            in_stall++;
        switch (r[4]) {
        case 'M':
            video = 1;
            pokemini_catch_up(&m, t);
            mem[(uint32_t)r[7] << 8 | r[5]] = r[6];
            break;
        case 'S':
            video = 1;
            stalls++;
            stall_at = t;
            stall_ours = pokemini_stall_end(&m, t);
            break;
        case 's':
            if (stall_ours == PM_NEVER)
                break;
            if (stall_ours == stall_at) {
                stall_unmatched++;
            } else {
                uint64_t d = stall_ours > t ? stall_ours - t : t - stall_ours;
                stall_paired++;
                stall_sum += d;
                if (d > stall_max)
                    stall_max = d;
            }
            stall_ours = PM_NEVER;
            break;
        case 'C':
            video = 1;
            if (fread(payload, 1, FB, f) != FB)
                break;
            shot(&oracle_fb, payload, t);
            break;
        case 'F':
            video = 1;
            if (fread(payload, 1, PANEL, f) != PANEL)
                break;
            shot(&oracle_panel, payload, t);
            break;
        case 'L':
            video = 1;
            if (fread(oracle_ram, 1, sizeof oracle_ram, f) != sizeof oracle_ram)
                break;
            break;
        case 'P': {
            int32_t want = (int16_t)(uint16_t)(r[5] | r[6] << 8);
            pokemini_catch_up(&m, t);
            int32_t level = (int32_t)pm_audio_level(&m.audio);
            uint64_t e = (uint64_t)(level > want ? level - want : want - level);
            snd++;
            if (e) {
                snd_level_bad++;
                if (e > snd_level_max)
                    snd_level_max = e;
                if (shown++ < listed)
                    printf("sound-level-mismatch clock=%llu ours=%d oracle=%d\n", (unsigned long long)t, (int)level,
                           (int)want);
            }
            size_t got = pm_audio_take(&m.audio, pcm, PM_AUDIO_RING);
            pcm_ours += got;
            for (size_t i = 0; i < got; i++) {
                int32_t d = (int32_t)pcm[i] - want;
                uint64_t ad = (uint64_t)(d < 0 ? -d : d);
                pcm_n++;
                pcm_bad += ad != 0;
                pcm_sq += (double)d * (double)d;
                if (ad > pcm_max)
                    pcm_max = ad;
            }
            break;
        }
        case 'R': {
            unsigned k = class_of(r[5]);
            m.open_bus = r[7];
            uint8_t v = pokemini_io_read(&m, r[5], t);
            if (k == 9)
                break;
            reads[k]++;
            if (v == r[6])
                break;
            bad[k]++;
            uint8_t d = (uint8_t)(v - r[6]);
            if (is_counter(r[5]) && (d == 1u || d == 0xFFu))
                near[k]++;
            else if (shown++ < listed)
                printf("read-mismatch clock=%llu reg=0x%02x ours=0x%02x oracle=0x%02x class=%s\n",
                       (unsigned long long)t, r[5], v, r[6], class_name[k]);
            break;
        }
        case 'W':
            writes++;
            pokemini_io_write(&m, r[5], r[6], t);
            break;
        case 'A':
            raised++;
            if (r[5] < SOURCES)
                push(&oracle_ev[r[5]], t);
            if (!input_source(r[5]))
                pokemini_raise(&m, r[5], t);
            break;
        case 'K':
        case 'Q': {
            uint8_t a2 = 0, a3 = 0;
            port = 1;
            pokemini_catch_up(&m, t);
            input_begin(&m, &a2, &a3);
            if (r[4] == 'K') {
                keys_n++;
                pokemini_keys(&m, r[6], t);
            } else {
                shock_n++;
                pokemini_shock(&m, r[6], t);
            }
            input_flags(&m, a2, a3, t);
            break;
        }
        case 'U':
            port = 1;
            rumble_n++;
            if (pokemini_rumble(&m) != r[6]) {
                rumble_bad++;
                if (shown++ < listed)
                    printf("rumble-mismatch clock=%llu ours=%d oracle=%d\n", (unsigned long long)t, pokemini_rumble(&m),
                           r[6]);
            }
            break;
        case 'T':
            port = 1;
            tx_n++;
            if (m.port.ir_tx != r[6]) {
                tx_bad++;
                if (shown++ < listed)
                    printf("ir-tx-mismatch clock=%llu ours=%d oracle=%d\n", (unsigned long long)t, m.port.ir_tx, r[6]);
            }
            break;
        case 'X': {
            static uint8_t oracle_ee[PM_EEPROM_SIZE];
            port = 1;
            if (fread(oracle_ee, 1, sizeof oracle_ee, f) != sizeof oracle_ee)
                break;
            const uint8_t *ours = pokemini_eeprom(&m);
            for (unsigned i = 0; i < PM_EEPROM_SIZE; i++)
                if (ours[i] != oracle_ee[i]) {
                    if (shown++ < listed)
                        printf("eeprom-mismatch addr=0x%04x ours=0x%02x oracle=0x%02x\n", i, ours[i], oracle_ee[i]);
                    ee_bad++;
                }
            break;
        }
        case 'E': {
            pokemini_catch_up(&m, t);
            uint8_t n = 0;
            uint8_t level = pm_irq_pending(&m.irq, &n);
            entries++;
            if (n == r[5])
                break;
            entry_bad++;
            if (group_order_choice(&m.irq) == r[5])
                entry_levels++;
            else if (pm_irq_active(&m.irq, r[5]) && level_of(&m.irq, r[5]) == level)
                entry_latch++;
            else if (shown++ < listed)
                printf("entry-mismatch clock=%llu ours=0x%02x oracle=0x%02x\n", (unsigned long long)t, n, r[5]);
            break;
        }
        default:
            break;
        }
    }
    fclose(f);
    pokemini_catch_up(&m, last);
    uint64_t total = 0, total_bad = 0, total_near = 0;
    for (unsigned k = 0; k < CLASSES; k++) {
        total += reads[k];
        total_bad += bad[k];
        total_near += near[k];
        if (reads[k])
            printf("reads class=%s compared=%llu equal=%llu off-by-one-count=%llu other=%llu\n", class_name[k],
                   (unsigned long long)reads[k], (unsigned long long)(reads[k] - bad[k]),
                   (unsigned long long)near[k], (unsigned long long)(bad[k] - near[k]));
    }
    printf("reads total compared=%llu equal=%llu off-by-one-count=%llu other=%llu writes=%llu flags-raised=%llu\n",
           (unsigned long long)total, (unsigned long long)(total - total_bad), (unsigned long long)total_near,
           (unsigned long long)(total_bad - total_near), (unsigned long long)writes, (unsigned long long)raised);
    uint64_t paired = 0, unpaired = 0, max = 0;
    double sum = 0;
    for (unsigned s = 0x05; s <= 0x0E; s++)
        if (oracle_ev[s].n || ours_ev[s].n)
            pair(s, &paired, &unpaired, &max, &sum);
    printf("flags total paired=%llu unpaired=%llu max-error=%llu mean-error=%.3f\n", (unsigned long long)paired,
           (unsigned long long)unpaired, (unsigned long long)max, paired ? sum / (double)paired : 0.0);
    printf("entries compared=%llu equal=%llu group-order=%llu latched-early=%llu other=%llu\n",
           (unsigned long long)entries, (unsigned long long)(entries - entry_bad), (unsigned long long)entry_levels,
           (unsigned long long)entry_latch, (unsigned long long)(entry_bad - entry_levels - entry_latch));
    uint64_t prc_paired = 0, prc_unpaired = 0, prc_max = 0;
    double prc_sum = 0;
    for (unsigned s = PM_PRC_IRQ_COPY; s <= PM_PRC_IRQ_FRAME; s++)
        if (oracle_ev[s].n || ours_ev[s].n)
            pair(s, &prc_paired, &prc_unpaired, &prc_max, &prc_sum);
    printf("prcflags total paired=%llu unpaired=%llu max-error=%llu mean-error=%.3f\n",
           (unsigned long long)prc_paired, (unsigned long long)prc_unpaired, (unsigned long long)prc_max,
           prc_paired ? prc_sum / (double)prc_paired : 0.0);
    uint64_t in_paired = 0, in_unpaired = 0, in_max = 0;
    double in_sum = 0;
    for (unsigned s = 0x0F; s <= 0x1C; s++)
        if (input_source((uint8_t)s) && (oracle_ev[s].n || ours_ev[s].n))
            pair(s, &in_paired, &in_unpaired, &in_max, &in_sum);
    if (port) {
        printf("inputflags total paired=%llu unpaired=%llu max-error=%llu mean-error=%.3f\n",
               (unsigned long long)in_paired, (unsigned long long)in_unpaired, (unsigned long long)in_max,
               in_paired ? in_sum / (double)in_paired : 0.0);
        printf("port keys=%llu shocks=%llu rumble-oracle=%llu rumble-equal=%llu rumble-ours=%u ir-tx-oracle=%llu "
               "ir-tx-equal=%llu ir-tx-ours=%u eeprom-bytes=%u eeprom-differing=%llu eeprom-cycles=%u "
               "eeprom-refused=%u\n",
               (unsigned long long)keys_n, (unsigned long long)shock_n, (unsigned long long)rumble_n,
               (unsigned long long)(rumble_n - rumble_bad), m.port.rumble_changes, (unsigned long long)tx_n,
               (unsigned long long)(tx_n - tx_bad), m.port.tx_edges, PM_EEPROM_SIZE, (unsigned long long)ee_bad,
               m.port.eeprom.cycles, m.port.eeprom.refused);
    }
    if (video) {
        compare_shots("copies", &oracle_fb, &ours_fb, 0);
        compare_shots("frames", &oracle_panel, &ours_panel, 1);
        printf("video stalls oracle=%llu paired=%llu ours-not-stalled=%llu ours=%llu max-error=%llu mean-error=%.3f "
               "accesses-in-our-stall=%llu\n",
               (unsigned long long)stalls, (unsigned long long)stall_paired, (unsigned long long)stall_unmatched,
               (unsigned long long)m.prc.stalls, (unsigned long long)stall_max,
               stall_paired ? (double)stall_sum / (double)stall_paired : 0.0, (unsigned long long)in_stall);
        size_t ram_bad = 0;
        for (unsigned p = 0; p < PM_LCD_PAGES; p++)
            for (unsigned c = 0; c <= PM_LCD_LAST_COLUMN; c++)
                ram_bad += oracle_ram[p * PM_LCD_PITCH + c] != m.lcd.ram[p][c];
        printf("video lcd-ram cells=%u differing=%zu\n", PM_LCD_PAGES * (PM_LCD_LAST_COLUMN + 1u), ram_bad);
    }
    if (snd)
        printf("sound samples=%llu level-equal=%llu level-max-error=%llu pcm-ours=%llu pcm-compared=%llu "
               "pcm-equal=%llu pcm-max-error=%llu pcm-sq-sum=%.0f pcm-rms-error=%.3f\n",
               (unsigned long long)snd, (unsigned long long)(snd - snd_level_bad), (unsigned long long)snd_level_max,
               (unsigned long long)pcm_ours, (unsigned long long)pcm_n, (unsigned long long)(pcm_n - pcm_bad),
               (unsigned long long)pcm_max, pcm_sq, pcm_n ? sqrt(pcm_sq / (double)pcm_n) : 0.0);
    free(mem);
    free(rom);
    return 0;
}
