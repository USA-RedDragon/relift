#include "crash.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>

int main(void)
{
    unsigned char context[256] = {0};
    uintptr_t caller[] = {0, 0x5678};
    uintptr_t pc = 0x1234, sp = (uintptr_t)caller, fp = sp, frames[4] = {0};
    memcpy(context + 0xe0, &pc, sizeof pc);
    memcpy(context + 0xf8, &sp, sizeof sp);
    memcpy(context + 0x88, &fp, sizeof fp);
    assert(rl_crash_walk_context(context, frames, 4) == 2);
    assert(frames[0] == pc && frames[1] == caller[1]);
    assert(rl_crash_walk_context(context, frames, 1) == 1);
    assert(rl_crash_walk_context(NULL, frames, 4) == 0);
    return 0;
}
