#include "runner.h"
#include "mdpins.h"
#include "machine_internal.h"
#include "m68k.h"
#include "md_main.h"
#include "run/genesismain.h"
#include <relift/filesave.h>
#include <relift/settings.h>

static md_machine machine;
static const rl_guest_desc guest = {.name = "md", .page_size = 4096, .address_bits = 32, .tick_hz = MD_MCLK_PAL};
static const uint8_t rom[65536] = {0};

TEST(md_machine_68000_tas_does_not_write_on_the_default_console)
{
    md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom}};
    CHECK(md_console_declare());
    const rl_setting_def *def = rl_settings_def("genesis.board");
    CHECK(def && def->apply == RL_APPLY_START && def->audience == RL_AUDIENCE_DEBUG && rl_setting_enum(def->key) == 0u);
    CHECK(!rl_settings_def("genesis.model3_va2"));
    CHECK_EQ(md_start(&machine, &cfg), 0);
    md_bus_write16(&machine.bus, 0, 0xff0040, 0x1a05);
    rl_ctx *ctx = machine.state->main_thread->ctx;
    CHECK_EQ(rl_m68k_tas(ctx, machine.state->mem, 0xff0041), 0x05u);
    CHECK_EQ(md_bus_read16(&machine.bus, 0, 0xff0040), 0x1a05u);
    md_machine_free(&machine);
}

TEST(md_machine_model3_va2_tas_writes_back_only_the_selected_byte)
{
    md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom}};
    CHECK(md_console_declare());
    char *args[] = {"fixture", "--relift-set", "genesis.board=genesis3-va2"};
    rl_settings_args(3, args);
    CHECK_EQ(md_start(&machine, &cfg), 0);
    md_bus_write16(&machine.bus, 0, 0xff0040, 0x1a05);
    rl_ctx *ctx = machine.state->main_thread->ctx;
    CHECK_EQ(rl_m68k_tas(ctx, machine.state->mem, 0xff0041), 0x05u);
    CHECK_EQ(md_bus_read16(&machine.bus, 0, 0xff0040), 0x1a85u);
    CHECK_EQ(rl_m68k_tas(ctx, machine.state->mem, 0xff0040), 0x1au);
    CHECK_EQ(rl_m68k_tas(ctx, machine.state->mem, 0xff0040), 0x9au);
    CHECK_EQ(md_bus_read16(&machine.bus, 0, 0xff0040), 0x9a85u);
    md_machine_free(&machine);
}

static void check_ext_connector(bool model3)
{
    md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom}};
    CHECK(md_console_declare());
    char *args[] = {"fixture", "--relift-set", "genesis.ext.device=pad3", "--relift-set",
                    model3 ? "genesis.board=genesis3-va2" : "genesis.board=md1-va0-va5"};
    rl_settings_args(5, args);
    CHECK_EQ(md_start(&machine, &cfg), 0);
    md_accessories accessories;
    md_accessories_attach(&accessories, &machine.io);
    md_io_set_buttons(&machine.io, 0, MD_PAD_UP);
    md_io_set_buttons(&machine.io, 2, MD_PAD_UP);
    CHECK_EQ(md_bus_read8(&machine.bus, 0, 0xa10003u) & 1u, 0u);
    CHECK_EQ(md_bus_read8(&machine.bus, 0, 0xa10007u) & 1u, model3 ? 1u : 0u);

    md_bus_write8(&machine.bus, 0, 0xa1000du, 0x80u);
    CHECK_EQ(md_bus_read8(&machine.bus, 0, 0xa1000du), 0x80u);
    md_io_drive(&machine.io, 2, 1, md_pin_bit(8), 0u);
    CHECK_EQ(md_bus_read8(&machine.bus, 1, 0xa10007u) & 0x40u, model3 ? 0x40u : 0u);
    CHECK_EQ(md_io_irq_at(&machine.io, 1), !model3);
    md_io_ack_external(&machine.io);
    md_io_drive(&machine.io, 2, 2, 0, 0);

    md_bus_write8(&machine.bus, 3, 0xa1001fu, 0x28u);
    CHECK_EQ(md_bus_read8(&machine.bus, 3, 0xa1001fu), 0x28u);
    uint64_t start = 4;
    md_io_drive(&machine.io, 2, start, md_pin_bit(6), 0u);
    for (unsigned i = 0; i < 8; i++)
        md_io_drive(&machine.io, 2, start + (i + 1) * (uint64_t)MD_MCLK_NTSC / 4800u, md_pin_bit(6),
                    (0x96u >> i) & 1u ? md_pin_bit(6) : 0u);
    md_io_drive(&machine.io, 2, start + 9ull * MD_MCLK_NTSC / 4800u, md_pin_bit(6), md_pin_bit(6));
    uint64_t end = start + (19ull * MD_MCLK_NTSC + 9599u) / 9600u;
    CHECK_EQ(md_bus_read8(&machine.bus, end, 0xa1001fu), model3 ? 0x28u : 0x2au);
    if (!model3)
        CHECK_EQ(md_bus_read8(&machine.bus, end, 0xa1001du), 0x96u);
    md_accessories_free(&accessories, &machine.io);
    md_machine_free(&machine);
}

TEST(md_machine_early_console_ext_connector_receives_device_and_serial_signals)
{
    check_ext_connector(false);
}

TEST(md_machine_model3_va2_keeps_the_ext_uart_but_cannot_connect_a_device)
{
    check_ext_connector(true);
}

TEST(md_machine_power_on_seed_reaches_work_and_sound_ram_but_not_cartridge_storage)
{
    uint8_t save[128] = {0x7c};
    md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom, .sram = save, .sram_size = sizeof save}};
    CHECK(md_console_declare());
    char *args[] = {"fixture", "--relift-set", "genesis.ram_seed=1"};
    rl_settings_args(3, args);
    CHECK_EQ(md_start(&machine, &cfg), 0);
    CHECK_EQ(md_bus_read16(&machine.bus, 0, 0xff0000), 0x3c5e);
    CHECK_EQ(md_bus_read16(&machine.bus, 0, 0xe00000), 0x3c5e);
    CHECK_EQ(md_bus_read8(&machine.bus, 0, 0xffffff), 0x38);
    CHECK_EQ(md_bus_z80_read(&machine.bus, 0, 0), 0xef);
    CHECK_EQ(md_bus_z80_read(&machine.bus, 0, 0x2000), 0xef);
    CHECK_EQ(md_bus_z80_read(&machine.bus, 0, 0x1fff), 0x27);
    CHECK_EQ(md_bus_read16(&machine.bus, 0, 0), 0);
    CHECK_EQ(save[0], 0x7c);
    CHECK_EQ(save[127], 0);
    md_machine_free(&machine);
}

TEST(md_machine_routes_pad_and_region_through_the_main_bus)
{
    md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom}, .pal = true};
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    CHECK_EQ(md_machine_master_of(&machine, 105), 105);
    CHECK_EQ(md_bus_read8(&machine.bus, 0, 0xa10001), 0xe0);
    md_io_set_buttons(&machine.io, 0, MD_PAD_UP);
    CHECK_EQ(md_bus_read8(&machine.bus, 0, 0xa10003) & 1, 0);
    md_machine_free(&machine);
}

TEST(md_machine_sports_pad_clocks_signed_motion_and_independent_buttons)
{
    md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom}};
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    md_io_connect(&machine.io, 1, MD_IO_SPORTS_PAD_RELATIVE);
    md_accessories accessories = {0};
    const uint16_t buttons[RL_INPUT_PADS] = {0};
    rl_input_snapshot sample = {.pointer = {.dx = -38, .dy = -17, .buttons = 1u << RL_PTR_LEFT}};
    md_accessories_sample(&accessories, &machine.io, &sample, buttons);
    md_bus_write8(&machine.bus, 0, 0xa10005u, 0x40u);
    md_bus_write8(&machine.bus, 0, 0xa1000bu, 0x40u);
    static const uint8_t packets[][4] = {{0xd, 0xa, 1, 1}, {0, 0xa, 0xe, 0xa}, {0, 0, 0, 0}};
    uint64_t now = 0;
    for (unsigned packet = 0; packet < 3; ++packet) {
        for (unsigned nibble = 0; nibble < 4; ++nibble) {
            md_bus_write8(&machine.bus, now, 0xa10005u, nibble & 1u ? 0x40u : 0u);
            now += (MD_MCLK_NTSC * (nibble ? 40ull : 80ull) + 999999u) / 1000000u;
            const uint8_t pins = packet == 0 && nibble == 0 ? 0x20u : packet == 2 ? 0x30u : 0x10u;
            CHECK_EQ(md_bus_read8(&machine.bus, now, 0xa10005u) & 0x3fu, pins | packets[packet][nibble]);
            CHECK_EQ(md_bus_read8(&machine.bus, now + 1, 0xa10005u) & 0x3fu, pins | packets[packet][nibble]);
            if (packet == 0 && nibble == 0) {
                sample.pointer.dx = 10;
                sample.pointer.dy = 22;
                sample.pointer.buttons = 1u << RL_PTR_RIGHT;
                md_accessories_sample(&accessories, &machine.io, &sample, buttons);
            } else if (packet == 1 && nibble == 3) {
                sample.pointer.dx = sample.pointer.dy = 0;
                sample.pointer.buttons = 0;
                md_accessories_sample(&accessories, &machine.io, &sample, buttons);
            }
            now += 2;
        }
    }
    md_machine_free(&machine);
}

TEST(md_machine_psg_uses_the_low_byte_of_all_four_ports)
{
    md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom}};
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    for (uint32_t i = 0; i < 4; i++) {
        md_bus_write8(&machine.bus, 0, 0xc00011 + 2*i, (uint8_t)(0x90 + i));
        CHECK_EQ(machine.state->psg.s.tone[0].volume, i);
        md_bus_write8(&machine.bus, 0, 0xc00010 + 2*i, 0x9f);
        CHECK_EQ(machine.state->psg.s.tone[0].volume, i);
    }
    md_machine_free(&machine);
}

TEST(md_machine_debug_selects_a_constant_psg_volume)
{
    md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom}};
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    sms_psg *p = &machine.state->psg;
    for (unsigned i = 0; i < 4; i++) {
        md_bus_write8(&machine.bus, i * 240, 0xc00011, (uint8_t)(0x90 + 32 * i + i));
        md_bus_write16(&machine.bus, i * 240, 0xc0001c, (uint16_t)(0x200 | i << 10));
    }
    md_bus_write16(&machine.bus, 960, 0xc0001c, 0);
    md_bus_write8(&machine.bus, 1200, 0xc00013, 0x9f);
    sms_psg_sample out[5];
    CHECK_EQ(sms_psg_drain(p, out, 5), 5);
    for (unsigned i = 0; i < 4; i++) {
        CHECK(out[i].left == p->level[i]);
        for (unsigned j = 0; j < 4; j++)
            CHECK_EQ(out[i].att[j], i);
    }
    CHECK(out[4].left < 1.0);
    md_machine_free(&machine);
}

