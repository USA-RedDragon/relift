/**
 * @file bios_test.c
 * @brief The BIOS in C on the TLCS-900/H layer: the tables at 0xFFFE00 and
 * 0xFFFF00 and their dispatch slots, the boot state, each system call's
 * effect through the call table and through SWI 1, the interrupt vectors
 * forwarding to the user vectors, and the frame loop on the scheduler with
 * a C function standing in for lifted code, and the audio hook the parity
 * logs read.
 */
#include "runner.h"
#include "ngprun.h"
#include "ngpsave.h"
#include "tlcs900h.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ENTRY 0x200040u
#define USER_VBLANK 0x205000u

static bool core_ready;
static rl_ngp h;

static uint8_t rom[0x80000];

static void make_rom(bool color)
{
    memset(rom, 0xFF, sizeof rom);
    memcpy(rom, " LICENSED BY SNK CORPORATION", 28);
    rom[0x1C] = (uint8_t)ENTRY;
    rom[0x1D] = (uint8_t)(ENTRY >> 8);
    rom[0x1E] = (uint8_t)(ENTRY >> 16);
    rom[0x23] = color ? 0x10 : 0x00;
    memcpy(rom + 0x24, "BIOS TEST   ", 12);
}

static bool boot_ports;

static bool boot(bool color_cart)
{
    if (!core_ready) {
        if (rl_core_init(rl_ngp_guest(), rl_tlcs900h_cpu()) != 0)
            return false;
        rl_units_reset();
        core_ready = true;
    }
    make_rom(color_cart);
    ngp_config cfg = {.color = true, .rom = rom, .rom_len = sizeof rom, .clock = {0x26, 0x12, 0x24, 0x10, 0x20, 0x30, 4}};
    rl_ngp_options opt = {.language = 1, .ports = boot_ports};
    if (rl_ngp_init(&h, &cfg, &opt) != 0)
        return false;
    rl_thread_bind(h.thread);
    return true;
}

static void set3(unsigned reg, uint32_t v) { rl_tlcs900h_set_bank(h.ctx, 3, reg, v); }

static uint8_t ra3(void) { return (uint8_t)rl_tlcs900h_bank(h.ctx, 3, 0); }

static void push32(uint32_t v)
{
    h.ctx->xsp -= 4;
    rl_tlcs900h_write(h.ctx, h.mem, h.ctx->xsp, 4, v);
}

static void push16(uint16_t v)
{
    h.ctx->xsp -= 2;
    rl_tlcs900h_write(h.ctx, h.mem, h.ctx->xsp, 2, v);
}

static uint32_t ld32(uint32_t a) { return rl_tlcs900h_read(h.ctx, h.mem, a, 4); }

static uint64_t call_table(unsigned n)
{
    uint32_t target = ld32(RL_NGP_SYSCALL_TABLE + 4u * n);
    rl_fn fn = rl_dispatch_find(target);
    if (!fn)
        return 99;
    push32(0x201234);
    uint32_t sp = h.ctx->xsp;
    uint64_t r = fn(h.ctx, h.mem);
    return h.ctx->xsp == sp + 4 ? r : 98;
}

static uint64_t swi1(unsigned n)
{
    uint32_t w = rl_tlcs900h_bank(h.ctx, 3, 0);
    set3(0, (w & ~0xFF00u) | (uint32_t)n << 8);
    push32(0x201238);
    push16(rl_tlcs900h_sr(h.ctx));
    h.ctx->intnest++;
    uint32_t target = ld32(RL_NGP_VECTOR_TABLE + 4u);
    rl_fn fn = rl_dispatch_find(target);
    return fn ? fn(h.ctx, h.mem) : 99;
}

TEST(tables_point_at_dispatch_slots_in_the_bios_area)
{
    CHECK(boot(true));
    for (unsigned n = 0; n < RL_NGP_SYSCALLS; n++) {
        uint32_t t = ld32(RL_NGP_SYSCALL_TABLE + 4u * n);
        CHECK(t >= NGP_BIOS_BASE);
        CHECK(rl_dispatch_find(t) != NULL);
    }
    for (unsigned k = 0; k < 64; k++) {
        uint32_t t = ld32(RL_NGP_VECTOR_TABLE + 4u * k);
        CHECK(t >= NGP_BIOS_BASE);
        CHECK(rl_dispatch_find(t) != NULL);
    }
    CHECK_EQ(ld32(RL_NGP_SYSCALL_TABLE + 4u * RL_NGP_VECT_FLASHWRITE), RL_NGP_SYSCALL(RL_NGP_VECT_FLASHWRITE));
    CHECK_EQ(ld32(RL_NGP_VECTOR_TABLE + 0x2C), RL_NGP_VECTOR(0x0B));
    rl_ngp_free(&h);
}

