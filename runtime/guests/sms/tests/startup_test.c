#include "core.h"
#include "runner.h"
#include "smsmain.h"
#include <relift/z80/abi.h>

#if defined(__linux__)
static bool fail_thread;
struct rl_thread *__real_rl_thread_alloc(void);
struct rl_thread *__wrap_rl_thread_alloc(void);
struct rl_thread *__wrap_rl_thread_alloc(void)
{
    if (fail_thread) {
        fail_thread = false;
        return NULL;
    }
    return __real_rl_thread_alloc();
}

static uint64_t exit_guest(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return rl_pend_exit_process(c, 23);
}

TEST(sms_start_can_retry_after_thread_failure)
{
    static const rl_fn_entry irq[] = {
        {RL_Z80_ENTRY, 1, 0, exit_guest}, {RL_Z80_ENTRY + 1, 1, 0, exit_guest},
        {RL_Z80_ENTRY + 2, 1, 0, exit_guest}, {RL_Z80_ENTRY + 3, 1, 0, exit_guest},
    };
    static const rl_fn_entry entry = {0, 1, 0, exit_guest};
    static const rl_unit irqs = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .image_id = {1},
                                 .fn_count = 4, .fns = irq};
    static const rl_unit code = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = &entry};
    static const rl_sms_rom_unit units[] = {{.unit = &code}};
    uint8_t rom[0x8000] = {0};
    rl_sms_program p = {.rom = rom, .rom_len = sizeof rom, .system = SMS_SYSTEM_GG, .mapper = SMS_MAPPER_SEGA,
                        .entries = &irqs, .roms = units, .rom_count = 1};
    fail_thread = true;
    CHECK_EQ(rl_sms_run(&p, NULL, 0, NULL, NULL), 1);
    CHECK(!fail_thread);
    CHECK(!rl_dispatch_image() && !rl_dispatch_find(RL_Z80_ENTRY));
    CHECK_EQ(rl_dispatch_set(RL_Z80_ENTRY, exit_guest), -1);
    CHECK_EQ(rl_sms_run(&p, NULL, 0, NULL, NULL), 23);
    CHECK(rl_dispatch_image() && rl_dispatch_find(RL_Z80_ENTRY) == exit_guest);
}
#endif
