#include "x64.h"
#include <assert.h>
#include <stdio.h>

extern const rl_unit rl_unit_orbis;
static uint8_t memory[0x810000];
int main(int argc, char **argv)
{
    static const rl_guest_desc guest = {
        .name = "absolute", .page_size = 4096, .address_bits = 47, .tick_hz = 1000000000};
    assert(rl_core_init(&guest, rl_x64_cpu()) == 0);
    rl_units_reset();
    const rl_unit *units[] = {&rl_unit_orbis};
    assert(rl_units_register(units, 1) == 0);
    struct rl_thread *t = rl_thread_alloc();
    assert(t);
    rl_thread_bind(t);
    rl_ctx *c = t->ctx;
    const uint64_t entry = 0x800000;
    rl_fn f = rl_lookup(c, entry);
    assert(f != rl_dispatch_miss);
    assert(argc == 2);
    FILE *image = fopen(argv[1], "rb");
    assert(image);
    assert(fread(memory + entry, 1, sizeof(memory) - entry, image) >= 0x4020);
    assert(fclose(image) == 0);
    for (int i = 0; i < 4; i++) {
        c->r[4] = 0x8000;
        c->r[6] = i & 1;
        c->r[7] = i < 2;
        rl_st64(memory, 0x8000, 0x123456);
        assert(f(c, memory) == 0x123456);
        assert(c->r[0] == (uint64_t)i + 1);
    }
    c->r[4] = 0x8000;
    c->r[6] = 0;
    c->r[7] = 1;
    rl_st64(memory, entry + 0x4000, entry + 35);
    assert(f(c, memory) == 0x123456);
    assert(c->r[0] == 3);
    c->r[4] = 0x8000;
    c->r[6] = 0;
    c->r[7] = 1;
    rl_st64(memory, entry + 0x4000, entry + 24);
    assert(f(c, memory) == RL_PENDING);
    assert(c->pc == entry + 24);
    puts("original=4 changed_valid=1 invalid_pending=1");
    return 0;
}