TEST(boot_state_for_a_color_cartridge)
{
    CHECK(boot(true));
    rl_ctx *c = h.ctx;
    CHECK_EQ(c->xsp, 0x6C00);
    CHECK_EQ(c->iff, 7);
    CHECK_EQ(c->rfp, 0);
    CHECK_EQ(h.mem[RL_NGP_LANGUAGE], 1);
    CHECK_EQ(h.mem[RL_NGP_OS_VERSION], 0x10);
    CHECK_EQ(h.mem[RL_NGP_USER_BOOT], 0x40);
    CHECK_EQ(h.mem[RL_NGP_BATTERY] | h.mem[RL_NGP_BATTERY + 1] << 8, 0x3FF);
    CHECK_EQ(ld32(RL_NGP_USER_VECTORS), RL_NGP_VECTOR(0x3F));
    CHECK_EQ(ld32(0x6FFC), RL_NGP_VECTOR(0x3F));
    CHECK_EQ(h.m.ints[NGP_INT4].priority, 4);
    CHECK(h.m.ints[NGP_INT4].edge_falling);
    CHECK(h.m.ints[NGP_NMI].enable);
    CHECK_EQ(h.m.gear, 0);
    CHECK_EQ(h.m.kge.s.color_mode, 0);
    CHECK_EQ(h.m.kge.s.window_hlength, NGP_KGE_WIDTH);
    CHECK_EQ(h.m.kge.s.window_vlength, NGP_KGE_HEIGHT);
    CHECK(h.m.kge.s.vblank_enable);
    rl_ngp_free(&h);
}

TEST(boot_state_for_a_monochrome_cartridge_on_color)
{
    CHECK(boot(false));
    CHECK_EQ(h.m.kge.s.color_mode, 1);
    CHECK_EQ(h.m.kge.s.colors[0xC0], 0x0FFF);
    CHECK_EQ(h.m.kge.s.colors[0xC7], 0x0FFF - 7 * 0x0222);
    rl_ngp_free(&h);
}

TEST(shutdown_stops_the_run)
{
    CHECK(boot(true));
    CHECK_EQ(call_table(RL_NGP_VECT_SHUTDOWN), RL_OK);
    CHECK(h.bios.shutdown);
    CHECK(h.stop);
    CHECK_EQ(h.bios.calls[0], 1);
    rl_ngp_free(&h);
}

TEST(clockgearset_changes_the_gear_and_the_cpu_ratio)
{
    CHECK(boot(true));
    set3(1, 0x0300);
    CHECK_EQ(call_table(RL_NGP_VECT_CLOCKGEARSET), RL_OK);
    CHECK_EQ(h.m.gear, 3);
    set3(1, 0x0900);
    CHECK_EQ(call_table(RL_NGP_VECT_CLOCKGEARSET), RL_OK);
    CHECK_EQ(h.m.gear, 4);
    rl_ngp_free(&h);
}

TEST(rtcget_writes_the_clock_in_bcd)
{
    CHECK(boot(true));
    set3(3, 0x4100);
    CHECK_EQ(call_table(RL_NGP_VECT_RTCGET), RL_OK);
    static const uint8_t want[7] = {0x26, 0x12, 0x24, 0x10, 0x20, 0x30, 0x24};
    for (unsigned i = 0; i < 7; i++)
        CHECK_EQ(h.mem[0x4100 + i], want[i]);
    rl_ngp_free(&h);
}

TEST(intlvset_sets_a_source_level)
{
    CHECK(boot(true));
    set3(1, 0x0503);
    CHECK_EQ(call_table(RL_NGP_VECT_INTLVSET), RL_OK);
    CHECK_EQ(h.m.ints[NGP_INTT0].priority, 5);
    CHECK_EQ(h.m.ints[NGP_INTT1].priority, 0);
    set3(1, 0x0602);
    CHECK_EQ(call_table(RL_NGP_VECT_INTLVSET), RL_OK);
    CHECK_EQ(h.m.ints[NGP_INT5].priority, 6);
    CHECK_EQ(h.m.ints[NGP_INT4].priority, 4);
    set3(1, 0x0300);
    CHECK_EQ(call_table(RL_NGP_VECT_INTLVSET), RL_OK);
    CHECK_EQ(h.m.ints[NGP_INT0].priority, 3);
    rl_ngp_free(&h);
}