TEST(md_machine_debug_clock_changes_both_z80_and_psg_without_retiming_old_samples)
{
    md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom}};
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    md_machine *m = &machine;
    md_bus_write16(&m->bus, 0, 0xc00018, 0x100);
    md_bus_write16(&m->bus, 240, 0xc0001c, 1);
    rl_sched_stall(m->z80_cpu, 1);
    CHECK_EQ(rl_sched_now(m->z80_cpu), 7);
    md_bus_write8(&m->bus, 351, 0xc00011, 0x90);
    CHECK_EQ(m->state->psg.s.samples, 1);
    md_bus_write8(&m->bus, 352, 0xc00013, 0x9f);
    CHECK_EQ(m->state->psg.s.samples, 2);
    md_bus_write16(&m->bus, 464, 0xc0001c, 0);
    rl_sched_stall(m->z80_cpu, 1);
    CHECK_EQ(rl_sched_now(m->z80_cpu), 22);
    md_bus_write8(&m->bus, 704, 0xc00011, 0x91);
    CHECK_EQ(m->state->psg.s.samples, 4);
    CHECK_EQ(m->state->audio.psg_n, 3);
    md_machine_free(m);
}

static void clock_config(void *opaque, rl_sched_config *cfg, uint64_t *ticks)
{
    (void)opaque;
    cfg->ordered = true;
    *ticks = 500000;
}

TEST(md_machine_expansion_clock_dma_and_interrupt_wiring)
{
    static const uint8_t src[65536] = {[0x2000] = 0xab, [0x2001] = 0xcd};
    const md_machine_expansion expansion = {.sched_config = clock_config};
    md_machine_config cfg = {.cart = {.rom = src, .rom_size = sizeof src}, .expansion = &expansion};
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    md_machine *m = &machine;
    CHECK_EQ(md_machine_master_of(m, 1500001), 3);
    CHECK_EQ(md_bus_read8(&m->bus, 0, 0xa10001), 0x80);
    md_machine_irq2(m);
    CHECK_EQ(m->state->main_thread->ctx->irq_level, 2);
    CHECK_EQ(m->state->main_ints->ack(m, 2), RL_M68K_AUTOVECTOR);
    CHECK_EQ(m->state->main_thread->ctx->irq_level, 0);
    static const uint16_t words[] = {0x8114, 0x8f02, 0x9380, 0x9400, 0x9500, 0x9610, 0x9700, 0x7000, 0x0080};
    for (size_t i = 0; i < sizeof words / sizeof *words; i++)
        md_bus_write16(&m->bus, 0, 0xc00004, words[i]);
    CHECK(m->bus.dma_until > 0);
    md_machine_charge(m);
    CHECK_EQ(md_machine_master_of(m, rl_sched_now(m->main_cpu)),
             (m->bus.dma_until + MD_M68K_DIV - 1) / MD_M68K_DIV * MD_M68K_DIV);
    md_vdp_run(&m->vdp, m->bus.dma_until + 2000);
    CHECK_EQ(m->vdp.vram[0x1800], 0xabcd);
    rl_sched_stall(m->z80_cpu, 1);
    CHECK_EQ(md_machine_master_of(m, rl_sched_now(m->z80_cpu)), 15);
    md_machine_free(m);
}

static uint64_t receive_byte(md_machine *m, uint64_t start, uint8_t value)
{
    md_io_drive(&m->io, 0, start, md_pin_bit(9), 0);
    for (unsigned i = 0; i < 8; i++)
        md_io_drive(&m->io, 0, start + (i + 1) * (uint64_t)MD_MCLK_NTSC / 4800, md_pin_bit(9),
                    value & (1u << i) ? md_pin_bit(9) : 0);
    md_io_drive(&m->io, 0, start + 9ull * MD_MCLK_NTSC / 4800, md_pin_bit(9), md_pin_bit(9));
    return start + (19ull * MD_MCLK_NTSC + 9599) / 9600;
}

TEST(md_machine_routes_uart_receive_and_parallel_th_to_level_two)
{
    const md_machine_expansion expansion = {.sched_config = clock_config};
    const md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom}, .expansion = &expansion};
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    md_machine *m = &machine;
    rl_ctx *ctx = m->state->main_thread->ctx;
    CHECK_EQ(m->ticks_per_master, 500000);
    md_bus_write16(&m->bus, 0, 0xc00004, 0x8104);
    md_bus_write8(&m->bus, 0, 0xa10013, 0x28);
    uint64_t now = receive_byte(m, 1, 0x96);
    rl_event *video = &m->state->video;
    video->fire(m->sched, video, (now - 1) * m->ticks_per_master);
    CHECK_EQ(md_bus_read8(&m->bus, now - 1, 0xa10013), 0x28);
    video->fire(m->sched, video, now * m->ticks_per_master);
    CHECK_EQ(md_bus_read8(&m->bus, now, 0xa10013), 0x2a);
    CHECK_EQ(ctx->irq_level, 0);
    md_bus_write16(&m->bus, now, 0xc00004, 0x8b08);
    CHECK_EQ(ctx->irq_level, 2);
    CHECK_EQ(md_bus_read8(&m->bus, now, 0xa10011), 0x96);
    CHECK_EQ(ctx->irq_level, 0);

    now++;
    md_bus_write8(&m->bus, now, 0xa10009, 0x80);
    md_io_drive(&m->io, 0, now, md_pin_bit(7), 0);
    video->fire(m->sched, video, now * m->ticks_per_master);
    CHECK_EQ(ctx->irq_level, 2);
    CHECK_EQ(m->state->main_ints->ack(m, 2), RL_M68K_AUTOVECTOR);
    CHECK_EQ(ctx->irq_level, 0);

    now = receive_byte(m, now + 1, 0x5a);
    video->fire(m->sched, video, now * m->ticks_per_master);
    CHECK_EQ(ctx->irq_level, 2);
    md_machine_irq2(m);
    CHECK_EQ(m->state->main_ints->ack(m, 2), RL_M68K_AUTOVECTOR);
    CHECK_EQ(ctx->irq_level, 2);
    CHECK_EQ(md_bus_read8(&m->bus, now, 0xa10013), 0x2a);
    md_machine_irq2(m);
    CHECK_EQ(md_bus_read8(&m->bus, now, 0xa10011), 0x5a);
    CHECK_EQ(ctx->irq_level, 2);
    md_bus_write16(&m->bus, now, 0xc00004, 0x8b00);
    CHECK_EQ(ctx->irq_level, 2);
    CHECK_EQ(m->state->main_ints->ack(m, 2), RL_M68K_AUTOVECTOR);
    CHECK_EQ(ctx->irq_level, 0);
    md_machine_free(m);
}

enum {
    PIN_IRQ_RESUME = 0x200,
    PIN_IRQ_LOG = 0xff0040,
    PIN_IRQ_BYTE = 0x96,
};

struct pin_irq_fixture {
    bool serial;
    unsigned edge;
};

static void pin_irq_drive(rl_sched *s, rl_event *e, uint64_t when)
{
    struct pin_irq_fixture *probe = e->opaque;
    if (!probe->serial) {
        md_io_drive(&machine.io, 0, when, md_pin_bit(7), 0);
        return;
    }
    unsigned edge = probe->edge++;
    bool high = edge == 9 || (edge && (PIN_IRQ_BYTE & (1u << (edge - 1))));
    md_io_drive(&machine.io, 0, when, md_pin_bit(9), high ? md_pin_bit(9) : 0);
    if (edge < 9)
        rl_sched_post(s, e, 3420 + (edge + 1) * (uint64_t)MD_MCLK_NTSC / 4800);
}

static RL_LIFTED(pin_irq_reset)
{
    rl_m68k_set_sr(c, 0x2000);
    c->isp = 0xfffff0;
    md_main_write(c, mem, 0xc00004, 2, 0x0481);
    md_main_write(c, mem, 0xc00004, 2, 0x088b);
    md_main_write(c, mem, 0xa10009, 1, 0x80);
    md_main_write(c, mem, 0xa10013, 1, 0x28);
    for (;;) {
        c->time.budget -= 16;
        if (rl_sync(c, mem, PIN_IRQ_RESUME))
            return RL_PENDING;
        if (c->d0)
            md_main_write(c, mem, PIN_IRQ_LOG + 4, 1, 0xa5);
    }
}

static RL_LIFTED(pin_irq_handler)
{
    md_main_write(c, mem, PIN_IRQ_LOG, 1, ++c->d0);
    md_main_write(c, mem, PIN_IRQ_LOG + 1, 1, c->level);
    uint8_t status = (uint8_t)md_main_read(c, mem, 0xa10013, 1);
    md_main_write(c, mem, PIN_IRQ_LOG + 2, 1, status);
    if (status & 2u)
        md_main_write(c, mem, PIN_IRQ_LOG + 3, 1, md_main_read(c, mem, 0xa10011, 1));
    for (unsigned i = 0; i < 4; i++)
        mem[c->isp - 4 + i] = (uint8_t)(c->ret >> (24 - 8 * i));
    rl_m68k_set_sr(c, 0x2000);
    return RL_OK;
}

static bool pin_irq_stop(void *opaque, md_machine *m, const int16_t *samples, size_t n)
{
    (void)opaque;
    (void)m;
    (void)samples;
    (void)n;
    return true;
}

enum { ACCESSORY_LOG = 0xff0400, ACCESSORY_DONE = 0xff04ff };

static RL_LIFTED(printer_detect)
{
    md_main_write(c, mem, 0xa1000b, 1, 0x40);
    uint8_t id = 0;
    for (unsigned phase = 0; phase < 2; ++phase) {
        md_main_write(c, mem, 0xa10005, 1, phase ? 0 : 0x40);
        uint32_t pins = md_main_read(c, mem, 0xa10005, 1);
        id = (uint8_t)((id << 2) | ((pins & 0x0c) ? 2 : 0) | ((pins & 3) ? 1 : 0));
    }
    md_main_write(c, mem, ACCESSORY_LOG, 1, id);
    if (id == 10) {
        md_main_write(c, mem, 0xa1000b, 1, 7);
        md_main_write(c, mem, 0xa10005, 1, 7);
        md_main_write(c, mem, ACCESSORY_LOG + 1, 1, md_main_read(c, mem, 0xa1000b, 1));
        md_main_write(c, mem, ACCESSORY_LOG + 2, 1, md_main_read(c, mem, 0xa10005, 1) & 0x0f);
    }
    md_main_write(c, mem, ACCESSORY_DONE, 1, 0xa5);
    for (;;) {
        c->time.budget -= 16;
        if (rl_sync(c, mem, RL_M68K_ENTRY))
            return RL_PENDING;
    }
}

static void start_accessory_probe(const rl_unit *unit, char *p1, char *p2, md_accessories *accessories)
{
    const rl_unit *units[] = {unit};
    const md_machine_config cfg = {
        .cart = {.rom = rom, .rom_size = sizeof rom}, .main_units = units, .main_count = 1, .frame = pin_irq_stop,
    };
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK(md_accessories_declare());
    char *args[] = {"fixture", "--relift-set", p1, "--relift-set", p2};
    rl_settings_args(5, args);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    md_accessories_attach(accessories, &machine.io);
}

