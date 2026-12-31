/** @file adapter.c
 * @brief Exercise the internal ABI gate before the public POS0 clip refusal. */
#include "fast_pair.c"
#include "unit_store.inc"
#include <stdio.h>

static bool check_store(const rl_fast_pair_input *d, bool store, const char *expected)
{
#ifdef UNITPIXEL_BASE
    const char *why = links(d, 0, store, NULL);
#else
    const char *why = links(d, 0, store, NULL, NULL);
#endif
    printf("store=%d words=%u result=%s\n", store, d->candidate->publication_words, why ? why : "match");
    return expected ? why && !strcmp(expected, why) : !why;
}

int main(void)
{
    rl_fast_candidate c = store_offer.candidate;
    rl_fast_pair_input d = { .candidate = &c, .profile = RL_FAST_PS_CATALOG, .max_outputs = 4 };
    if (store_build.adapter != RL_FAST_UNIT_STORE || store_offer.adapter != RL_FAST_UNIT_STORE ||
        c.publication_words != 901 + RL_FAST_STORE_TAIL || c.publication_words != store_build.candidate.publication_words ||
        !check_store(&d, true, NULL) || !check_store(&d, false, "ABI"))
        return 1;
    c.publication_words--;
    if (!check_store(&d, true, "ABI"))
        return 2;
    c.publication_words += 2;
    if (!check_store(&d, true, "ABI"))
        return 3;
    c.link_key[2] = c.link_key[5] = 2;
    if (!check_store(&d, true, "FAST store link"))
        return 4;
#ifndef UNITPIXEL_BASE
    c.link_key[1] = 1;
    const rl_fast_unit_pixel_reads reads = { 0 };
    const rl_fast_unit_pixel_store log = { 0 };
    const char *why = links(&d, 0, false, &reads, &log);
    if (!why || strcmp(why, "FAST store link"))
        return 5;
    fprintf(stderr, "log with clip: %s\n", why);
#endif
    return 0;
}