static uint8_t chr_byte(unsigned ch, unsigned row, unsigned half)
{
    return ngp_bus_read(&h.m, 0xA000u + 16u * ch + 2u * row + half, rl_sched_now(h.cpu));
}

TEST(sysfontset_writes_the_glyphs_to_the_character_ram)
{
    CHECK(boot(true));
    set3(0, 0x0013);
    CHECK_EQ(call_table(RL_NGP_VECT_SYSFONTSET), RL_OK);
    CHECK_EQ(h.bios.calls[RL_NGP_VECT_SYSFONTSET], 1);
    CHECK_EQ(chr_byte(0x41, 0, 1), 0x5F);
    CHECK_EQ(chr_byte(0x41, 0, 0), 0xD5);
    CHECK_EQ(chr_byte(0x41, 3, 1), 0x7F);
    CHECK_EQ(chr_byte(0x41, 3, 0), 0xF5);
    CHECK_EQ(chr_byte(0x20, 5, 1), 0x55);
    CHECK_EQ(chr_byte(0x20, 5, 0), 0x55);
    CHECK_EQ(chr_byte(0xFF, 7, 0), 0x55);
    CHECK_EQ(chr_byte(0x5F, 7, 0), 0xF5);
    rl_ngp_free(&h);
}

TEST(sysfontset_uses_the_palette_codes_of_ra3)
{
    CHECK(boot(true));
    set3(0, 0x0003);
    CHECK_EQ(call_table(RL_NGP_VECT_SYSFONTSET), RL_OK);
    CHECK_EQ(chr_byte(0x20, 0, 0), 0x00);
    CHECK_EQ(chr_byte(0x41, 0, 1), 0x0F);
    rl_ngp_free(&h);
}

TEST(flashwrite_programs_256_byte_units_from_ram)
{
    CHECK(boot(true));
    for (unsigned i = 0; i < 512; i++)
        h.mem[0x4400 + i] = (uint8_t)(i ^ 0x5A);
    uint32_t dst = 0x70000;
    set3(0, 0x0000);
    set3(1, 0x0002);
    set3(3, 0x4400);
    set3(2, dst);
    CHECK_EQ(call_table(RL_NGP_VECT_FLASHWRITE), RL_OK);
    CHECK_EQ(ra3(), RL_NGP_SYS_SUCCESS);
    for (unsigned i = 0; i < 512; i++)
        CHECK_EQ(h.mem[NGP_CART0_BASE + dst + i], (uint8_t)(i ^ 0x5A));
    CHECK(h.m.flash[0].blocks[7].dirty);
    set3(0, 0x0000);
    set3(1, 0x0001);
    set3(3, 0x4400);
    set3(2, dst);
    h.mem[0x4400] = 0xFF;
    CHECK_EQ(call_table(RL_NGP_VECT_FLASHWRITE), RL_OK);
    CHECK_EQ(ra3(), RL_NGP_SYS_FAILURE);
    set3(0, 0x0001);
    CHECK_EQ(call_table(RL_NGP_VECT_FLASHWRITE), RL_OK);
    CHECK_EQ(ra3(), RL_NGP_SYS_FAILURE);
    rl_ngp_free(&h);
}

TEST(flashers_erases_one_block)
{
    CHECK(boot(true));
    h.mem[NGP_CART0_BASE + 0x70010] = 0x00;
    h.mem[NGP_CART0_BASE + 0x60010] = 0x00;
    set3(0, 0x0000);
    set3(1, 0x0700);
    CHECK_EQ(call_table(RL_NGP_VECT_FLASHERS), RL_OK);
    CHECK_EQ(ra3(), RL_NGP_SYS_SUCCESS);
    CHECK_EQ(h.mem[NGP_CART0_BASE + 0x70010], 0xFF);
    CHECK_EQ(h.mem[NGP_CART0_BASE + 0x60010], 0x00);
    rl_ngp_free(&h);
}

TEST(flashallers_erases_all_but_the_system_block)
{
    CHECK(boot(true));
    h.mem[NGP_CART0_BASE + 0x10] = 0x00;
    h.mem[NGP_CART0_BASE + 0x7C010] = 0x00;
    set3(0, 0x0000);
    CHECK_EQ(call_table(RL_NGP_VECT_FLASHALLERS), RL_OK);
    CHECK_EQ(ra3(), RL_NGP_SYS_SUCCESS);
    CHECK_EQ(h.mem[NGP_CART0_BASE + 0x10], 0xFF);
    CHECK_EQ(h.mem[NGP_CART0_BASE + 0x7C010], 0x00);
    rl_ngp_free(&h);
}