static uint8_t accessory_result(uint32_t address)
{
    return md_bus_read8(&machine.bus, machine.vdp.clock, address);
}

TEST(md_machine_guest_identifies_and_sets_up_a_printer_in_port_two)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, printer_detect}};
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "printer",
    };
    for (unsigned plugged = 0; plugged < 2; ++plugged) {
        md_accessories accessories;
        start_accessory_probe(&unit, "genesis.p1.device=none",
                              plugged ? "genesis.p2.device=printer" : "genesis.p2.device=none", &accessories);
        CHECK_EQ(md_machine_run(&machine), 0);
        CHECK_EQ(accessory_result(ACCESSORY_DONE), 0xa5);
        CHECK_EQ(accessory_result(ACCESSORY_LOG), plugged ? 10 : 15);
        CHECK_EQ(accessory_result(ACCESSORY_LOG + 1), plugged ? 7 : 0);
        CHECK_EQ(accessory_result(ACCESSORY_LOG + 2), plugged ? 7 : 0);
        md_accessories_free(&accessories, &machine.io);
        md_machine_free(&machine);
    }
}

static void printer_send(rl_ctx *c, uint8_t *mem, uint8_t data)
{
    for (unsigned bit = 8; bit > 0; --bit) {
        unsigned pin = (data >> (bit - 1)) & 1u;
        md_main_write(c, mem, 0xa10005, 1, 0xfcu | pin);
        md_main_write(c, mem, 0xa10005, 1, 0xfeu | pin);
    }
    md_main_write(c, mem, 0xa10005, 1, 0xfb);
    md_main_write(c, mem, 0xa10005, 1, 0xff);
}

static RL_LIFTED(printer_pages)
{
    md_main_write(c, mem, 0xa10005, 1, 0xff);
    md_main_write(c, mem, 0xa1000b, 1, 7);
    static const uint8_t setup[] = {0x1b, 'A', 8, '\r', '\n', 0x1b, 'L', 1, 1};
    for (unsigned i = 0; i < sizeof setup; ++i)
        printer_send(c, mem, setup[i]);
    for (unsigned i = 0; i < 257; ++i)
        printer_send(c, mem, i == 0 ? 0x80 : i == 256 ? 1 : 0);
    static const uint8_t rest[] = {
        '\r', '\n', 0x1b, 'L', 1, 0, 0x20, '\r', '\n', 0x0c,
        0x1b, 'L', 2, 0, 0, 0x40, '\r', '\n', 0x1b, 'L', 1, 0, 1, 0x0c,
    };
    for (unsigned i = 0; i < sizeof rest; ++i)
        printer_send(c, mem, rest[i]);
    for (unsigned page = 3; page <= 10; ++page) {
        printer_send(c, mem, 0x1b);
        printer_send(c, mem, 'L');
        printer_send(c, mem, (uint8_t)page);
        printer_send(c, mem, 0);
        for (unsigned i = 0; i < page; ++i)
            printer_send(c, mem, i ? 0 : 0x80);
        printer_send(c, mem, 0x0c);
    }
    md_main_write(c, mem, ACCESSORY_DONE, 1, 0xa5);
    for (;;) {
        c->time.budget -= 16;
        if (rl_sync(c, mem, RL_M68K_ENTRY))
            return RL_PENDING;
    }
}

static void verify_print(const char *dir, const char *name, const char *header, unsigned width, unsigned height)
{
    char path[1024];
    CHECK(rl_file_save_path_in(path, sizeof path, dir, name));
    FILE *paper = rl_file_save_open(path);
    CHECK(paper != NULL);
    if (!paper)
        return;
    for (const char *ch = header; *ch; ++ch)
        CHECK_EQ(fgetc(paper), *ch);
    unsigned row_bytes = (width + 7u) / 8u;
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned repeat = 0; repeat < 2; ++repeat)
            for (unsigned x = 0; x < row_bytes; ++x) {
                unsigned dot = 0;
                if (width == 257u)
                    dot = ((y == 8u || y == 18u) && x == 0) || (y == 15u && x == 32u) ? 0x80 : 0;
                else if (width == 2u)
                    dot = y == 1u ? 0x40 : y == 15u ? 0x80 : 0;
                else
                    dot = y == 0 && x == 0 ? 0x80 : 0;
                CHECK_EQ(fgetc(paper), dot);
            }
    }
    CHECK_EQ(fgetc(paper), EOF);
    CHECK_EQ(fclose(paper), 0);
}

TEST(md_machine_guest_form_feed_ejects_ten_distinct_rasters)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, printer_pages}};
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "print pages",
    };
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "relift-print-pages-XXXXXX"));
    if (!dir.path[0])
        return;
    md_accessories accessories;
    start_accessory_probe(&unit, "genesis.p1.device=none", "genesis.p2.device=printer", &accessories);
    accessories.printer.output_dir = dir.path;
    CHECK_EQ(md_machine_run(&machine), 0);
    CHECK_EQ(accessory_result(ACCESSORY_DONE), 0xa5);
    CHECK(accessories.printer.job_dir != NULL);
    verify_print(accessories.printer.job_dir, "printer-2.pbm", "P4\n2 32\n", 2, 16);
    verify_print(accessories.printer.job_dir, "printer.pbm", "P4\n257 48\n", 257, 24);
    for (unsigned page = 3; page <= 10; ++page) {
        char filename[32], header[32];
        snprintf(filename, sizeof filename, "printer-%u.pbm", page);
        snprintf(header, sizeof header, "P4\n%u 16\n", page);
        verify_print(accessories.printer.job_dir, filename, header, page, 8);
    }
    CHECK(md_accessories_flush(&accessories, dir.path));
    md_accessories_free(&accessories, &machine.io);
    md_machine_free(&machine);
}

static RL_LIFTED(printer_busy_after_storage_failure)
{
    const uint32_t port = 0xa10005;
    md_main_write(c, mem, port, 1, 0xff);
    md_main_write(c, mem, port + 6, 1, 7);
    md_main_write(c, mem, ACCESSORY_LOG, 1, md_main_read(c, mem, port, 1) & 8u);
    static const uint8_t page[] = {0x1b, 'L', 1, 0, 0x80, 0x0c};
    for (unsigned i = 0; i < sizeof page; ++i)
        printer_send(c, mem, page[i]);
    md_main_write(c, mem, ACCESSORY_LOG + 1, 1, md_main_read(c, mem, port, 1) & 8u);
    for (unsigned i = 0; i < sizeof page; ++i)
        printer_send(c, mem, page[i]);
    md_main_write(c, mem, ACCESSORY_LOG + 2, 1, md_main_read(c, mem, port, 1) & 8u);
    md_main_write(c, mem, ACCESSORY_DONE, 1, 0xa5);
    for (;;) {
        c->time.budget -= 16;
        if (rl_sync(c, mem, RL_M68K_ENTRY))
            return RL_PENDING;
    }
}

TEST(md_machine_guest_printer_busy_blocks_strobes_when_output_is_unavailable)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, printer_busy_after_storage_failure}};
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "printer flow",
    };
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "relift-printer-backpressure-XXXXXX"));
    char blocked[1024];
    CHECK(rl_file_save_path_in(blocked, sizeof blocked, dir.path, "unavailable"));
    CHECK(rl_file_save_complete(rl_file_save_write(blocked, "x", 1)));
    md_accessories accessories;
    start_accessory_probe(&unit, "genesis.p1.device=none", "genesis.p2.device=printer", &accessories);
    accessories.printer.output_dir = blocked;
    CHECK_EQ(md_machine_run(&machine), 0);
    CHECK_EQ(accessory_result(ACCESSORY_DONE), 0xa5);
    CHECK_EQ(accessory_result(ACCESSORY_LOG), 0);
    CHECK_EQ(accessory_result(ACCESSORY_LOG + 1), 8);
    CHECK_EQ(accessory_result(ACCESSORY_LOG + 2), 8);
    CHECK_EQ(accessories.printer.pages, 1);
    CHECK(!md_accessories_flush(&accessories, blocked));
    md_accessories_free(&accessories, &machine.io);
    md_machine_free(&machine);
}

static uint8_t probe_nibble(rl_ctx *c, uint8_t *mem, uint32_t port, uint8_t select)
{
    md_main_write(c, mem, port, 1, select);
    c->time.budget -= 12;
    return (uint8_t)(md_main_read(c, mem, port, 1) & 15u);
}

static RL_LIFTED(keyboard_edges)
{
    const uint32_t port = 0xa10005;
    md_main_write(c, mem, port + 6u, 1, 0x60);
    for (unsigned packet = 0; packet < 5; ++packet) {
        md_main_write(c, mem, port, 1, 0x60);
        md_main_write(c, mem, port, 1, 0x20);
        for (unsigned i = 0; i < 12; ++i) {
            uint8_t nibble = probe_nibble(c, mem, port, i & 1u ? 0x20 : 0);
            md_main_write(c, mem, ACCESSORY_LOG + 12u * packet + i, 1, nibble);
        }
    }
    md_main_write(c, mem, ACCESSORY_DONE, 1, 0xa5);
    for (;;) {
        c->time.budget -= 16;
        if (rl_sync(c, mem, RL_M68K_ENTRY))
            return RL_PENDING;
    }
}

TEST(md_machine_guest_tracks_independent_keyboard_make_and_break)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, keyboard_edges}};
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "keyboard",
    };
    md_accessories accessories;
    start_accessory_probe(&unit, "genesis.p1.device=none", "genesis.p2.device=keyboard", &accessories);
    const uint64_t a = UINT64_C(1) << 4, b = UINT64_C(1) << 5;
    const uint64_t states[] = {b, b | a, a, 0};
    const uint16_t buttons[RL_INPUT_PADS] = {0};
    for (unsigned i = 0; i < sizeof states / sizeof states[0]; ++i) {
        rl_input_snapshot input = {.keys = {states[i]}};
        md_accessories_sample(&accessories, &machine.io, &input, buttons);
    }
    CHECK_EQ(md_machine_run(&machine), 0);
    CHECK_EQ(accessory_result(ACCESSORY_DONE), 0xa5);
    const uint8_t edges[] = {14, 14, 7, 7, 6};
    const uint8_t scans[] = {0x32, 0x1c, 0x32, 0x1c, 0};
    for (unsigned i = 0; i < sizeof edges; ++i) {
        uint32_t log = ACCESSORY_LOG + 12u * i;
        CHECK_EQ(accessory_result(log), 3);
        CHECK_EQ(accessory_result(log + 1), 4);
        CHECK_EQ(accessory_result(log + 7), edges[i]);
        CHECK_EQ((accessory_result(log + 8) << 4) | accessory_result(log + 9), scans[i]);
    }
    md_accessories_free(&accessories, &machine.io);
    md_machine_free(&machine);
}

