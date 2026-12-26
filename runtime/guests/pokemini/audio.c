/**
 * @file audio.c
 * @brief The Pokémon Mini sound device: AUD_CTRL, AUD_VOL, timer 3's drive
 * and the box-filtered sample stream. See audio.h.
 */
#include "audio.h"

#include <string.h>

#define MODE16 0x80u
#define CHUNK (UINT64_C(1) << 20)

static const uint32_t volume_level[4] = {PM_AUDIO_SILENCE, PM_AUDIO_HALF, PM_AUDIO_HALF, PM_AUDIO_FULL};

void pm_audio_reset(pm_audio *a, const pm_timers *timers, uint8_t rules)
{
    memset(a, 0, sizeof *a);
    a->timers = timers;
    a->rules = rules;
    a->now = timers->now;
}

int pm_audio_owns(uint8_t reg) { return reg == 0x70u || reg == 0x71u; }

uint8_t pm_audio_read(const pm_audio *a, uint8_t reg) { return reg == 0x70u ? a->ctrl : a->vol; }

int pm_audio_drive(const pm_audio *a)
{
    const pm_timer *t = &a->timers->t[2];
    unsigned pre = (unsigned)t->pre_h << 8 | t->pre_l;
    unsigned piv = (unsigned)t->pvt_h << 8 | t->pvt_l;
    if ((a->rules & PM_AUDIO_PM_HISS) && pre < 128u)
        return 1;
    if ((t->ctrl_l & MODE16) || (a->rules & PM_AUDIO_PM_COUNT16))
        return ((unsigned)t->hi.count << 8 | t->lo.count) <= piv;
    return t->hi.count <= t->pvt_h;
}

uint32_t pm_audio_level(const pm_audio *a)
{
    uint32_t level = 0;
    if (!(a->ctrl & 3u) && pm_audio_drive(a))
        level = volume_level[a->vol & 3u];
    if (a->rules & PM_AUDIO_PM_OFFSET) {
        const pm_timer *t = &a->timers->t[2];
        uint32_t pre = (uint32_t)t->pre_h << 8 | t->pre_l;
        uint32_t piv = (uint32_t)t->pvt_h << 8 | t->pvt_l;
        uint32_t pwm = pre ? piv * 0x1FFFu / pre : 0u;
        if (pwm > 0x1FFFu)
            pwm = 0x1FFEu;
        level += pwm * a->pm_mul;
    }
    return level;
}

static void finish(pm_audio *a)
{
    uint64_t v = (a->sum + a->span / 2u) / a->span;
    if (a->count == PM_AUDIO_RING) {
        a->head = (a->head + 1u) % PM_AUDIO_RING;
        a->count--;
        a->dropped++;
    }
    a->ring[(a->head + a->count) % PM_AUDIO_RING] = (int16_t)v;
    a->count++;
    a->samples++;
    a->filled = 0;
    a->sum = 0;
}

static void integrate(pm_audio *a, uint64_t clocks)
{
    while (clocks) {
        uint64_t n = clocks < CHUNK ? clocks : CHUNK;
        uint64_t units = n * a->rate_num;
        clocks -= n;
        while (units) {
            uint64_t take = a->span - a->filled;
            if (take > units)
                take = units;
            a->sum += take * a->level;
            a->filled += take;
            units -= take;
            if (a->filled == a->span)
                finish(a);
        }
    }
}

void pm_audio_run(pm_audio *a, uint64_t until)
{
    if (until > a->now) {
        if (a->rate_num)
            integrate(a, until - a->now);
        a->now = until;
    }
    a->level = pm_audio_level(a);
}

void pm_audio_write(pm_audio *a, uint64_t now, uint8_t reg, uint8_t value)
{
    pm_audio_run(a, now);
    if (reg == 0x70u)
        a->ctrl = value & 7u;
    else
        a->vol = value & 7u;
    if (!(a->ctrl & 3u))
        a->pm_mul = (uint8_t)((a->vol & 3u) == 3u ? 2u : (a->vol & 3u) != 0u);
    pm_audio_run(a, now);
}

static uint64_t gcd(uint64_t x, uint64_t y)
{
    while (y) {
        uint64_t r = x % y;
        x = y;
        y = r;
    }
    return x;
}

int pm_audio_start(pm_audio *a, uint64_t num, uint64_t den)
{
    a->head = a->count = 0;
    a->filled = a->sum = 0;
    a->samples = 0;
    a->rate_num = a->rate_den = a->span = 0;
    if (!num)
        return 0;
    if (!den)
        return -1;
    uint64_t g = gcd(num, den);
    num /= g;
    den /= g;
    if (num > UINT32_MAX || den > (UINT64_C(1) << 40) / PM_OSC1_HZ)
        return -1;
    a->rate_num = num;
    a->rate_den = den;
    a->span = (uint64_t)PM_OSC1_HZ * den;
    return 0;
}

size_t pm_audio_take(pm_audio *a, int16_t *out, size_t max)
{
    size_t n = 0;
    while (n < max && a->count) {
        out[n++] = a->ring[a->head];
        a->head = (a->head + 1u) % PM_AUDIO_RING;
        a->count--;
    }
    return n;
}