TEST(flashprotect_protects_blocks_for_good)
{
    CHECK(boot(true));
    set3(0, 0x0000);
    set3(1, 0x0502);
    CHECK_EQ(call_table(RL_NGP_VECT_FLASHPROTECT), RL_OK);
    CHECK_EQ(ra3(), RL_NGP_SYS_SUCCESS);
    CHECK(!h.m.flash[0].blocks[5].writable);
    CHECK(!h.m.flash[0].blocks[6].writable);
    CHECK(h.m.flash[0].blocks[7].writable);
    set3(1, 0x0500);
    CHECK_EQ(call_table(RL_NGP_VECT_FLASHERS), RL_OK);
    CHECK_EQ(ra3(), RL_NGP_SYS_FAILURE);
    rl_ngp_free(&h);
}

TEST(alarmset_and_alarmdownset_keep_the_time)
{
    CHECK(boot(true));
    set3(2, 0x2500);
    set3(1, 0x0730);
    CHECK_EQ(call_table(RL_NGP_VECT_ALARMSET), RL_OK);
    CHECK_EQ(ra3(), RL_NGP_SYS_SUCCESS);
    CHECK(h.bios.alarm_on);
    CHECK_EQ(h.bios.alarm[0], 0x25);
    CHECK_EQ(h.bios.alarm[1], 0x07);
    CHECK_EQ(h.bios.alarm[2], 0x30);
    CHECK_EQ(call_table(RL_NGP_VECT_ALARMDOWNSET), RL_OK);
    CHECK(h.bios.alarm_down_on);
    rl_ngp_free(&h);
}

TEST(gemodeset_switches_the_color_mode)
{
    CHECK(boot(true));
    set3(1, 0x0100);
    CHECK_EQ(call_table(RL_NGP_VECT_GEMODESET), RL_OK);
    CHECK_EQ(h.m.kge.s.color_mode, 1);
    set3(1, 0x0000);
    CHECK_EQ(call_table(RL_NGP_VECT_GEMODESET), RL_OK);
    CHECK_EQ(h.m.kge.s.color_mode, 0);
    rl_ngp_free(&h);
}

TEST(comm_calls_report_no_link)
{
    CHECK(boot(true));
    CHECK_EQ(call_table(RL_NGP_VECT_COMINIT), RL_OK);
    CHECK_EQ(ra3(), RL_NGP_SYS_SUCCESS);
    set3(0, 0x1234);
    CHECK_EQ(call_table(RL_NGP_VECT_COMRECIVESTATUS), RL_OK);
    CHECK_EQ(rl_tlcs900h_bank(h.ctx, 3, 0) & 0xFFFF, 0);
    CHECK_EQ(call_table(RL_NGP_VECT_COMGETDATA), RL_OK);
    CHECK_EQ(ra3(), RL_NGP_SYS_FAILURE);
    rl_ngp_free(&h);
}

TEST(swi1_runs_the_call_in_rw3_and_returns_as_reti)
{
    CHECK(boot(true));
    h.ctx->iff = 2;
    h.ctx->f = 0x41;
    uint32_t sp = h.ctx->xsp;
    set3(1, 0x0400);
    h.ctx->iff = 2;
    CHECK_EQ(swi1(RL_NGP_VECT_CLOCKGEARSET), RL_OK);
    CHECK_EQ(h.m.gear, 4);
    CHECK_EQ(h.ctx->xsp, sp);
    CHECK_EQ(h.ctx->iff, 2);
    CHECK_EQ(h.ctx->f, 0x41);
    CHECK_EQ(h.ctx->intnest, 0);
    CHECK_EQ(h.bios.last, RL_NGP_VECT_CLOCKGEARSET);
    rl_ngp_free(&h);
}

static int user_vblank_calls;

static uint64_t user_vblank(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    user_vblank_calls++;
    uint16_t sr = (uint16_t)rl_tlcs900h_read(c, h.mem, c->xsp, 2);
    c->xsp += 6;
    c->intnest--;
    rl_tlcs900h_iff(c, (uint8_t)((sr >> 12) & 7u));
    return RL_OK;
}