static RL_LIFTED(keypad_matrix)
{
    for (unsigned p = 0; p < 2; ++p) {
        uint32_t port = 0xa10003u + 2u * p;
        md_main_write(c, mem, port + 6, 1, 0x60);
        md_main_write(c, mem, port, 1, 0x60);
        for (unsigned i = 0; i < 11; ++i) {
            uint8_t lo = probe_nibble(c, mem, port, 0x20);
            uint8_t hi = probe_nibble(c, mem, port, 0);
            md_main_write(c, mem, ACCESSORY_LOG + 12u * p + i, 1, (hi << 4) | lo);
        }
        md_main_write(c, mem, port, 1, 0x60);
        uint8_t lo = probe_nibble(c, mem, port, 0x20);
        uint8_t hi = probe_nibble(c, mem, port, 0);
        md_main_write(c, mem, ACCESSORY_LOG + 12u * p + 11u, 1, (hi << 4) | lo);
    }
    md_main_write(c, mem, ACCESSORY_DONE, 1, 0xa5);
    for (;;) {
        c->time.budget -= 16;
        if (rl_sync(c, mem, RL_M68K_ENTRY))
            return RL_PENDING;
    }
}

TEST(md_machine_guest_reads_keypad_matrix_and_clock_wrap_on_both_ports)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, keypad_matrix}};
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "keypad",
    };
    struct key_mapping { uint8_t hid, column, bit; };
    static const struct key_mapping key[] = {
        {0x2a, 0, 7}, {0x29, 0, 6}, {0x4b, 2, 7}, {0x3e, 2, 5}, {0x58, 3, 7}, {0x3f, 3, 6}, {0x45, 3, 4},
        {0x62, 4, 0}, {0x59, 4, 1}, {0x5a, 4, 2}, {0x5b, 4, 3}, {0x5c, 4, 4}, {0x5d, 4, 5}, {0x5e, 4, 6},
        {0x5f, 4, 7}, {0x60, 5, 0}, {0x61, 5, 1}, {0x57, 5, 7}, {0x4e, 6, 3}, {0x55, 6, 0}, {0x52, 7, 2},
        {0x4f, 7, 1}, {0x51, 9, 5}, {0x50, 9, 0},
    };
    for (unsigned scenario = 0; scenario < 7; ++scenario) {
        uint8_t want[10] = {0};
        md_accessories accessories;
        start_accessory_probe(&unit, "genesis.p1.device=keypad", "genesis.p2.device=keypad", &accessories);
        rl_input_snapshot input = {0};
        for (unsigned i = 0; i < sizeof key / sizeof key[0]; ++i) {
            if (scenario == 6 || (scenario && ((i + 1u) & (1u << (scenario - 1u))))) {
                input.keys[key[i].hid / 64] |= UINT64_C(1) << (key[i].hid % 64);
                want[key[i].column] |= 1u << key[i].bit;
            }
        }
        const uint16_t buttons[RL_INPUT_PADS] = {0};
        md_accessories_sample(&accessories, &machine.io, &input, buttons);
        CHECK_EQ(md_machine_run(&machine), 0);
        CHECK_EQ(accessory_result(ACCESSORY_DONE), 0xa5);
        for (unsigned p = 0; p < 2; ++p) {
            uint32_t log = ACCESSORY_LOG + 12u * p;
            for (unsigned col = 0; col < 10; ++col)
                CHECK_EQ(accessory_result(log + col), want[col]);
            CHECK_EQ(accessory_result(log + 10), want[0]);
            CHECK_EQ(accessory_result(log + 11), want[0]);
        }
        md_accessories_free(&accessories, &machine.io);
        md_machine_free(&machine);
    }
}

static RL_LIFTED(irq_gate_probe)
{
    uint8_t flags = (uint8_t)md_main_read(c, mem, PIN_IRQ_LOG + 8, 1);
    rl_m68k_set_sr(c, (flags & 4u) ? 0x2200 : 0x2000);
    c->isp = 0xfffff0;
    md_main_write(c, mem, 0xc00004, 2, 0x0481);
    md_main_write(c, mem, 0xc00004, 2, (flags & 2u) ? 0x008b : 0x088b);
    md_main_write(c, mem, 0xa10003, 1, 0x40);
    md_main_write(c, mem, 0xa10009, 1, (flags & 1u ? 0 : 0x80u) | (flags & 8u ? 0x40u : 0));
    md_main_write(c, mem, PIN_IRQ_LOG + 9, 1, 0xa5);
    for (;;) {
        c->time.budget -= 16;
        if (rl_sync(c, mem, PIN_IRQ_RESUME))
            return RL_PENDING;
    }
}

static void irq_gate_drive(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    bool rising = *(bool *)e->opaque;
    md_io_drive(&machine.io, 0, when, md_pin_bit(7), rising ? md_pin_bit(7) : 0);
}

TEST(md_machine_guest_irq2_requires_th_falling_and_all_three_enables)
{
    static const rl_fn_entry fns[] = {
        {RL_M68K_ENTRY, 2, 0, irq_gate_probe},
        {RL_M68K_ENTRY + RL_M68K_AUTOVECTOR_BASE + 2, 2, 0, pin_irq_handler},
    };
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 2, .fns = fns, .name = "IRQ gates",
    };
    const uint8_t flags[] = {0, 1, 2, 4, 8, 16};
    for (unsigned i = 0; i < sizeof flags; ++i) {
        md_accessories accessories;
        start_accessory_probe(&unit, "genesis.p1.device=none", "genesis.p2.device=none", &accessories);
        bool rising = (flags[i] & 16u) != 0;
        md_io_drive(&machine.io, 0, 0, md_pin_bit(7), rising ? 0 : md_pin_bit(7));
        md_bus_write8(&machine.bus, 0, PIN_IRQ_LOG + 8, flags[i]);
        rl_event input = {.fire = irq_gate_drive, .opaque = &rising};
        rl_sched_post(machine.sched, &input, 3420);
        CHECK_EQ(md_machine_run(&machine), 0);
        CHECK_EQ(accessory_result(PIN_IRQ_LOG + 9), 0xa5);
        CHECK_EQ(accessory_result(PIN_IRQ_LOG), i ? 0 : 1);
        CHECK_EQ(accessory_result(PIN_IRQ_LOG + 1), i ? 0 : 2);
        md_accessories_free(&accessories, &machine.io);
        md_machine_free(&machine);
    }
}

static bool guest_mouse_read(rl_ctx *c, uint8_t *mem, uint32_t port, uint8_t *value, bool tr)
{
    md_main_write(c, mem, port, 1, tr ? 0x20 : 0);
    for (unsigned poll = 0; poll < 128; ++poll) {
        c->time.budget -= 8;
        uint8_t pins = (uint8_t)md_main_read(c, mem, port, 1);
        if (!!(pins & 0x10) == tr) {
            *value = pins & 15u;
            return true;
        }
    }
    return false;
}

static RL_LIFTED(mouse_reports)
{
    unsigned log = ACCESSORY_LOG;
    for (unsigned p = 0; p < 2; ++p) {
        uint32_t port = 0xa10003u + 2u * p;
        md_main_write(c, mem, port + 6u, 1, 0x60);
        md_main_write(c, mem, port, 1, 0x60);
        md_main_write(c, mem, log++, 1, md_main_read(c, mem, port, 1) & 15u);
        for (unsigned report = 0; report < 3; ++report) {
            unsigned nibbles = report == 0 ? 5 : 9;
            for (unsigned i = 0; i < nibbles; ++i) {
                uint8_t result = 0xff;
                (void)guest_mouse_read(c, mem, port, &result, (i & 1u) == 0);
                md_main_write(c, mem, log++, 1, result);
            }
            md_main_write(c, mem, port, 1, 0x60);
        }
    }
    md_main_write(c, mem, ACCESSORY_DONE, 1, 0xa5);
    for (;;) {
        c->time.budget -= 16;
        if (rl_sync(c, mem, RL_M68K_ENTRY))
            return RL_PENDING;
    }
}

TEST(md_machine_guest_polls_both_mouse_variants_and_retries_a_short_report)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, mouse_reports}};
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "mouse",
    };
    for (unsigned overflow = 0; overflow < 2; ++overflow) {
        md_accessories accessories;
        start_accessory_probe(&unit, "genesis.p1.device=mouse", "genesis.p2.device=mouse2", &accessories);
        rl_input_snapshot input = {.pointer = {.dx = overflow ? 256 : 41, .dy = overflow ? -256 : 37,
            .buttons = (1u << RL_PTR_LEFT) | (1u << RL_PTR_MIDDLE)}};
        const uint16_t buttons[RL_INPUT_PADS] = {MD_PAD_START, MD_PAD_START};
        md_accessories_sample(&accessories, &machine.io, &input, buttons);
        CHECK_EQ(md_machine_run(&machine), 0);
        CHECK_EQ(accessory_result(ACCESSORY_DONE), 0xa5);
        unsigned log = ACCESSORY_LOG;
        for (unsigned p = 0; p < 2; ++p) {
            uint8_t motion[] = {11, 15, 15, 2, p ? 1 : 13, 2, 9, 13, 11};
            if (overflow) {
                motion[3] = 12;
                motion[5] = motion[6] = motion[7] = motion[8] = 0;
            }
            CHECK_EQ(accessory_result(log++), 0);
            for (unsigned j = 0; j < 5; ++j)
                CHECK_EQ(accessory_result(log++), motion[j]);
            for (unsigned j = 0; j < sizeof motion; ++j)
                CHECK_EQ(accessory_result(log++), motion[j]);
            const uint8_t empty_motion[] = {11, 15, 15, 0, p ? 1 : 13, 0, 0, 0, 0};
            for (unsigned j = 0; j < sizeof empty_motion; ++j)
                CHECK_EQ(accessory_result(log++), empty_motion[j]);
        }
        md_accessories_free(&accessories, &machine.io);
        md_machine_free(&machine);
    }
}

static RL_LIFTED(packet_unplug_probe)
{
    const unsigned port = 0xa10003;
    md_main_write(c, mem, port + 6, 1, 0x60);
    md_main_write(c, mem, port, 1, 0x60);
    uint8_t data = 0xff;
    uint8_t tag = (uint8_t)md_main_read(c, mem, ACCESSORY_LOG + 8, 1);
    if (tag == 0) {
        if (guest_mouse_read(c, mem, port, &data, true))
            md_main_write(c, mem, ACCESSORY_LOG, 1, data);
        unsigned count;
        for (count = 0; count < 2048; ++count) {
            c->time.budget -= 16;
            if (rl_sync(c, mem, RL_M68K_ENTRY))
                return RL_PENDING;
            if (md_main_read(c, mem, ACCESSORY_LOG + 8, 1) == 4)
                break;
        }
        md_main_write(c, mem, ACCESSORY_LOG + 3, 1, count < 2048 ? 0xa5 : 0xe1);
        data = 0xff;
        if (guest_mouse_read(c, mem, port, &data, false))
            md_main_write(c, mem, ACCESSORY_LOG + 1, 1, data);
        else
            md_main_write(c, mem, ACCESSORY_LOG + 1, 1, 0xe0);
        md_main_write(c, mem, port, 1, 0x60);
        md_main_write(c, mem, ACCESSORY_LOG + 8, 1, 1);
    }
    for (;;) {
        if (md_main_read(c, mem, ACCESSORY_LOG + 8, 1) == 2) {
            data = 0xff;
            if (guest_mouse_read(c, mem, port, &data, true))
                md_main_write(c, mem, ACCESSORY_LOG + 2, 1, data);
            md_main_write(c, mem, port, 1, 0x60);
            md_main_write(c, mem, ACCESSORY_LOG + 8, 1, 3);
            md_main_write(c, mem, ACCESSORY_DONE, 1, 0xa5);
        }
        c->time.budget -= 16;
        if (rl_sync(c, mem, RL_M68K_ENTRY))
            return RL_PENDING;
    }
}

