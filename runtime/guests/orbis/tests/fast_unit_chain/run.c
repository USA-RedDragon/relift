/** @file run.c
 * @brief Supply explicit authored inputs at the shared dispatch boundary. */
#include "../../fast_run.c"
#include "chain.h"

const char *chain_run(const rl_fast_unit_match *fixture, const rl_fast_wave *start,
                      const rl_fast_inputs *in, chain_receipt *result)
{
    const rl_fast_wave *waves[] = { start };
    if (result->pair.candidate != &fixture->pin->candidate || result->pair.variant != fixture->variant ||
        result->pair.variant->waves != 1 || in->count != 1 || result->geometry.buffer.buffer)
        return "chain identity";
    const fast_request request = {
        .candidate = result->pair.candidate, .variant = fixture->variant, .launch = &fixture->snapshot.launch,
        .wave = waves, .unit = &fixture->snapshot.group, .pin = fixture->pin,
    };
    return compute(&request, in, &result->token, &result->geometry);
}