TEST(vblank_vector_updates_the_lever_and_forwards_to_the_user_vector)
{
    CHECK(boot(true));
    CHECK_EQ(rl_dispatch_set(USER_VBLANK, user_vblank), 0);
    user_vblank_calls = 0;
    ngp_set_buttons(&h.m, NGP_BUTTON_A | NGP_BUTTON_UP);
    rl_fn v = rl_dispatch_find(ld32(RL_NGP_VECTOR_TABLE + 0x2C));
    CHECK(v != NULL);
    push32(0x200100);
    push16(rl_tlcs900h_sr(h.ctx));
    CHECK_EQ(v(h.ctx, h.mem), RL_OK);
    CHECK_EQ(user_vblank_calls, 0);
    CHECK_EQ(h.bios.unset, 1);
    CHECK_EQ(h.mem[RL_NGP_SYS_LEVER], 0x11);
    h.mem[0x6FCC] = (uint8_t)USER_VBLANK;
    h.mem[0x6FCD] = (uint8_t)(USER_VBLANK >> 8);
    h.mem[0x6FCE] = (uint8_t)(USER_VBLANK >> 16);
    h.mem[0x6FCF] = 0;
    uint32_t sp = h.ctx->xsp;
    push32(0x200100);
    push16(rl_tlcs900h_sr(h.ctx));
    CHECK_EQ(v(h.ctx, h.mem), RL_OK);
    CHECK_EQ(user_vblank_calls, 1);
    CHECK_EQ(h.bios.forwarded, 1);
    CHECK_EQ(h.ctx->xsp, sp);
    rl_ngp_free(&h);
}

TEST(nmi_vector_requests_a_shutdown)
{
    CHECK(boot(true));
    rl_fn v = rl_dispatch_find(ld32(RL_NGP_VECTOR_TABLE + 0x20));
    push32(0x200100);
    push16(rl_tlcs900h_sr(h.ctx));
    CHECK_EQ(v(h.ctx, h.mem), RL_OK);
    CHECK_EQ(h.mem[RL_NGP_USER_SHUTDOWN], 0x80);
    rl_ngp_free(&h);
}

static int frames_seen;

static bool stop_after_three(rl_ngp *hh, uint64_t frame)
{
    (void)hh;
    frames_seen = (int)frame + 1;
    return frame >= 2;
}

static uint64_t spin(rl_ctx *c, uint8_t *mem)
{
    for (;;) {
        c->time.budget -= 20;
        if (c->time.budget <= 0) {
            int r = rl_sync(c, mem, ENTRY);
            if (r != RL_OK)
                return (uint64_t)r;
        }
    }
}

static uint64_t vblank_entry(rl_ctx *c, uint8_t *mem)
{
    push32(c->ret);
    push16(rl_tlcs900h_sr(c));
    c->intnest++;
    rl_tlcs900h_update(c);
    rl_fn fn = rl_dispatch_find(ld32(RL_NGP_VECTOR_TABLE + 0x2C));
    return fn ? fn(c, mem) : RL_PENDING;
}

static uint64_t entry_ei(rl_ctx *c, uint8_t *mem)
{
    rl_tlcs900h_iff(c, 0);
    RL_MUSTTAIL return spin(c, mem);
}