struct accessory_hotplug { md_io_device device; unsigned event; };

static void accessory_switch_connection(rl_sched *sched, rl_event *event, uint64_t when)
{
    struct accessory_hotplug *state = event->opaque;
    if (state->event++ == 0) {
        md_io_connect(&machine.io, 0, MD_IO_NONE);
        md_bus_write8(&machine.bus, when, ACCESSORY_LOG + 8, 4);
        rl_sched_post(sched, event, 342000);
    } else {
        md_io_connect(&machine.io, 0, state->device);
        md_bus_write8(&machine.bus, when, ACCESSORY_LOG + 8, 2);
    }
}

TEST(md_machine_guest_times_out_on_unplug_and_can_resynchronize)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, packet_unplug_probe}};
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "packet unplug",
    };
    const md_io_device devices[] = {MD_IO_MOUSE, MD_IO_MOUSE2, MD_IO_SEGA_TAP, MD_IO_SATURN_KEYBOARD};
    char *const settings[] = {"genesis.p1.device=mouse", "genesis.p1.device=mouse2", "genesis.p1.device=sega-tap", "genesis.p1.device=keyboard"};
    const uint8_t headers[] = {11, 11, 15, 1};
    for (unsigned i = 0; i < sizeof devices / sizeof devices[0]; ++i) {
        md_accessories accessories;
        start_accessory_probe(&unit, settings[i], "genesis.p2.device=none", &accessories);
        struct accessory_hotplug hotplug = {.device = devices[i]};
        rl_event event = {.fire = accessory_switch_connection, .opaque = &hotplug};
        rl_sched_post(machine.sched, &event, 3420);
        CHECK_EQ(md_machine_run(&machine), 0);
        CHECK_EQ(hotplug.event, 2);
        CHECK_EQ(accessory_result(ACCESSORY_DONE), 0xa5);
        CHECK_EQ(accessory_result(ACCESSORY_LOG), headers[i]);
        CHECK_EQ(accessory_result(ACCESSORY_LOG + 3), 0xa5);
        CHECK_EQ(accessory_result(ACCESSORY_LOG + 1), 0xe0);
        CHECK_EQ(accessory_result(ACCESSORY_LOG + 2), headers[i]);
        md_accessories_free(&accessories, &machine.io);
        md_machine_free(&machine);
    }
}

static RL_LIFTED(saturn_keyboard_full_packet)
{
    const uint32_t data = 0xa10005;
    md_main_write(c, mem, data + 6, 1, 0x60);
    for (unsigned packet = 0; packet < 7; ++packet) {
        md_main_write(c, mem, data, 1, 0x60);
        unsigned row = ACCESSORY_LOG + packet * 16u;
        uint8_t first = 0xff;
        (void)guest_mouse_read(c, mem, data, &first, true);
        md_main_write(c, mem, row, 1, first);
        for (unsigned nibble = 0; nibble < 12; ++nibble) {
            uint8_t value = 0xff;
            (void)guest_mouse_read(c, mem, data, &value, (nibble & 1u) != 0);
            md_main_write(c, mem, row + nibble + 1, 1, value);
        }
    }
    md_main_write(c, mem, data, 1, 0x60);
    md_main_write(c, mem, ACCESSORY_DONE, 1, 0xa5);
    for (;;) {
        c->time.budget -= 16;
        if (rl_sync(c, mem, RL_M68K_ENTRY))
            return RL_PENDING;
    }
}

TEST(md_machine_guest_reads_saturn_keys_locks_and_pad_compatibility_as_one_report)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, saturn_keyboard_full_packet}};
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "keyboard report",
    };
    md_accessories accessories;
    start_accessory_probe(&unit, "genesis.p1.device=none", "genesis.p2.device=keyboard", &accessories);
    const uint64_t a = UINT64_C(1) << 4, x = UINT64_C(1) << 27, right = UINT64_C(1) << (0x4f - 64);
    const uint64_t states[][2] = {{a, 0}, {a | x, 0}, {a | x, right}, {x, right}, {0, right}, {0, 0}};
    const uint16_t buttons[RL_INPUT_PADS] = {0};
    for (unsigned i = 0; i < sizeof states / sizeof states[0]; ++i) {
        const rl_input_snapshot input = {.keys = {states[i][0], states[i][1]}, .modifiers = 0x30};
        md_accessories_sample(&accessories, &machine.io, &input, buttons);
    }
    CHECK_EQ(md_machine_run(&machine), 0);
    CHECK_EQ(accessory_result(ACCESSORY_DONE), 0xa5);
    static const uint8_t expected[7][13] = {
        {1, 3, 4, 15, 15, 7, 8, 6, 14, 1, 12, 0, 1},
        {1, 3, 4, 15, 14, 7, 8, 6, 14, 2, 2, 0, 1},
        {1, 3, 4, 7, 14, 7, 8, 6, 14, 8, 13, 0, 1},
        {1, 3, 4, 7, 14, 15, 8, 6, 7, 1, 12, 0, 1},
        {1, 3, 4, 7, 15, 15, 8, 6, 7, 2, 2, 0, 1},
        {1, 3, 4, 15, 15, 15, 8, 6, 7, 8, 13, 0, 1},
        {1, 3, 4, 15, 15, 15, 8, 6, 6, 0, 0, 0, 1},
    };
    for (unsigned packet = 0; packet < sizeof expected / sizeof expected[0]; ++packet)
        for (unsigned nibble = 0; nibble < sizeof expected[packet]; ++nibble)
            CHECK_EQ(accessory_result(ACCESSORY_LOG + 16u * packet + nibble), expected[packet][nibble]);
    md_accessories_free(&accessories, &machine.io);
    md_machine_free(&machine);
}

TEST(md_machine_guest_reads_japanese_language_keys_and_keyboard_owned_locks)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, saturn_keyboard_full_packet}};
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "Japanese keys",
    };
    md_accessories accessories;
    start_accessory_probe(&unit, "genesis.p1.device=none", "genesis.p2.device=keyboard", &accessories);
    CHECK_EQ(rl_settings_set("genesis.keyboard.japanese", "true"), RL_SETTING_OK);
    md_accessories_attach(&accessories, &machine.io);
    const rl_input_snapshot input = {.keys = {UINT64_C(1) << 0x39,
        (UINT64_C(1) << (0x47 - 64)) | (UINT64_C(1) << (0x53 - 64)), UINT64_C(0x1f) << 7}, .modifiers = 0x20};
    const uint16_t buttons[RL_INPUT_PADS] = {0};
    md_accessories_sample(&accessories, &machine.io, &input, buttons);
    CHECK_EQ(md_machine_run(&machine), 0);
    CHECK_EQ(accessory_result(ACCESSORY_DONE), 0xa5);
    const uint8_t codes[] = {0x58, 0x7e, 0x51, 0x13, 0x6a, 0x64, 0x67};
    for (unsigned i = 0; i < sizeof codes; ++i) {
        unsigned log = ACCESSORY_LOG + i * 16u;
        CHECK_EQ(accessory_result(log + 7), i ? 5 : 4);
        CHECK_EQ(accessory_result(log + 8), 14);
        CHECK_EQ((accessory_result(log + 9) << 4) | accessory_result(log + 10), codes[i]);
    }
    md_accessories_free(&accessories, &machine.io);
    md_machine_free(&machine);
}

static RL_LIFTED(saturn_keyboard_repeat_reports)
{
    const uint32_t data = 0xa10005;
    md_main_write(c, mem, data + 6, 1, 0x60);
    for (unsigned packet = 0; packet < 38; ++packet) {
        md_main_write(c, mem, data, 1, 0x60);
        uint8_t flags = 0xff, high = 0xff, low = 0xff;
        uint8_t first = 0xff;
        (void)guest_mouse_read(c, mem, data, &first, true);
        unsigned count = packet == 15 ? 9 : 12;
        for (unsigned i = 0; i < count; ++i) {
            uint8_t nibble = 0xff;
            (void)guest_mouse_read(c, mem, data, &nibble, (i & 1u) != 0);
            if (i == 7)
                flags = nibble;
            if (i == 8)
                high = nibble;
            if (i == 9)
                low = nibble;
        }
        md_main_write(c, mem, ACCESSORY_LOG + 2u * packet, 1, flags);
        md_main_write(c, mem, ACCESSORY_LOG + 2u * packet + 1u, 1, (high << 4) | low);
    }
    md_main_write(c, mem, data, 1, 0x60);
    md_main_write(c, mem, ACCESSORY_DONE, 1, 0xa5);
    for (;;) {
        c->time.budget -= 16;
        if (rl_sync(c, mem, RL_M68K_ENTRY))
            return RL_PENDING;
    }
}

TEST(md_machine_guest_clocks_japanese_keyboard_repeat_by_complete_reports)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, saturn_keyboard_repeat_reports}};
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "keyboard repeat",
    };
    for (unsigned japanese = 0; japanese < 2; ++japanese) {
        md_accessories accessories;
        start_accessory_probe(&unit, "genesis.p1.device=none", "genesis.p2.device=keyboard", &accessories);
        CHECK_EQ(rl_settings_set("genesis.keyboard.japanese", japanese ? "true" : "false"), RL_SETTING_OK);
        md_accessories_attach(&accessories, &machine.io);
        const rl_input_snapshot input = {.keys = {UINT64_C(1) << 4}};
        const uint16_t buttons[RL_INPUT_PADS] = {0};
        md_accessories_sample(&accessories, &machine.io, &input, buttons);
        CHECK_EQ(md_machine_run(&machine), 0);
        CHECK_EQ(accessory_result(ACCESSORY_DONE), 0xa5);
        for (unsigned p = 0; p < 38; ++p) {
            bool make = p == 0 || (japanese && (p == 31 || p == 37));
            CHECK_EQ(accessory_result(ACCESSORY_LOG + 2u * p), make ? 14 : 6);
            if (p != 15)
                CHECK_EQ(accessory_result(ACCESSORY_LOG + 2u * p + 1u), make ? 0x1c : 0);
        }
        md_accessories_free(&accessories, &machine.io);
        md_machine_free(&machine);
    }
}

