/**
 * @file ordered.c
 * @brief Two lifted-style CPUs at the DS clock ratios. Both keep a live C stack
 * frame across repeated ordered accesses. Run with ordered.mjs.
 */
#include <relift/sched.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static unsigned accesses;

static void cpu(rl_sched_cpu *c, void *arg)
{
    const unsigned id = rl_sched_index(c);
    volatile unsigned frame[32];
    for (unsigned i = 0; i < 128; ++i) {
        frame[i % 32] = i + 512 * id;
        rl_sched_order(c);
        assert(frame[i % 32] == i + 512 * id);
        assert(accesses == 2 * i + id);
        ++accesses;
        if (id == 1 && i == 16 && getenv("TEST_CHILD_EXIT"))
            exit(37);
        assert(rl_sched_now(c) == 2 * i);
        rl_sched_clock(c)->budget -= 2 - id;
    }
    *(unsigned *)arg += 1;
}

int main(void)
{
    for (unsigned run = 0; run < 3; run++) {
        unsigned done = 0;
        accesses = 0;
        rl_sched_config cfg = {.ordered = true, .stack = 65536};
        rl_sched *s = rl_sched_create(&cfg);
        assert(s);
        for (unsigned id = 0; id < 2; ++id) {
            rl_sched_cpu *c = rl_sched_add_cpu(s, id + 1);
            assert(c);
            if (rl_sched_spawn(c, cpu, &done)) {
                fprintf(stderr, "failed to spawn CPU %u\n", id);
                return 1;
            }
        }
        int result = rl_sched_main(s);
        assert(result == 0);
        assert(done == 2 && accesses == 256);
        rl_sched_destroy(s);
    }
    puts("ordered fibers passed");
}