TEST(frame_loop_runs_vblank_through_the_bios_and_stops_at_the_frame_edge)
{
    CHECK(boot(true));
    CHECK_EQ(rl_dispatch_set(USER_VBLANK, user_vblank), 0);
    CHECK_EQ(rl_dispatch_set(ENTRY, entry_ei), 0);
    CHECK_EQ(rl_dispatch_set(RL_TLCS900H_ENTRY + 0x2C / 4, vblank_entry), 0);
    for (unsigned i = 0; i < 4; i++)
        h.mem[0x6FCC + i] = (uint8_t)(USER_VBLANK >> (8 * i));
    h.on_frame = stop_after_three;
    user_vblank_calls = 0;
    frames_seen = 0;
    int r = rl_ngp_run(&h);
    CHECK_EQ(r, RL_PENDING);
    CHECK_EQ(rl_common(h.ctx)->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(frames_seen, 3);
    CHECK_EQ(user_vblank_calls, 2);
    CHECK_EQ(h.bios.forwarded, 2);
    uint64_t t = rl_sched_now(h.cpu);
    CHECK(t >= 2ull * 199 * 515 + 152 * 515);
    CHECK(t < 3ull * 199 * 515);
    CHECK(h.audio_frames > 0);
    rl_ngp_free(&h);
}

static uint64_t audio_seen;
static bool audio_in_range = true;

static void count_audio(rl_ngp *hh, const ngp_t6w28_sample *s, size_t n)
{
    (void)hh;
    audio_seen += n;
    for (size_t i = 0; i < n; i++)
        audio_in_range &= s[i].left >= 0.0 && s[i].left <= 1.0 && s[i].right >= 0.0 && s[i].right <= 1.0;
}

TEST(audio_hook_sees_every_sample_the_frame_edge_drains)
{
    CHECK(boot(true));
    CHECK_EQ(rl_dispatch_set(USER_VBLANK, user_vblank), 0);
    CHECK_EQ(rl_dispatch_set(ENTRY, entry_ei), 0);
    CHECK_EQ(rl_dispatch_set(RL_TLCS900H_ENTRY + 0x2C / 4, vblank_entry), 0);
    h.on_frame = stop_after_three;
    h.on_audio = count_audio;
    audio_seen = 0;
    audio_in_range = true;
    (void)rl_ngp_run(&h);
    CHECK(audio_seen > 0);
    CHECK_EQ(audio_seen, h.audio_frames);
    CHECK(audio_in_range);
    CHECK(audio_seen >= rl_sched_now(h.cpu) / NGP_T6W28_DIV - 1u);
    rl_ngp_free(&h);
}

static uint8_t pad_by_frame[8];

static uint64_t pad_spin(rl_ctx *c, uint8_t *mem)
{
    rl_tlcs900h_iff(c, 0);
    for (;;) {
        c->time.budget -= 20;
        if (h.m.frames < 8)
            pad_by_frame[h.m.frames] = ngp_bus_read(&h.m, 0xB0, rl_sched_now(h.cpu));
        if (c->time.budget <= 0) {
            int r = rl_sync(c, mem, ENTRY);
            if (r != RL_OK)
                return (uint64_t)r;
        }
    }
}

static bool stop_after_six(rl_ngp *hh, uint64_t frame)
{
    (void)hh;
    frames_seen = (int)frame + 1;
    return frame >= 5;
}

TEST(an_input_script_drives_the_joypad_byte_the_cart_reads)
{
    boot_ports = true;
    rl_ports_script_reset();
    CHECK(rl_ports_set_script("2+2:p1.a,2+2:p1.up,3+1:p1.option"));
    CHECK(boot(true));
    CHECK_EQ(rl_dispatch_set(USER_VBLANK, user_vblank), 0);
    CHECK_EQ(rl_dispatch_set(ENTRY, pad_spin), 0);
    CHECK_EQ(rl_dispatch_set(RL_TLCS900H_ENTRY + 0x2C / 4, vblank_entry), 0);
    for (unsigned i = 0; i < 4; i++)
        h.mem[0x6FCC + i] = (uint8_t)(USER_VBLANK >> (8 * i));
    memset(pad_by_frame, 0xEE, sizeof pad_by_frame);
    h.on_frame = stop_after_six;
    frames_seen = 0;
    (void)rl_ngp_run(&h);
    CHECK_EQ(pad_by_frame[0], 0);
    CHECK_EQ(pad_by_frame[1], 0);
    CHECK_EQ(pad_by_frame[2], 0);
    CHECK_EQ(pad_by_frame[3], 0x11);
    CHECK_EQ(pad_by_frame[4], 0x51);
    CHECK_EQ(pad_by_frame[5], 0);
    rl_ngp_free(&h);
    rl_ports_script_reset();
    boot_ports = false;
}

static uint8_t save_buf[0x20000];

TEST(modified_flash_blocks_survive_a_restart_through_the_save_file)
{
    CHECK(boot(true));
    ngp_flash *f = &h.m.flash[0];
    unsigned b = 0;
    while (b < f->count && (!f->blocks[b].writable || f->blocks[b].offset < 0x10000u))
        b++;
    CHECK(b < f->count);
    uint32_t at = f->blocks[b].offset;
    CHECK(rl_ngp_save_size(&h) == 0);
    CHECK(ngp_flash_erase(f, b));
    CHECK(ngp_flash_program(f, at + 5u, 0xA5));
    CHECK(ngp_flash_program(f, at + 6u, 0x3C));
    size_t n = rl_ngp_save_encode(&h, save_buf, sizeof save_buf);
    CHECK_EQ(n, RL_NGP_SAVE_HEADER + 2u + f->blocks[b].length);
    const char *dir = getenv("TMPDIR");
    char path[512];
    snprintf(path, sizeof path, "%s/ngp-save-test.sav", dir ? dir : ".");
    remove(path);
    CHECK_EQ(rl_ngp_save_store(&h, path), 0);
    CHECK_EQ(rl_ngp_save_store(&h, path), 1);
    rl_ngp_free(&h);

    CHECK(boot(true));
    f = &h.m.flash[0];
    CHECK_EQ(f->rom[at + 5u], 0xFF);
    CHECK_EQ(rl_ngp_save_load(&h, path), 0);
    CHECK_EQ(f->rom[at + 5u], 0xA5);
    CHECK_EQ(f->rom[at + 6u], 0x3C);
    CHECK_EQ(f->rom[at + 7u], 0xFF);
    CHECK_EQ(ngp_flash_read(f, at + 5u), 0xA5);
    CHECK(rl_ngp_save_store(&h, path) == 1);
    CHECK(ngp_flash_program(f, at + 7u, 0x0F));
    CHECK_EQ(rl_ngp_save_store(&h, path), 0);
    rl_ngp_free(&h);

    CHECK(boot(true));
    CHECK_EQ(rl_ngp_save_load(&h, path), 0);
    CHECK_EQ(h.m.flash[0].rom[at + 5u], 0xA5);
    CHECK_EQ(h.m.flash[0].rom[at + 7u], 0x0F);
    rl_ngp_free(&h);
    remove(path);
    CHECK_EQ(rl_ngp_save_load(&h, path), 1);
}

TEST(a_save_of_another_cartridge_or_a_damaged_save_is_refused)
{
    CHECK(boot(true));
    ngp_flash *f = &h.m.flash[0];
    unsigned b = 0;
    while (!f->blocks[b].writable)
        b++;
    CHECK(ngp_flash_erase(f, b));
    size_t n = rl_ngp_save_encode(&h, save_buf, sizeof save_buf);
    CHECK(n > 0);
    uint8_t before = f->rom[f->blocks[b].offset];
    CHECK_EQ(rl_ngp_save_apply(&h, save_buf, n - 1u), -1);
    save_buf[8] ^= 1;
    CHECK_EQ(rl_ngp_save_apply(&h, save_buf, n), -1);
    save_buf[8] ^= 1;
    save_buf[0] = 'X';
    CHECK_EQ(rl_ngp_save_apply(&h, save_buf, n), -1);
    CHECK_EQ(f->rom[f->blocks[b].offset], before);
    rl_ngp_free(&h);
}

static int boundary_frames;

static bool count_frame(rl_ngp *hh, uint64_t frame)
{
    (void)hh;
    (void)frame;
    boundary_frames++;
    return false;
}

TEST(a_frame_edge_inside_an_instruction_reaches_on_frame_at_the_next_boundary)
{
    CHECK(boot(true));
    h.on_frame = count_frame;
    boundary_frames = 0;
    rl_tlcs900h_iff(h.ctx, 7);
    uint64_t frames = h.m.frames;
    (void)h.dev.read(&h.dev, 0x80, 1, h.m.now + 199u * 515u + 1u);
    CHECK(h.m.frames > frames);
    CHECK_EQ(boundary_frames, 0);
    CHECK(h.frame_due != 0);
    CHECK_EQ(rl_sync(h.ctx, h.mem, ENTRY), RL_OK);
    CHECK_EQ(boundary_frames, 1);
    CHECK_EQ(h.frame_due, 0);
    rl_ngp_free(&h);
}

static uint8_t round_byte;

static bool stop_at_round(rl_ngp *hh, uint64_t frame)
{
    if (hh->ctx->rep && frame == 0)
        round_byte = hh->mem[NGP_RAM_BASE];
    return true;
}

TEST(the_last_frame_sees_the_completed_repeat_round_before_irq_entry)
{
    CHECK(boot(true));
    h.on_frame = stop_at_round;
    round_byte = 0;
    rl_tlcs900h_iff(h.ctx, 0);
    h.ctx->rep = 1;
    (void)h.dev.read(&h.dev, 0x80, 1, h.m.now + 199u * 515u);
    h.mem[NGP_RAM_BASE] = 0x42;
    CHECK_EQ(rl_sync(h.ctx, h.mem, ENTRY), RL_PENDING);
    CHECK_EQ(round_byte, 0x42);
    CHECK_EQ(h.repeat_irqs, 0);
    CHECK_EQ(h.frame_due, 0);
    CHECK_EQ(rl_common(h.ctx)->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(rl_common(h.ctx)->pend.code, 0);
    rl_ngp_free(&h);
}

static uint64_t edge_then_return(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    (void)h.dev.read(&h.dev, 0x80, 1, h.m.now + 199u * 515u);
    return RL_OK;
}

TEST(return_without_a_boundary_does_not_publish_partial_ram)
{
    CHECK(boot(true));
    CHECK_EQ(rl_dispatch_set(ENTRY, edge_then_return), 0);
    h.on_frame = count_frame;
    boundary_frames = 0;
    CHECK_EQ(rl_ngp_run(&h), RL_PENDING);
    CHECK_EQ(boundary_frames, 0);
    CHECK_EQ(rl_common(h.ctx)->pend.code, RL_EXIT_SOFTWARE);
    rl_ngp_free(&h);
}

TEST(two_edges_without_a_boundary_reject_the_snapshot)
{
    CHECK(boot(true));
    h.on_frame = count_frame;
    boundary_frames = 0;
    (void)h.dev.read(&h.dev, 0x80, 1, h.m.now + 2u * 199u * 515u);
    CHECK_EQ(h.m.frames, 2);
    CHECK_EQ(boundary_frames, 0);
    CHECK_EQ(rl_sync(h.ctx, h.mem, ENTRY), RL_PENDING);
    CHECK_EQ(rl_common(h.ctx)->pend.code, RL_EXIT_SOFTWARE);
    CHECK_EQ(boundary_frames, 0);
    rl_ngp_free(&h);
}

static uint64_t halt_entry(rl_ctx *c, uint8_t *mem)
{
    rl_tlcs900h_iff(c, 7);
    rl_tlcs900h_wait(c, mem);
    return (uint64_t)rl_sync(c, mem, ENTRY);
}

TEST(masked_halt_delivers_idle_frames_and_stops_without_an_interrupt)
{
    CHECK(boot(true));
    CHECK_EQ(rl_dispatch_set(ENTRY, halt_entry), 0);
    h.on_frame = stop_after_three;
    frames_seen = 0;
    CHECK_EQ(rl_ngp_run(&h), RL_PENDING);
    CHECK_EQ(frames_seen, 3);
    CHECK_EQ(h.m.frames, 3);
    CHECK_EQ(h.frame_due, 0);
    CHECK_EQ(rl_common(h.ctx)->pend.code, 0);
    rl_ngp_free(&h);
}

TEST(each_byte_of_a_device_access_reaches_the_bus_in_its_own_bus_cycle)
{
    CHECK(boot(true));
    CHECK_EQ(h.m.gear, 0);
    CHECK_EQ(rl_ngp_byte_time(&h, 0xA2, 0, 1000), 1000);
    CHECK_EQ(rl_ngp_byte_time(&h, 0xA2, 1, 1000), 1002);
    CHECK_EQ(rl_ngp_byte_time(&h, 0x8000, 1, 1000), 1000);
    CHECK_EQ(rl_ngp_byte_time(&h, 0x8001, 1, 1000), 1002);
    CHECK_EQ(rl_ngp_byte_time(&h, 0x8000, 2, 1000), 1002);
    CHECK_EQ(rl_ngp_byte_time(&h, NGP_CART0_BASE + 1u, 0, 1000), 1000);
    CHECK_EQ(rl_ngp_byte_time(&h, NGP_CART0_BASE + 1u, 2, 1000), 1004);
    CHECK_EQ(rl_ngp_byte_time(&h, NGP_CART0_BASE + 1u, 3, 1000), 1008);

    uint64_t t = (h.m.now / NGP_T6W28_DIV + 4u) * NGP_T6W28_DIV - 1u;
    ngp_bus_write(&h.m, 0xB8, 0xAA, t, false);
    ngp_t6w28_sample s[8];
    while (ngp_t6w28_drain(&h.m.psg, s, 8) > 0) {
    }
    h.dev.write(&h.dev, 0xA2, 2, 0x4080, t);
    ngp_catch_up(&h.m, t + 2u * NGP_T6W28_DIV);
    CHECK_EQ(ngp_t6w28_drain(&h.m.psg, s, 8), 2);
    CHECK(s[0].right == 0x80 / 255.0);
    CHECK(s[0].left == 0.0);
    CHECK(s[1].right == 0x80 / 255.0);
    CHECK(s[1].left == 0x40 / 255.0);
    rl_ngp_free(&h);
}
