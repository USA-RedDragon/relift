/**
 * @file audio.c
 * @brief The YM2612 and the PSG mixed and resampled to the host rate.
 */
#include "audio.h"
#include "bus.h"

#include <relift/abi_core.h>
#include <string.h>

#define DC_KEEP 32604

void md_audio_init(md_audio *a, const sms_psg *psg, const md_ym2612 *ym, uint32_t mclk, uint32_t rate)
{
    memset(a, 0, sizeof *a);
    a->rate = rate ? rate : MD_AUDIO_RATE;
    a->mclk = mclk;
    a->zclk_div = MD_Z80_DIV;
    a->psg_n = psg->s.samples - psg->count;
    a->ym_n = ym->s.samples - ym->count;
}

static uint64_t frame_end(const md_audio *a, uint64_t k) { return rl_muladddiv64(k, a->mclk, a->mclk, a->rate); }

static int32_t mean(int64_t sum, uint32_t n, int32_t last) { return n ? (int32_t)(sum / (int64_t)n) : last; }

static int16_t clamp16(int64_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

static int16_t dc_block(md_audio *a, int side, int64_t x)
{
    int64_t y = x - a->dc_in[side] + a->dc_out[side] * DC_KEEP / 32768;
    a->dc_in[side] = x;
    a->dc_out[side] = y;
    return clamp16(y);
}

static void emit(md_audio *a, uint64_t master, int16_t *out)
{
    int32_t p = mean(a->psg_sum, a->psg_count, a->psg);
    int32_t l = mean(a->ym_sum_l, a->ym_count, a->ym_l);
    int32_t r = mean(a->ym_sum_r, a->ym_count, a->ym_r);
    int16_t cart_left = 0, cart_right = 0;
    if (a->cart && a->cart->sample)
        a->cart->sample(a->cart->opaque, master, &cart_left, &cart_right);
    out[0] = dc_block(a, 0, (int64_t)l + p + cart_left);
    out[1] = dc_block(a, 1, (int64_t)r + p + cart_right);
    a->psg_sum = a->ym_sum_l = a->ym_sum_r = 0;
    a->psg_count = a->ym_count = 0;
    a->frames++;
}

size_t md_audio_take(md_audio *a, sms_psg *psg, md_ym2612 *ym, uint64_t now, int16_t *out, size_t max)
{
    sms_psg_catch_up(psg, md_audio_zclk(a, now));
    md_ym_catch_up(ym, now);
    size_t made = 0;
    for (;;) {
        if (a->psg_at == a->psg_len) {
            a->psg_len = sms_psg_drain(psg, a->psg_held, MD_AUDIO_HELD);
            a->psg_at = 0;
        }
        if (a->ym_at == a->ym_len) {
            a->ym_len = md_ym_drain(ym, a->ym_held, MD_AUDIO_HELD);
            a->ym_at = 0;
        }
        uint64_t tp = UINT64_MAX;
        if (a->psg_at < a->psg_len)
            tp = a->epoch_master + ((a->psg_n + 1) * SMS_PSG_DIV - a->epoch_zclk) * a->zclk_div;
        uint64_t ty = a->ym_at < a->ym_len ? (a->ym_n + 1) * MD_YM_SAMPLE_MCLK : UINT64_MAX;
        uint64_t t = tp < ty ? tp : ty;
        uint64_t end = frame_end(a, a->frames);
        if (end < t && end <= now) {
            if (made == max)
                break;
            emit(a, end, out + 2 * made);
            made++;
            continue;
        }
        if (t == UINT64_MAX)
            break;
        if (tp <= ty) {
            a->psg = (int32_t)(md_psg_level(&a->psg_held[a->psg_at++]) * MD_AUDIO_PSG_SCALE);
            a->psg_sum += a->psg;
            a->psg_count++;
            a->psg_n++;
        } else {
            a->ym_l = a->ym_held[a->ym_at * 2];
            a->ym_r = a->ym_held[a->ym_at * 2 + 1];
            a->ym_at++;
            a->ym_sum_l += a->ym_l;
            a->ym_sum_r += a->ym_r;
            a->ym_count++;
            a->ym_n++;
        }
    }
    return made;
}
