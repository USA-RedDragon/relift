/**
 * @file synth_main.c
 * @brief The end-to-end run of test-ws: the synthetic cartridge of
 * guests/ws/guest/examples/synth_c.rs, lifted to C by that tool, linked with
 * the core, the V30MZ layer and the WonderSwan machine, and run from
 * FFFF:0000 in the post-boot state (no boot ROM) for six frames. It checks
 * the results the code's ALU, MUL and DIV loop wrote to internal RAM
 * against values computed by hand (see synth_c.rs), the VBlank count its
 * handler kept, the done marker and the interrupts the CPU layer took, and
 * prints one line with them.
 */
#include <stdio.h>
#include <string.h>

#include "wsrun.h"

extern const rl_ws_code rl_ws_test_code;
extern const uint8_t rl_ws_test_rom[];
extern const size_t rl_ws_test_rom_len;

#define FRAMES 6u

static bool stop_at(rl_ws *h, uint64_t frame)
{
    (void)h;
    return frame + 1u >= FRAMES;
}

static unsigned word(const uint8_t *mem, uint32_t a) { return (unsigned)mem[a] | (unsigned)mem[a + 1u] << 8; }

int main(int argc, char **argv)
{
    static const unsigned want[15] = {0x0F19, 0x00C8, 0x0000, 0x0F1C, 0x00FA, 0x0000, 0x0F1F, 0x014D,
                                      0x0001, 0x0F02, 0x01F4, 0x0000, 0x0F05, 0x03E8, 0x0000};
    if (rl_core_init(rl_ws_guest(), rl_v30mz_cpu()) != 0)
        return 10;
    static rl_ws h;
    ws_config cfg = {.color = true, .rom = rl_ws_test_rom, .rom_len = rl_ws_test_rom_len};
    rl_ws_code code = rl_ws_test_code;
    if (code.iram_count != 1 || code.irams[0].count != 1)
        return 12;
    rl_ws_iram_group group = code.irams[0];
    rl_ws_iram_insn insn = group.insns[0];
    if (argc == 2 && strcmp(argv[1], "--mismatch") == 0) {
        insn.bytes[4] ^= 1u;
        group.insns = &insn;
        code.irams = &group;
    }
    if (rl_ws_init(&h, &cfg, &code) != 0)
        return 11;
    h.on_frame = stop_at;
    int rc = rl_ws_run(&h);
    const rl_pending *p = &rl_common(h.ctx)->pend;
    if (rc == RL_PENDING && p->kind == RL_PEND_EXIT_PROCESS && p->code == RL_EXIT_SOFTWARE) {
        rl_ws_free(&h);
        return RL_EXIT_SOFTWARE;
    }
    unsigned bad = 0;
    for (unsigned i = 0; i < 15u; i++)
        if (word(h.mem, 0x1000u + 2u * i) != want[i]) {
            printf("result %u: %04x, want %04x\n", i, word(h.mem, 0x1000u + 2u * i), want[i]);
            bad++;
        }
    unsigned count = word(h.mem, 0x0F00), marker = word(h.mem, 0x0F02);
    printf("rc=%d kind=%u frames=%llu vblanks=%u marker=%04x irqs=%llu raised=%u sp=%04x ivt=%04x:%04x results=%s "
           "cycles=%llu bank_dispatches=%llu iram_dispatches=%llu\n",
           rc, (unsigned)rl_common(h.ctx)->pend.kind, (unsigned long long)h.m.frames, count, marker,
           (unsigned long long)h.stats.irqs, h.m.raised[WS_IRQ_VBLANK], h.ctx->sp, word(h.mem, 0x9A), word(h.mem, 0x98),
           bad ? "BAD" : "ok", (unsigned long long)rl_sched_cycles(h.cpu), (unsigned long long)h.stats.bank_dispatches,
           (unsigned long long)h.stats.iram_dispatches);
    bool pass = rc == RL_PENDING && p->kind == RL_PEND_EXIT_PROCESS && !p->code && h.m.frames == FRAMES &&
                h.stats.iram_dispatches == 1 && !bad && count == 3u && marker == 0xAA55u && h.stats.irqs == 3u &&
                h.ctx->sp == 0x2000u;
    rl_ws_free(&h);
    printf("%s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
