#include "runner.h"
#include "cpu.h"
#include "gbamain.h"
#include "../../../../host/wasm/channel.h"
#include "../../../../host/wasm/menu_host.h"

static bool input, exposed;
bool rl_channel_open(void) { return true; }
bool rl_channel_keys(uint32_t *mask)
{
    exposed = rl_gba_run_current() != NULL;
    *mask = 0;
    return input;
}
bool rl_channel_video(uint16_t w, uint16_t h, const uint8_t *rgb)
{
    (void)w;
    (void)h;
    (void)rgb;
    return false;
}

void rl_wasm_input_declare(const rl_port_decl *ports, uint32_t count) { (void)ports; (void)count; }
void rl_wasm_menu_start(const char *id, const char *name, int argc, char **argv)
{
    (void)id;
    (void)name;
    (void)argc;
    (void)argv;
}
void rl_wasm_menu_save(void (*save)(void)) { (void)save; }
bool rl_wasm_menu_frame(void) { return false; }
uint32_t rl_wasm_pad_bits(const char *const *controls, uint32_t count) { (void)controls; (void)count; return 0; }
void rl_wasm_battery_prepare(void) {}

int relift_info_main(void);
uint32_t relift_width(void);
uint32_t relift_height(void);
double relift_frame_ms(void);
int wasm_gba_main(const rl_gba_program *p, int argc, char **argv);
#define rl_gba_main wasm_gba_main
#define export_name(x) unused
#include "../../../../host/wasm/gba.c"
#undef export_name
#undef rl_gba_main

static bool entered;
static uint64_t entry(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    entered = true;
    return RL_OK;
}

TEST(wasm_gba_start_can_retry_after_channel_closes)
{
    const rl_fn_entry fn = {0x08000000, 4, 0, entry};
    const rl_unit u = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .image_id = {1}, .fns = &fn, .fn_count = 1};
    const rl_unit *units[] = {&u};
    uint8_t rom[0x400] = {0};
    const rl_gba_program p = {.rom = rom, .rom_len = sizeof rom, .units = units, .unit_count = 1};
    CHECK_EQ(wasm_gba_main(&p, 0, NULL), 0);
    CHECK(!exposed);
    CHECK(!entered && !rl_dispatch_image() && !rl_dispatch_find(fn.guest_addr));
    CHECK(!rl_gba_run_current() && !rl_thread_current());
    CHECK_EQ(rl_dispatch_set(fn.guest_addr, entry), -1);
    input = true;
    CHECK_EQ(wasm_gba_main(&p, 0, NULL), 0);
    CHECK(entered && rl_dispatch_image() && rl_dispatch_find(fn.guest_addr) == entry);
}