static bool timed_keyboard_wait(rl_ctx *c, uint8_t *mem, unsigned milliseconds)
{
    const unsigned ticks = (MD_MCLK_NTSC / MD_M68K_DIV / 1000u) * milliseconds;
    for (unsigned done = 0; done < ticks; done += 64u) {
        c->time.budget -= 64;
        if (rl_sync(c, mem, RL_M68K_ENTRY))
            return false;
    }
    return true;
}

static void timed_keyboard_report(rl_ctx *c, uint8_t *mem, unsigned step, unsigned count)
{
    const uint32_t port = 0xa10005;
    uint8_t first = 0xff, flags = 0xff, hi = 0xff, lo = 0xff;
    md_main_write(c, mem, port, 1, 0x60);
    (void)guest_mouse_read(c, mem, port, &first, true);
    for (unsigned i = 0; i < count; ++i) {
        uint8_t nibble = 0xff;
        (void)guest_mouse_read(c, mem, port, &nibble, (i & 1u) != 0);
        if (i == 7)
            flags = nibble;
        else if (i == 8)
            hi = nibble;
        else if (i == 9)
            lo = nibble;
    }
    md_main_write(c, mem, port, 1, 0x60);
    md_main_write(c, mem, ACCESSORY_LOG + 3u * step, 1, first);
    md_main_write(c, mem, ACCESSORY_LOG + 3u * step + 1u, 1, flags);
    md_main_write(c, mem, ACCESSORY_LOG + 3u * step + 2u, 1, (hi << 4) | lo);
}

static RL_LIFTED(saturn_adapter_timed_repeat)
{
    const unsigned delay[] = {0, 398, 4, 0, 31, 4, 16, 40};
    md_main_write(c, mem, 0xa1000b, 1, 0x60);
    for (unsigned step = 0; step < sizeof delay / sizeof delay[0]; ++step) {
        if (!timed_keyboard_wait(c, mem, delay[step]))
            return RL_PENDING;
        timed_keyboard_report(c, mem, step, step == 2 ? 9 : 12);
    }
    md_main_write(c, mem, ACCESSORY_DONE, 1, 0xa5);
    for (;;) {
        c->time.budget -= 64;
        if (rl_sync(c, mem, RL_M68K_ENTRY))
            return RL_PENDING;
    }
}

static bool timed_keyboard_frame(void *opaque, md_machine *m, const int16_t *samples, size_t count)
{
    (void)opaque;
    (void)samples;
    (void)count;
    return m->vdp.frames >= 35;
}

static void timed_keyboard_release(rl_sched *sched, rl_event *event, uint64_t when)
{
    (void)sched;
    (void)when;
    const rl_input_snapshot input = {0};
    const uint16_t buttons[RL_INPUT_PADS] = {0};
    md_accessories_sample(event->opaque, &machine.io, &input, buttons);
}

TEST(md_machine_guest_times_ps2_keyboard_repeats_and_discards_aborted_reads)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, saturn_adapter_timed_repeat}};
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "PS/2 repeat",
    };
    const rl_unit *units[] = {&unit};
    const md_machine_config cfg = {
        .cart = {.rom = rom, .rom_size = sizeof rom}, .main_units = units, .main_count = 1, .frame = timed_keyboard_frame,
    };
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK(md_accessories_declare());
    char *args[] = {"fixture", "--relift-set", "genesis.p1.device=none", "--relift-set", "genesis.p2.device=keyboard",
                   "--relift-set", "genesis.keyboard.japanese=false"};
    rl_settings_args(7, args);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    md_accessories accessories;
    md_accessories_attach(&accessories, &machine.io);
    const rl_input_snapshot held = {.keys = {UINT64_C(1) << 4}};
    const uint16_t buttons[RL_INPUT_PADS] = {0};
    md_accessories_sample(&accessories, &machine.io, &held, buttons);
    rl_event release = {.fire = timed_keyboard_release, .opaque = &accessories};
    rl_sched_post(machine.sched, &release, (uint64_t)MD_MCLK_NTSC * 45u / 100u);
    CHECK_EQ(md_machine_run(&machine), 0);
    CHECK_EQ(accessory_result(ACCESSORY_DONE), 0xa5);
    const uint8_t flags[] = {14, 6, 14, 14, 6, 14, 7, 6};
    const uint8_t codes[] = {0x1c, 0, 0xff, 0x1c, 0, 0x1c, 0x1c, 0};
    for (unsigned step = 0; step < sizeof flags; ++step) {
        unsigned log = ACCESSORY_LOG + 3u * step;
        CHECK_EQ(accessory_result(log), 1);
        CHECK_EQ(accessory_result(log + 1), flags[step]);
        CHECK_EQ(accessory_result(log + 2), codes[step]);
    }
    md_accessories_free(&accessories, &machine.io);
    md_machine_free(&machine);
}

static RL_LIFTED(ea_tap_report)
{
    const unsigned port1 = 0xa10003, port2 = 0xa10005;
    md_main_write(c, mem, port1 + 6, 1, 0x40);
    md_main_write(c, mem, port2 + 6, 1, 0x7f);
    md_main_write(c, mem, port1, 1, 0x40);
    md_main_write(c, mem, port2, 1, 0x0c);
    c->time.budget -= 12;
    md_main_write(c, mem, ACCESSORY_LOG + 40, 1, md_main_read(c, mem, port1, 1) & 3u);
    md_main_write(c, mem, port2, 1, 0x7c);
    c->time.budget -= 12;
    md_main_write(c, mem, ACCESSORY_LOG, 1, md_main_read(c, mem, port1, 1) & 0x3f);
    for (unsigned phase = 0; phase < 7; ++phase) {
        md_main_write(c, mem, port1, 1, phase & 1u ? 0 : 0x40);
        for (unsigned slot = 0; slot < 4; ++slot) {
            md_main_write(c, mem, port2, 1, 0x0c + 0x10 * slot);
            c->time.budget -= 12;
            md_main_write(c, mem, ACCESSORY_LOG + 1 + 4 * phase + slot, 1, md_main_read(c, mem, port1, 1) & 0x3f);
        }
    }
    md_main_write(c, mem, ACCESSORY_DONE, 1, 0xa5);
    for (;;) {
        c->time.budget -= 16;
        if (rl_sync(c, mem, RL_M68K_ENTRY))
            return RL_PENDING;
    }
}

TEST(md_machine_guest_reads_ea_slots_with_shared_th_and_independent_selector)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, ea_tap_report}};
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "EA four-way",
    };
    md_accessories accessories;
    const uint16_t buttons[RL_INPUT_PADS] = {MD_PAD_UP, MD_PAD_B | MD_PAD_A | MD_PAD_MODE,
        MD_PAD_C | MD_PAD_START | MD_PAD_RIGHT, MD_PAD_X | MD_PAD_Z | MD_PAD_DOWN};
    const rl_input_snapshot input = {0};
    start_accessory_probe(&unit, "genesis.p1.device=pad3", "genesis.p2.device=none", &accessories);
    md_accessories_sample(&accessories, &machine.io, &input, buttons);
    CHECK_EQ(md_machine_run(&machine), 0);
    CHECK_EQ(accessory_result(ACCESSORY_DONE), 0xa5);
    CHECK_EQ(accessory_result(ACCESSORY_LOG + 40), 2);
    CHECK_EQ(accessory_result(ACCESSORY_LOG) & 3u, 2);
    md_accessories_free(&accessories, &machine.io);
    md_machine_free(&machine);

    start_accessory_probe(&unit, "genesis.p1.device=ea-tap", "genesis.p2.device=pad3", &accessories);
    CHECK_EQ(rl_settings_set("genesis.p1.slot1", "pad3"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("genesis.p1.slot3", "pad3"), RL_SETTING_OK);
    md_accessories_attach(&accessories, &machine.io);
    md_accessories_sample(&accessories, &machine.io, &input, buttons);
    CHECK_EQ(md_machine_run(&machine), 0);
    CHECK_EQ(accessory_result(ACCESSORY_DONE), 0xa5);
    CHECK_EQ(accessory_result(ACCESSORY_LOG + 40), 2);
    CHECK_EQ(accessory_result(ACCESSORY_LOG), 0x3c);
    static const uint8_t expected[7][4] = {
        {0x3e, 0x2f, 0x17, 0x3d}, {0x32, 0x23, 0x13, 0x31}, {0x3e, 0x2f, 0x17, 0x3d},
        {0x32, 0x23, 0x13, 0x31}, {0x3e, 0x2f, 0x17, 0x3d}, {0x32, 0x20, 0x13, 0x30},
        {0x3e, 0x27, 0x17, 0x3a},
    };
    for (unsigned phase = 0; phase < 7; ++phase)
        for (unsigned slot = 0; slot < 4; ++slot)
            CHECK_EQ(accessory_result(ACCESSORY_LOG + 1 + 4 * phase + slot), expected[phase][slot]);
    md_accessories_free(&accessories, &machine.io);
    md_machine_free(&machine);
}

static RL_LIFTED(sega_tap_reports)
{
    unsigned log = ACCESSORY_LOG;
    for (unsigned p = 0; p < 2; ++p) {
        uint32_t port = 0xa10003u + 2u * p;
        md_main_write(c, mem, port + 6u, 1, 0x60);
        for (unsigned retry = 0; retry < 2; ++retry) {
            md_main_write(c, mem, port, 1, 0x60);
            md_main_write(c, mem, log++, 1, md_main_read(c, mem, port, 1) & 15u);
            for (unsigned i = 0; i < 18; ++i) {
                uint8_t nibble = 0xff;
                (void)guest_mouse_read(c, mem, port, &nibble, (i & 1u) == 0);
                md_main_write(c, mem, log++, 1, nibble);
            }
        }
        md_main_write(c, mem, port, 1, 0x60);
    }
    md_main_write(c, mem, ACCESSORY_DONE, 1, 0xa5);
    for (;;) {
        c->time.budget -= 16;
        if (rl_sync(c, mem, RL_M68K_ENTRY))
            return RL_PENDING;
    }
}

