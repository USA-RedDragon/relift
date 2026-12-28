#include "core.h"
#include "runner.h"
#include "smsmain.h"
#include <relift/ports.h>
#include <relift/sms/run.h>
#include <relift/z80/abi.h>

static uint8_t genesis_port_reads[4];

static uint64_t genesis_port_guest(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    genesis_port_reads[0] = rl_sms_in(c, 0xDC);
    genesis_port_reads[1] = rl_sms_in(c, 0xDD);
    rl_sms_out(c, 0x3F, 0x05);
    genesis_port_reads[2] = rl_sms_in(c, 0xDC);
    genesis_port_reads[3] = rl_sms_in(c, 0xDD);
    return rl_pend_exit_process(c, 23);
}

static void genesis_port_snapshot(void *user, rl_input_snapshot *s)
{
    (void)user;
    *s = (rl_input_snapshot){.pads = {
        {.connected = true, .buttons = (1u << RL_BTN_DPAD_UP) | (1u << RL_BTN_SOUTH) | (1u << RL_BTN_WEST)},
        {.connected = true, .buttons = (1u << RL_BTN_DPAD_DOWN) | (1u << RL_BTN_EAST) | (1u << RL_BTN_START)},
    }};
}

TEST(sms_genesis_slot_native_host_routes_both_gamepads_to_guest_ports)
{
    static const rl_fn_entry irq[] = {
        {RL_Z80_ENTRY, 1, 0, genesis_port_guest}, {RL_Z80_ENTRY + 1, 1, 0, genesis_port_guest},
        {RL_Z80_ENTRY + 2, 1, 0, genesis_port_guest}, {RL_Z80_ENTRY + 3, 1, 0, genesis_port_guest},
    };
    static const rl_fn_entry entry = {0, 1, 0, genesis_port_guest};
    static const rl_unit irqs = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .name = "m3-ports-irq",
                                 .fn_count = 4, .fns = irq};
    static const rl_unit code = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .name = "m3-ports",
                                 .fn_count = 1, .fns = &entry};
    static const rl_sms_rom_unit units[] = {{.unit = &code}};
    static const uint8_t cart[0x4000];
    const rl_sms_program p = {.rom = cart, .rom_len = sizeof cart, .system = SMS_SYSTEM_MS, .genesis_slot = true,
                              .entries = &irqs, .roms = units, .rom_count = 1};
    char *argv[] = {"sms-genesis-pads", "--headless", "--no-save", "--no-audio", NULL};
    rl_ports_reset();
    rl_input_set_source(genesis_port_snapshot, NULL);
    const int rc = rl_sms_main(&p, 4, argv);
    rl_input_set_source(NULL, NULL);
    rl_ports_reset();
    CHECK_EQ(rc, 23);
    CHECK_EQ(genesis_port_reads[0], 0x6E);
    CHECK_EQ(genesis_port_reads[1], 0xF7);
    CHECK_EQ(genesis_port_reads[2], 0x62);
    CHECK_EQ(genesis_port_reads[3], 0x34);
}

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
