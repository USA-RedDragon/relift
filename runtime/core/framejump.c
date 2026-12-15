/**
 * @file framejump.c
 * @brief The frame jump detector (framejump.h).
 */
#include "framejump.h"

#include <string.h>

uint8_t rl_jump_luma(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint8_t)((299u * r + 587u * g + 114u * b + 500u) / 1000u);
}

void rl_jump_chroma(uint8_t r, uint8_t g, uint8_t b, uint8_t *cb, uint8_t *cr)
{
    /* Rec. 601: Cb = 128 - 0.168736 R - 0.331264 G + 0.5 B, Cr = 128 + 0.5 R - 0.418688 G - 0.081312 B. */
    int32_t u = 128000000 - 168736 * r - 331264 * g + 500000 * b, v = 128000000 + 500000 * r - 418688 * g - 81312 * b;
    *cb = (uint8_t)((u + 500000) / 1000000);
    *cr = (uint8_t)((v + 500000) / 1000000);
}

void rl_jump_sig_rgba(const uint8_t *px, uint32_t w, uint32_t h, size_t stride, bool bgra, uint8_t sig[RL_JUMP_SIG])
{
    for (uint32_t y = 0; y < RL_JUMP_SIG_H; y++) {
        uint32_t sy = (uint32_t)(((uint64_t)(2 * y + 1) * h) / (2 * RL_JUMP_SIG_H));
        const uint8_t *row = px + (size_t)(sy < h ? sy : h - 1) * stride;
        for (uint32_t x = 0; x < RL_JUMP_SIG_W; x++) {
            uint32_t sx = (uint32_t)(((uint64_t)(2 * x + 1) * w) / (2 * RL_JUMP_SIG_W));
            const uint8_t *p = row + (size_t)(sx < w ? sx : w - 1) * 4;
            uint8_t R = bgra ? p[2] : p[0], G = p[1], B = bgra ? p[0] : p[2];
            uint32_t i = y * RL_JUMP_SIG_W + x;
            sig[i] = rl_jump_luma(R, G, B);
            rl_jump_chroma(R, G, B, &sig[RL_JUMP_SIG_POINTS + i], &sig[2 * RL_JUMP_SIG_POINTS + i]);
        }
    }
}

bool rl_jump_back(const uint8_t two[RL_JUMP_SIG], const uint8_t one[RL_JUMP_SIG], const uint8_t sig[RL_JUMP_SIG])
{
    uint32_t d_old = rl_jump_dist(sig, two), d_prev = rl_jump_dist(sig, one), d_moved = rl_jump_dist(one, two);
    return d_prev >= 32 && d_moved >= 32 && d_old * 4 <= d_prev;
}

uint32_t rl_jump_dist(const uint8_t a[RL_JUMP_SIG], const uint8_t b[RL_JUMP_SIG])
{
    uint64_t sum = 0;
    for (uint32_t i = 0; i < RL_JUMP_SIG_POINTS; i++) {
        uint32_t most = 0;
        for (uint32_t k = 0; k < 3; k++) {
            uint8_t x = a[k * RL_JUMP_SIG_POINTS + i], y = b[k * RL_JUMP_SIG_POINTS + i];
            uint32_t d = x > y ? (uint32_t)(x - y) : (uint32_t)(y - x);
            most = d > most ? d : most;
        }
        sum += most;
    }
    return (uint32_t)(sum * 16u / RL_JUMP_SIG_POINTS);
}

bool rl_jump_push(rl_jump *j, uint64_t present, const uint8_t sig[RL_JUMP_SIG], uint64_t *outlier)
{
    bool hit = false;
    j->d_next = j->d_prev = j->d_skip = 0;
    if (j->count == 2) {
        uint32_t t = j->threshold ? j->threshold : RL_JUMP_DEFAULT_THRESHOLD;
        j->d_next = rl_jump_dist(sig, j->sig[1]);
        j->d_prev = rl_jump_dist(j->sig[1], j->sig[0]);
        j->d_skip = rl_jump_dist(sig, j->sig[0]);
        uint32_t lo = j->d_next < j->d_prev ? j->d_next : j->d_prev;
        hit = lo >= t && 2 * j->d_skip <= lo;
        if (hit && outlier)
            *outlier = j->present[1];
        memcpy(j->sig[0], j->sig[1], RL_JUMP_SIG);
        j->present[0] = j->present[1];
        memcpy(j->sig[1], sig, RL_JUMP_SIG);
        j->present[1] = present;
        return hit;
    }
    memcpy(j->sig[j->count], sig, RL_JUMP_SIG);
    j->present[j->count] = present;
    j->count++;
    return false;
}

bool rl_jump_white_cluster(const uint8_t sig[RL_JUMP_SIG], uint32_t min_points)
{
    if (!min_points || min_points > RL_JUMP_SIG_POINTS)
        return false;
    bool white[RL_JUMP_SIG_POINTS];
    uint16_t queue[RL_JUMP_SIG_POINTS];
    for (uint32_t i = 0; i < RL_JUMP_SIG_POINTS; ++i) {
        uint8_t cb = sig[RL_JUMP_SIG_POINTS + i], cr = sig[2 * RL_JUMP_SIG_POINTS + i];
        white[i] = sig[i] >= 220 && cb >= 112 && cb <= 144 && cr >= 112 && cr <= 144;
    }
    for (uint32_t i = 0; i < RL_JUMP_SIG_POINTS; ++i) {
        if (!white[i])
            continue;
        white[i] = false;
        queue[0] = (uint16_t)i;
        uint32_t count = 1;
        for (uint32_t j = 0; j < count; ++j) {
            if (count >= min_points)
                return true;
            uint32_t p = queue[j], x = p % RL_JUMP_SIG_W;
            uint32_t neighbors[] = { x ? p - 1 : p, x + 1 < RL_JUMP_SIG_W ? p + 1 : p,
                                     p - RL_JUMP_SIG_W, p + RL_JUMP_SIG_W };
            for (unsigned k = 0; k < 4; ++k) {
                uint32_t n = neighbors[k];
                if (n < RL_JUMP_SIG_POINTS && white[n]) {
                    white[n] = false;
                    queue[count++] = (uint16_t)n;
                }
            }
        }
    }
    return false;
}