TEST(md_machine_guest_reads_two_team_players_with_different_slot_types)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, sega_tap_reports}};
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "Team Player",
    };
    md_accessories accessories;
    start_accessory_probe(&unit, "genesis.p1.device=sega-tap", "genesis.p2.device=sega-tap", &accessories);
    CHECK_EQ(rl_settings_set("genesis.p1.slot1", "pad3"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("genesis.p2.slot1", "pad3"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("genesis.p1.slot3", "mouse"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("genesis.p2.slot3", "mouse2"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("genesis.p1.slot4", "none"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("genesis.p2.slot4", "none"), RL_SETTING_OK);
    md_accessories_attach(&accessories, &machine.io);
    const uint16_t buttons[RL_INPUT_PADS] = {
        MD_PAD_UP | MD_PAD_B, MD_PAD_DOWN | MD_PAD_C, MD_PAD_RIGHT | MD_PAD_A | MD_PAD_X,
        MD_PAD_START, 0, MD_PAD_LEFT | MD_PAD_START | MD_PAD_Z, MD_PAD_START,
    };
    const rl_input_snapshot input = {.pointer = {.dx = 0x2a, .dy = 0, .buttons = 1u << RL_PTR_LEFT}};
    md_accessories_sample(&accessories, &machine.io, &input, buttons);
    CHECK_EQ(md_machine_run(&machine), 0);
    CHECK_EQ(accessory_result(ACCESSORY_DONE), 0xa5);
    static const uint8_t expected[2][19] = {
        {3, 15, 0, 0, 0, 1, 2, 15, 14, 14, 7, 11, 11, 0, 9, 2, 10, 0, 0},
        {3, 15, 0, 0, 0, 1, 2, 15, 13, 13, 11, 7, 14, 0, 1, 2, 10, 0, 0},
    };
    unsigned log = ACCESSORY_LOG;
    for (unsigned p = 0; p < 2; ++p)
        for (unsigned retry = 0; retry < 2; ++retry)
            for (unsigned i = 0; i < sizeof expected[p]; ++i)
                CHECK_EQ(accessory_result(log++), retry && (i == 15 || i == 16) ? 0 : expected[p][i]);
    md_accessories_free(&accessories, &machine.io);
    md_machine_free(&machine);
}

static void test_pin_irq(bool serial)
{
    static const rl_fn_entry fns[] = {
        {RL_M68K_ENTRY, 2, 0, pin_irq_reset},
        {RL_M68K_ENTRY + RL_M68K_AUTOVECTOR_BASE + 2, 2, 0, pin_irq_handler},
    };
    static const rl_unit main = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 2, .fns = fns, .name = "main",
    };
    const rl_unit *units[] = {&main};
    const md_machine_config cfg = {
        .cart = {.rom = rom, .rom_size = sizeof rom}, .main_units = units, .main_count = 1, .frame = pin_irq_stop,
    };
    struct pin_irq_fixture probe = {.serial = serial};
    rl_event input = {.fire = pin_irq_drive, .opaque = &probe};
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    rl_sched_post(machine.sched, &input, 3420);
    CHECK_EQ(md_machine_run(&machine), 0);
    CHECK_EQ(md_bus_read8(&machine.bus, machine.vdp.clock, PIN_IRQ_LOG), 1);
    CHECK_EQ(md_bus_read8(&machine.bus, machine.vdp.clock, PIN_IRQ_LOG + 1), 2);
    CHECK_EQ(md_bus_read8(&machine.bus, machine.vdp.clock, PIN_IRQ_LOG + 2), serial ? 0x2a : 0x28);
    CHECK_EQ(md_bus_read8(&machine.bus, machine.vdp.clock, PIN_IRQ_LOG + 3), serial ? PIN_IRQ_BYTE : 0);
    CHECK_EQ(md_bus_read8(&machine.bus, machine.vdp.clock, PIN_IRQ_LOG + 4), 0xa5);
    CHECK_EQ(machine.state->main_thread->ctx->irq_level, 0);
    md_machine_free(&machine);
}

TEST(md_machine_running_68000_takes_th_autovector)
{
    test_pin_irq(false);
}

TEST(md_machine_running_68000_takes_rx_autovector)
{
    test_pin_irq(true);
}

extern const rl_unit md_test_z80;

typedef struct {
    unsigned edges[8], count, frames;
    uint8_t boots_while_held, sound_before, sound_while_held;
} reset_trace;

static void observe_reset(void *opaque, bool mres, bool vres)
{
    reset_trace *trace = opaque;
    if (trace->count < sizeof trace->edges / sizeof trace->edges[0])
        trace->edges[trace->count] = (unsigned)mres * 2u + (unsigned)vres;
    trace->count++;
}

static RL_LIFTED(button_boot)
{
    uint8_t boots = (uint8_t)md_main_read(c, mem, 0xff0040, 1);
    md_main_write(c, mem, 0xff0040, 1, (uint8_t)(boots + 1u));
    rl_m68k_stop(c, mem, 7);
    return rl_sync(c, mem, 0x202) ? RL_PENDING : RL_OK;
}

static bool press_reset_after_frame(void *opaque, md_machine *m, const int16_t *pcm, size_t n)
{
    (void)pcm;
    (void)n;
    reset_trace *trace = opaque;
    if (++trace->frames == 1) {
        md_machine_reset_button(m, true);
        return false;
    }
    if (trace->frames == 2) {
        trace->boots_while_held = m->bus.ram[0x40];
        md_machine_reset_button(m, false);
        return false;
    }
    return true;
}

TEST(md_machine_button_resets_stopped_cpu_using_only_vres)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, button_boot}};
    static const rl_unit main = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "reset"};
    const rl_unit *units[] = {&main};
    reset_trace trace = {0};
    const md_cart_reset pins = {.opaque = &trace, .changed = observe_reset};
    const md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom, .reset = &pins},
        .main_units = units, .main_count = 1, .frame = press_reset_after_frame, .user = &trace};
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    md_bus_write8(&machine.bus, 0, 0xa10009u, 0x40u);
    md_bus_write16(&machine.bus, 0, 0xc00004u, 0x8144u);
    md_bus_write8(&machine.bus, 0, 0xc00011u, 0x95u);
    md_ym_write(&machine.state->ym, 0, 0, 0x2b);
    md_ym_write(&machine.state->ym, 0, 1, 0x80);
    CHECK(machine.state->ym.s.dac_enable);
    CHECK_EQ(md_machine_run(&machine), 0);
    CHECK_EQ(machine.bus.ram[0x40], 2);
    CHECK_EQ(trace.boots_while_held, 1);
    CHECK_EQ(trace.count, 4);
    CHECK_EQ(trace.edges[0], 3);
    CHECK_EQ(trace.edges[1], 0);
    CHECK_EQ(trace.edges[2], 1);
    CHECK_EQ(trace.edges[3], 0);
    CHECK_EQ(md_bus_read8(&machine.bus, machine.vdp.clock, 0xa10009u), 0x40u);
    CHECK(machine.vdp.io.display);
    CHECK(machine.vdp.io.mode5);
    CHECK_EQ(machine.state->psg.s.tone[0].volume, 5);
    CHECK(!machine.state->ym.s.dac_enable);
    md_machine_free(&machine);
}

static bool drive_cart_vres_after_frame(void *opaque, md_machine *m, const int16_t *pcm, size_t n)
{
    (void)pcm;
    (void)n;
    reset_trace *trace = opaque;
    switch (++trace->frames) {
    case 1:
        trace->sound_before = m->bus.zram[1];
        md_machine_cart_vres(m, true);
        md_machine_reset_button(m, true);
        md_machine_reset_button(m, false);
        md_bus_z80_write(&m->bus, m->vdp.clock, 1, 0);
        return false;
    case 2:
        trace->sound_while_held = m->bus.zram[1];
        md_machine_cart_vres(m, false);
        return false;
    default:
        return true;
    }
}

TEST(md_machine_cart_vres_holds_reset_after_button_release)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, button_boot}};
    static const rl_unit main = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "reset"};
    const rl_unit *units[] = {&main}, *sound[] = {&md_test_z80};
    reset_trace trace = {0};
    const md_cart_reset pins = {.opaque = &trace, .changed = observe_reset};
    const md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom, .reset = &pins},
        .main_units = units, .main_count = 1, .z80_units = sound, .z80_count = 1,
        .frame = drive_cart_vres_after_frame, .user = &trace};
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    md_bus_z80_write(&machine.bus, 0, 0, 0x42);
    md_bus_write16(&machine.bus, 0, 0xa11200, 0x0100);
    CHECK_EQ(md_machine_run(&machine), 0);
    CHECK_EQ(trace.sound_before, 0x43);
    CHECK_EQ(trace.sound_while_held, 0);
    CHECK_EQ(machine.bus.zram[1], 0x43);
    CHECK_EQ(machine.bus.ram[0x40], 2);
    CHECK_EQ(trace.count, 4);
    CHECK_EQ(trace.edges[2], 1);
    CHECK_EQ(trace.edges[3], 0);
    md_machine_free(&machine);
}

static RL_LIFTED(reset)
{
    md_main_write(c, mem, 0xff0000, 4, 0x12345678);
    md_main_write(c, mem, 0xa11100, 2, 1);
    md_main_write(c, mem, 0xa11200, 2, 1);
    md_main_write(c, mem, 0xa00000, 1, 0x42);
    md_main_write(c, mem, 0xa11100, 2, 0);
    for (;;) {
        c->time.budget -= 16;
        if (rl_sync(c, mem, 0x200))
            return RL_PENDING;
    }
}

static bool done(void *opaque, md_machine *m, const int16_t *samples, size_t n)
{
    (void)m;
    (void)samples;
    *(size_t *)opaque = n;
    return m->vdp.frames >= 3;
}

TEST(md_machine_both_cpus_run_through_full_pal_frames)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, reset}};
    static const rl_unit main = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "main"};
    const rl_unit *a[] = {&main}, *b[] = {&md_test_z80};
    size_t frames = 0;
    md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom}, .main_units = a, .z80_units = b,
        .main_count = 1, .z80_count = 1, .frame = done, .user = &frames, .pal = true};
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    CHECK_EQ(md_machine_run(&machine), 0);
    CHECK_EQ(machine.bus.ram[0], 0x78);
    CHECK_EQ(machine.bus.ram[3], 0x12);
    CHECK_EQ(machine.bus.zram[1], 0x43);
    CHECK_EQ(machine.state->psg.dropped, 0);
    CHECK_EQ(machine.state->audio.frames, machine.vdp.clock * MD_AUDIO_RATE / MD_MCLK_PAL);
    CHECK(frames > 900);
    md_machine_free(&machine);
}

typedef struct {
    uint64_t last_master;
    size_t calls, samples;
    bool increasing;
    int16_t first[4];
} cart_audio_trace;

static void cart_audio_pins(void *opaque, uint64_t master, int16_t *left, int16_t *right)
{
    cart_audio_trace *trace = opaque;
    trace->increasing &= master > trace->last_master;
    trace->last_master = master;
    *left = trace->calls == 0 ? 1000 : 0;
    *right = trace->calls == 1 ? -2000 : 0;
    trace->calls++;
}

static bool capture_cart_audio(void *opaque, md_machine *m, const int16_t *samples, size_t count)
{
    (void)m;
    cart_audio_trace *trace = opaque;
    trace->samples = count;
    if (count >= 2)
        for (unsigned i = 0; i < 4; i++)
            trace->first[i] = samples[i];
    return true;
}

TEST(md_machine_mixes_cartridge_audio_pins_into_separate_channels)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, reset}};
    static const rl_unit main = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "main"};
    const rl_unit *a[] = {&main}, *b[] = {&md_test_z80};
    cart_audio_trace baseline = {0}, trace = {.increasing = true};
    const md_cart_audio audio = {.opaque = &trace, .sample = cart_audio_pins};
    md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom},
        .main_units = a, .z80_units = b, .main_count = 1, .z80_count = 1, .frame = capture_cart_audio, .user = &baseline};
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    CHECK_EQ(md_machine_run(&machine), 0);
    md_machine_free(&machine);
    cfg.cart.audio = &audio;
    cfg.user = &trace;
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    CHECK_EQ(md_machine_run(&machine), 0);
    CHECK(trace.samples >= 2);
    CHECK_EQ(trace.samples, baseline.samples);
    CHECK_EQ(trace.first[0] - baseline.first[0], 1000);
    CHECK_EQ(trace.first[1], baseline.first[1]);
    CHECK_EQ(trace.first[2] - baseline.first[2], -5);
    CHECK_EQ(trace.first[3] - baseline.first[3], -2000);
    CHECK_EQ(trace.calls, trace.samples);
    CHECK(trace.increasing);
    CHECK(trace.last_master <= machine.vdp.clock);
    md_machine_free(&machine);
}

