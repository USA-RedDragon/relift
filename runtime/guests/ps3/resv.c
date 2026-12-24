/**
 * @file resv.c
 * @brief The Cell reservation granule shared by the PPU and the SPUs
 * (ps3-guest.md section 5.2): an SPU 128-byte line reservation is the
 * generations of the line's eight 16-byte slots of the PowerPC layer's
 * rl_ppc_excl_gen, the slots lwarx, ldarx, stwcx. and stdcx. use. A PPU
 * conditional store bumps its slot, so an SPU putllc over the line fails;
 * an SPU putllc or put bumps every slot of its lines, so a PPU stwcx. after
 * it fails. The slots are hashed by address: a collision makes a
 * conditional store fail spuriously, never succeed falsely, since every
 * check compares each slot's generation exactly.
 */
#include "ps3.h"
#include "ppc.h"

#include <string.h>

#define SLOTS (RL_PS3_LINE / 16u)

void rl_ps3_resv_snapshot(uint64_t line, uint32_t gens[RL_PS3_LINE / 16u])
{
    for (unsigned i = 0; i < SLOTS; i++) {
        uint32_t g;
        while ((g = __atomic_load_n(rl_ppc_excl_slot(line + 16u * i), __ATOMIC_SEQ_CST)) & 1u)
            rl_host_yield();
        gens[i] = g;
    }
}

static void store_line(uint8_t *dst, const uint8_t *src)
{
    for (unsigned i = 0; i < RL_PS3_LINE; i += 8) {
        uint64_t v;
        memcpy(&v, src + i, 8);
        __atomic_store_n((uint64_t *)(void *)(dst + i), v, __ATOMIC_RELAXED);
    }
}

bool rl_ps3_resv_commit(uint64_t line, const uint32_t gens[RL_PS3_LINE / 16u], const uint8_t *seen, uint8_t *dst,
                        const uint8_t *src)
{
    uint32_t held[SLOTS];
    bool ok = true;
    for (unsigned i = 0; i < SLOTS; i++) {
        held[i] = rl_ppc_excl_lock(line + 16u * i);
        ok = ok && held[i] == gens[i];
    }
    for (unsigned i = 0; ok && i < RL_PS3_LINE; i += 8) {
        uint64_t now = __atomic_load_n((const uint64_t *)(const void *)(dst + i), __ATOMIC_RELAXED), was;
        memcpy(&was, seen + i, 8);
        ok = now == was;
    }
    if (ok)
        store_line(dst, src);
    for (unsigned i = SLOTS; i-- > 0;)
        rl_ppc_excl_unlock(line + 16u * i, held[i], ok);
    return ok;
}

void rl_ps3_resv_touch(uint64_t ea, uint64_t size)
{
    if (!size)
        return;
    for (uint64_t g = ea & ~UINT64_C(15); g < ea + size; g += 16)
        rl_ppc_excl_unlock(g, rl_ppc_excl_lock(g), 1);
}