static bool cart_video_color(void *opaque, uint32_t x, uint32_t y, uint32_t *rgb)
{
    (void)x;
    (void)y;
    size_t *pixels = opaque;
    (*pixels)++;
    *rgb = 0xce1974;
    return true;
}

static bool present_cart_frame(void *opaque, md_machine *m, const int16_t *pcm, size_t count)
{
    (void)opaque;
    (void)pcm;
    (void)count;
    static uint8_t rgb[MD_VDP_W * MD_VDP_H * 3];
    md_picture(&m->vdp, rgb);
    return true;
}

static void check_cart_av_lines(bool model3)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, reset}};
    static const rl_unit main = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "main"};
    const rl_unit *a[] = {&main}, *b[] = {&md_test_z80};
    size_t pixels = 0;
    cart_audio_trace trace = {.increasing = true};
    const md_cart_audio source = {.opaque = &trace, .sample = cart_audio_pins};
    const md_vdp_underlay underlay = {.opaque = &pixels, .pixel = cart_video_color};
    const md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom, .audio = &source, .underlay = &underlay},
        .main_units = a, .z80_units = b, .main_count = 1, .z80_count = 1, .model3_va2 = model3, .frame = present_cart_frame};
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    md_bus_write16(&machine.bus, 0, 0xc00004, 0x8144);
    CHECK_EQ(md_machine_run(&machine), 0);
    if (model3) {
        CHECK_EQ(trace.calls, 0);
        CHECK_EQ(pixels, 0);
    } else {
        CHECK(trace.calls > 0);
        CHECK(pixels > 0);
    }
    md_machine_free(&machine);
}

TEST(md_machine_early_console_connects_cartridge_av_pins)
{
    check_cart_av_lines(false);
}

TEST(md_machine_model3_va2_does_not_connect_cartridge_av_pins)
{
    check_cart_av_lines(true);
}

typedef struct {
    uint8_t reg;
    bool accept;
    unsigned reads, writes, frames;
    uint32_t read_addr, write_addr;
    uint8_t read_lanes, write_lanes;
} cart_decoder_trace;

static bool decode_read(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t *data)
{
    (void)now;
    cart_decoder_trace *trace = opaque;
    trace->reads++;
    trace->read_addr = addr;
    trace->read_lanes = (uint8_t)((upper ? 2 : 0) | (lower ? 1 : 0));
    if (!trace->accept || addr != 0x800042u || !upper || lower)
        return false;
    *data = (uint16_t)((uint16_t)trace->reg << 8 | 0xd0u);
    return true;
}

static bool decode_write(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t data)
{
    (void)now;
    cart_decoder_trace *trace = opaque;
    trace->writes++;
    trace->write_addr = addr;
    trace->write_lanes = (uint8_t)((upper ? 2 : 0) | (lower ? 1 : 0));
    if (addr != 0xa15042u || upper || !lower)
        return false;
    trace->reg = (uint8_t)data;
    return true;
}

static RL_LIFTED(cart_decoder_main)
{
    md_main_write(c, mem, 0xff0040, 1, 0x19);
    md_main_write(c, mem, 0xa15043, 1, 0xbe);
    md_main_write(c, mem, 0xff0041, 1, 0x57);
    const uint64_t data = md_main_read(c, mem, 0x800042, 1);
    md_main_write(c, mem, 0xff0042, 1, data);
    md_main_write(c, mem, 0xff0043, 1, 0xcf);
    for (;;) {
        c->time.budget -= 16;
        if (rl_sync(c, mem, 0x200))
            return RL_PENDING;
    }
}

static bool stop_decoder_fixture(void *opaque, md_machine *m, const int16_t *pcm, size_t samples)
{
    (void)m;
    (void)pcm;
    (void)samples;
    cart_decoder_trace *trace = opaque;
    trace->frames++;
    return true;
}

static void check_cart_decoder(bool accept)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, cart_decoder_main}};
    static const rl_unit main = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "main"};
    const rl_unit *a[] = {&main};
    cart_decoder_trace trace = {.accept = accept};
    const md_cart_decode decode = {.opaque = &trace, .read = decode_read, .write = decode_write};
    const md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom, .decode = &decode},
        .main_units = a, .main_count = 1, .frame = stop_decoder_fixture, .user = &trace};
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    CHECK_EQ(md_machine_run(&machine), 0);
    CHECK_EQ(trace.frames, 1);
    CHECK_EQ(machine.bus.ram[0x40], 0x19);
    CHECK_EQ(machine.bus.ram[0x41], 0x57);
    CHECK_EQ(trace.writes, 1);
    CHECK_EQ(trace.write_addr, 0xa15042);
    CHECK_EQ(trace.write_lanes, 1);
    CHECK_EQ(trace.reads, 1);
    CHECK_EQ(trace.read_addr, 0x800042);
    CHECK_EQ(trace.read_lanes, 2);
    CHECK_EQ(machine.bus.ram[0x42], accept ? 0xbe : 0);
    CHECK_EQ(machine.bus.ram[0x43], accept ? 0xcf : 0);
    md_machine_free(&machine);
}

TEST(md_machine_cartridge_acknowledges_full_address_and_byte_lane)
{
    check_cart_decoder(true);
}

TEST(md_machine_cartridge_does_not_complete_a_cycle_without_dtack)
{
    check_cart_decoder(false);
}

typedef struct {
    uint32_t addr;
    bool write;
    unsigned frames;
} cart_wait_fixture;

static RL_LIFTED(cart_wait_main)
{
    const md_machine *m = c->ints->opaque;
    const cart_wait_fixture *f = m->state->cfg.user;
    md_main_write(c, mem, 0xff0040u, 1, 0x43u);
    c->pc = 0x200u;
    if (f->write)
        md_main_write(c, mem, f->addr, 1, 0x71u);
    else
        (void)md_main_read(c, mem, f->addr, 1);
    md_main_write(c, mem, 0xff0041u, 1, 0x82u);
    for (;;) {
        c->time.budget -= 16;
        if (rl_sync(c, mem, 0x200))
            return RL_PENDING;
    }
}

static bool stop_cart_wait_fixture(void *opaque, md_machine *m, const int16_t *pcm, size_t samples)
{
    (void)m;
    (void)pcm;
    (void)samples;
    cart_wait_fixture *f = opaque;
    return ++f->frames == 2;
}

static void check_cart_wait(uint32_t addr, bool write)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, cart_wait_main}};
    static const rl_unit main = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "main"};
    const rl_unit *a[] = {&main};
    cart_wait_fixture f = {.addr = addr, .write = write};
    const md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom}, .main_units = a,
        .main_count = 1, .frame = stop_cart_wait_fixture, .user = &f};
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    CHECK_EQ(md_machine_run(&machine), 0);
    CHECK_EQ(f.frames, 2);
    CHECK_EQ(machine.bus.ram[0x40], 0x43u);
    uint8_t past = machine.bus.ram[0x41];
    md_machine_free(&machine);
    CHECK_EQ(past, 0u);
}

TEST(md_machine_unacknowledged_cart_reads_park_68000)
{
    check_cart_wait(0x800000u, false);
    check_cart_wait(0xa15000u, false);
    check_cart_wait(0xb00000u, false);
}

TEST(md_machine_unacknowledged_cart_writes_park_68000)
{
    check_cart_wait(0x9fffffu, true);
    check_cart_wait(0xa15fffu, true);
    check_cart_wait(0xbfffffu, true);
}

static bool tas_cart_read(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t *data)
{
    (void)now;
    cart_decoder_trace *trace = opaque;
    trace->reads++;
    trace->read_addr = addr;
    trace->read_lanes = (uint8_t)((upper ? 2 : 0) | (lower ? 1 : 0));
    *data = 0xd03cu;
    return trace->accept;
}

static bool tas_cart_write(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t data)
{
    (void)now;
    cart_decoder_trace *trace = opaque;
    trace->writes++;
    trace->write_addr = addr;
    trace->write_lanes = (uint8_t)((upper ? 2 : 0) | (lower ? 1 : 0));
    trace->reg = (uint8_t)data;
    return true;
}

static RL_LIFTED(tas_cart_main)
{
    c->pc = 0x200u;
    const uint8_t old = rl_m68k_tas(c, mem, 0xb00043u);
    md_main_write(c, mem, 0xff0040u, 1, old);
    md_main_write(c, mem, 0xff0041u, 1, 0x91u);
    for (;;) {
        c->time.budget -= 16;
        if (rl_sync(c, mem, 0x200))
            return RL_PENDING;
    }
}

static void check_tas_cart(bool accept, bool write_back)
{
    static const rl_fn_entry fns[] = {{RL_M68K_ENTRY, 2, 0, tas_cart_main}};
    static const rl_unit main = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "main"};
    const rl_unit *a[] = {&main};
    cart_decoder_trace trace = {.accept = accept};
    const md_cart_decode decode = {.opaque = &trace, .read = tas_cart_read, .write = tas_cart_write};
    const md_machine_config cfg = {.cart = {.rom = rom, .rom_size = sizeof rom, .decode = &decode}, .model3_va2 = write_back,
        .main_units = a, .main_count = 1, .frame = stop_decoder_fixture, .user = &trace};
    CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
    CHECK_EQ(md_machine_init(&machine, &cfg), 0);
    CHECK_EQ(md_machine_run(&machine), 0);
    CHECK_EQ(trace.frames, 1);
    CHECK_EQ(trace.reads, 1);
    CHECK_EQ(trace.read_addr, 0xb00042u);
    CHECK_EQ(trace.read_lanes, 1);
    CHECK_EQ(trace.writes, accept && write_back ? 1 : 0);
    if (accept && write_back) {
        CHECK_EQ(trace.write_addr, 0xb00042u);
        CHECK_EQ(trace.write_lanes, 1);
        CHECK_EQ(trace.reg, 0xbcu);
    }
    CHECK_EQ(machine.bus.ram[0x40], accept ? 0x3cu : 0u);
    CHECK_EQ(machine.bus.ram[0x41], accept ? 0x91u : 0u);
    md_machine_free(&machine);
}

TEST(md_machine_cartridge_tas_reads_without_writing_on_the_default_board)
{
    check_tas_cart(true, false);
}

TEST(md_machine_cartridge_tas_writes_only_the_selected_lane_on_va2)
{
    check_tas_cart(true, true);
}

TEST(md_machine_cartridge_tas_waits_for_dtack_before_any_write)
{
    check_tas_cart(false, true);
}
