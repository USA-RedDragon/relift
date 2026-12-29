/**
 * @file test_gsp.c
 * @brief gsp::Gpu and gsp::Lcd through svcSendSyncRequest as libctru sends
 * them: the interrupt relay queue and its shared memory, VBlank and engine
 * interrupts, WriteHWRegs and ReadHWRegs, the engines started from their
 * registers and from the GX command queue, SetBufferSwap and the shared
 * framebuffer info taken at VBlank, command lists to the hook, the LCD
 * state and the screens as the viewer sees them.
 */
#include "gsp.h"
#include "runner.h"
#include "services.h"

#include <string.h>

#define TEXT 0x00100000u
#define SHM 0x10000000u
#define BUF 0x00200000u

static uint8_t g_text[0x1000];

static const ctr_segment g_segs[] = {
    { TEXT, 0x1000, g_text, sizeof g_text, CTR_PERM_R | CTR_PERM_X },
    { BUF, 0x1000, NULL, 0, CTR_PERM_R | CTR_PERM_W },
};

static int svc(rl_ctx *c, uint32_t n) { return rl_3ds_svc(c, rl_mem_base(), n); }

static bool boot(void)
{
    static const rl_guest_desc guest = { .name = "3ds-gsp-test", .page_size = CTR_PAGE, .address_bits = 32, .tick_hz = CTR_TICK_HZ };
    if (rl_core_init(&guest, rl_arm32_cpu()) != 0)
        return false;
    rl_units_reset();
    ctr_process_init();
    if (ctr_mem_init(g_segs, 2, 0x10000) != 0 || ctr_gsp_init() != 0)
        return false;
    rl_set_mem_base(ctr_p.vm.base);
    return true;
}

static rl_ctx *caller(void)
{
    ctr_thread *t = NULL;
    ctr_lock();
    uint32_t r = ctr_thread_create(TEXT, 0, CTR_STACK_TOP, 0x30, 0, &t);
    ctr_unlock();
    if (r != CTR_OK)
        return NULL;
    rl_thread_bind(t->rt);
    ctr_p.cores[0].holder = t;
    t->state = CTR_TS_RUNNING;
    return t->c;
}

static uint32_t session(const ctr_service *s)
{
    ctr_session *ss = ctr_session_new(s);
    uint32_t h = 0;
    ctr_lock();
    ctr_handle_add(&ss->o, &h);
    ctr_unlock();
    ctr_obj_unref(&ss->o);
    return h;
}

static int request(rl_ctx *c, uint32_t h, const uint32_t *words, uint32_t n, uint32_t *out)
{
    ctr_thread *t = ctr_self(c);
    for (uint32_t i = 0; i < n; i++)
        ctr_write32(ctr_cmdbuf(t) + 4u * i, words[i]);
    c->r[0] = h;
    int r = svc(c, 0x32);
    if (r == RL_OK)
        for (uint32_t i = 0; i < 12; i++)
            out[i] = ctr_read32(ctr_cmdbuf(t) + 4u * i);
    return r;
}

static uint32_t new_event(rl_ctx *c)
{
    c->r[1] = CTR_RESET_ONESHOT;
    svc(c, 0x17);
    return c->r[1];
}

static uint32_t linear(uint32_t size)
{
    uint32_t a = 0;
    ctr_lock();
    ctr_control_memory(0x10003u, 0, 0, size, CTR_PERM_R | CTR_PERM_W, &a);
    ctr_unlock();
    return a;
}

TEST(gsp_store_data_cache_accepts_a_current_process_linear_range)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t gpu = session(&ctr_srv_gsp_gpu), out[12];
    uint32_t at = linear(0x1000) + 32u;
    ctr_write32(at, 0xCAFE128Cu);
    uint32_t cmd[] = { 0x001F0082u, at, 64, 0, CTR_CUR_PROCESS };
    CHECK_EQ(request(c, gpu, cmd, 5, out), RL_OK);
    CHECK_EQ(out[0], 0x001F0040u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(ctr_read32(at), 0xCAFE128Cu);
}

static void linear_control(rl_ctx *c, uint32_t op, uint32_t at, uint32_t size, uint32_t perm, uint32_t result)
{
    c->r[0] = op;
    c->r[1] = at;
    c->r[2] = 0;
    c->r[3] = size;
    c->r[4] = perm;
    CHECK_EQ(svc(c, 0x01), RL_OK);
    CHECK_EQ(c->r[0], result);
}

TEST(gsp_and_kernel_agree_on_the_last_old_linear_page)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c != NULL);
    uint32_t gpu = session(&ctr_srv_gsp_gpu), out[12];
    const uint32_t last = 0x1BFFF000u, end = 0x1C000000u, word = end - 4u;
    c->r[1] = CTR_CUR_PROCESS;
    c->r[2] = 20;
    CHECK_EQ(svc(c, 0x2B), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(c->r[1], 0x0C000000u);
    CHECK_EQ(c->r[2], 0u);

    linear_control(c, 0x10003u, end, 0x1000u, 3, CTR_INVALID_ADDRESS);
    linear_control(c, 0x10003u, last, 0x2000u, 3, CTR_INVALID_ADDRESS);
    linear_control(c, 0x10003u, 0xFFFFF000u, 0x2000u, 3, CTR_INVALID_ADDRESS);
    linear_control(c, 0x10003u, last, 0x1000u, 3, CTR_OK);
    CHECK_EQ(c->r[1], last);
    CHECK_EQ(ctr_gsp_to_phys(word), 0x27FFFFFCu);
    CHECK_EQ(ctr_gsp_to_virt(0x27FFFFFCu), word);
    CHECK_EQ(ctr_gsp_to_phys(end), 0u);
    CHECK_EQ(ctr_gsp_to_virt(0x28000000u), 0u);
    ctr_write32(word, 0xCAFE128Cu);
    const uint32_t cmd[] = { 0x001F0082u, word, 4, 0, CTR_CUR_PROCESS };
    CHECK_EQ(request(c, gpu, cmd, 5, out), RL_OK);
    CHECK_EQ(out[0], 0x001F0040u);
    CHECK_EQ(out[1], CTR_OK);
    linear_control(c, 6, last, 0x1000u, 1, CTR_OK);
    CHECK_EQ(ctr_read32(word), 0xCAFE128Cu);
    CHECK(!ctr_mem_ok(word, 4, true));
    linear_control(c, 1, last, 0x1000u, 0, CTR_OK);
    CHECK(!ctr_mem_ok(word, 4, false));
}

/** @brief A gsp::Gpu session registered for interrupts with its shared memory mapped at SHM; its event in *ev. */
static uint32_t registered(rl_ctx *c, uint32_t *ev, uint32_t *code)
{
    uint32_t gpu = session(&ctr_srv_gsp_gpu), out[12];
    *ev = new_event(c);
    uint32_t reg[] = { 0x00130042u, 1, 0, *ev };
    if (request(c, gpu, reg, 4, out) != RL_OK)
        return 0;
    *code = out[1];
    c->r[0] = out[4];
    c->r[1] = SHM;
    c->r[2] = CTR_PERM_R | CTR_PERM_W;
    c->r[3] = CTR_PERM_DONTCARE;
    svc(c, 0x1F);
    return c->r[0] == CTR_OK ? gpu : 0;
}

static uint8_t shm8(uint32_t off)
{
    uint8_t b = 0;
    ctr_read(SHM + off, &b, 1);
    return b;
}

static bool event_set(rl_ctx *c, uint32_t ev)
{
    ctr_event *e = ctr_handle_kind(ctr_self(c), ev, CTR_K_EVENT);
    return e && e->signaled;
}

TEST(vram_is_mapped_where_libctru_allocates_it)
{
    if (!T_FIXTURE(boot()))
        return;
    CHECK(ctr_mem_ok(CTR_VRAM, CTR_VRAM_SIZE, true));
    CHECK_EQ(ctr_gsp_to_phys(CTR_VRAM + 0x300000u), 0x18300000u);
    CHECK_EQ(ctr_gsp_to_virt(0x18300000u), CTR_VRAM + 0x300000u);
    CHECK_EQ(ctr_gsp_to_phys(CTR_LINEAR_BASE + 0x10u), CTR_FCRAM_PHYS + 0x10u);
    CHECK_EQ(ctr_gsp_to_virt(CTR_FCRAM_PHYS + 0x10u), CTR_LINEAR_BASE + 0x10u);
    CHECK_EQ(ctr_gsp_to_phys(CTR_HEAP_BASE), 0);
}

TEST(the_first_relay_queue_asks_for_hardware_init_and_gets_vblanks)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t ev, code = 0;
    CHECK(registered(c, &ev, &code) != 0);
    CHECK_EQ(code, 0x2A07u);
    ctr_lock();
    ctr_gsp_vblank();
    ctr_unlock();
    CHECK_EQ(shm8(0), 0);
    CHECK_EQ(shm8(1), 2);
    CHECK_EQ(shm8(0xC), CTR_IRQ_VBLANK0);
    CHECK_EQ(shm8(0xD), CTR_IRQ_VBLANK1);
    CHECK(event_set(c, ev));
    uint32_t again, code2 = 9;
    uint32_t gpu2 = registered(c, &again, &code2);
    CHECK_EQ(gpu2, 0);
    CHECK_EQ(code2, 0);
}

TEST(each_display_controller_masks_its_own_vblank)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t ev, code;
    CHECK(registered(c, &ev, &code) != 0);
    ctr_lock();
    ctr_gsp_reg_write(CTR_GX_REGS + 0x474u, 0x10701u);
    ctr_gsp_reg_write(CTR_GX_REGS + 0x574u, 0x10501u);
    ctr_gsp_vblank();
    ctr_unlock();
    CHECK_EQ(shm8(1), 1);
    CHECK_EQ(shm8(0xC), CTR_IRQ_VBLANK1);
    ctr_lock();
    ctr_gsp_reg_write(CTR_GX_REGS + 0x474u, 0x10501u);
    ctr_gsp_reg_write(CTR_GX_REGS + 0x574u, 0x10500u);
    ctr_gsp_vblank();
    ctr_unlock();
    CHECK_EQ(shm8(1), 2);
    CHECK_EQ(shm8(0xD), CTR_IRQ_VBLANK0);
}

TEST(a_full_relay_queue_sets_its_error_flag)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t ev, code;
    CHECK(registered(c, &ev, &code) != 0);
    ctr_lock();
    for (int i = 0; i < 30; i++)
        ctr_gsp_vblank();
    ctr_unlock();
    CHECK_EQ(shm8(1), 0x34);
    CHECK_EQ(shm8(2), 1);
}

TEST(pdc_total_registers_start_at_the_libctru_display_cadence)
{
    if (!T_FIXTURE(boot()))
        return;
    for (uint32_t base = 0x400u; base <= 0x500u; base += 0x100u) {
        CHECK_EQ(ctr_gsp_reg_read(CTR_GX_REGS + base), 450);
        CHECK_EQ(ctr_gsp_reg_read(CTR_GX_REGS + base + 0x24u), 413);
    }
}

TEST(pdc_vertical_totals_schedule_each_interrupt_at_its_own_deadline)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t ev, code;
    CHECK(registered(caller(), &ev, &code) != 0);
    bool top[3];
    uint64_t ticks[3];
    ctr_lock();
    ctr_gsp_reg_write(CTR_GX_REGS + 0x424u, 494);
    for (uint32_t i = 0; i < 3; i++) {
        ticks[i] = ctr_gsp_next_vblank(&top[i]);
        ctr_gsp_vblank();
    }
    ctr_unlock();
    CHECK_EQ(ticks[0], 4481136);
    CHECK_EQ(ticks[1], 876744);
    CHECK_EQ(ticks[2], 3604392);
    CHECK(!top[0] && top[1] && !top[2]);
    CHECK_EQ(shm8(1), 3);
    CHECK_EQ(shm8(0xC), CTR_IRQ_VBLANK1);
    CHECK_EQ(shm8(0xD), CTR_IRQ_VBLANK0);
    CHECK_EQ(shm8(0xE), CTR_IRQ_VBLANK1);
}

TEST(pdc_samples_both_totals_at_the_boundary_before_next_pacing)
{
    if (!T_FIXTURE(boot()))
        return;
    bool top;
    ctr_lock();
    ctr_gsp_reg_write(CTR_GX_REGS + 0x400u, 9);
    ctr_gsp_reg_write(CTR_GX_REGS + 0x424u, 99);
    CHECK_EQ(ctr_gsp_next_vblank(&top), 24000);
    CHECK(top);
    ctr_gsp_reg_write(CTR_GX_REGS + 0x400u, 10);
    ctr_gsp_reg_write(CTR_GX_REGS + 0x424u, 6);
    ctr_gsp_vblank();
    ctr_gsp_reg_write(CTR_GX_REGS + 0x400u, 12);
    ctr_gsp_reg_write(CTR_GX_REGS + 0x424u, 16);
    CHECK_EQ(ctr_gsp_next_vblank(&top), 1848);
    CHECK(top);
    ctr_gsp_vblank();
    CHECK_EQ(ctr_gsp_next_vblank(&top), 5304);
    CHECK(top);
    ctr_unlock();
}

TEST(pdc_vblank_status_is_write_one_to_clear_per_screen)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t top = CTR_GX_REGS + 0x478u, bottom = CTR_GX_REGS + 0x578u;
    ctr_lock();
    ctr_gsp_reg_write(top, 1u << 17);
    uint32_t before = ctr_gsp_reg_read(top);
    ctr_gsp_vblank();
    ctr_gsp_reg_write(top, 1u);
    uint32_t pending = ctr_gsp_reg_read(top);
    ctr_gsp_reg_write(top, 1u << 17 | 1u);
    uint32_t after = ctr_gsp_reg_read(top), other = ctr_gsp_reg_read(bottom);
    ctr_unlock();
    CHECK_EQ(before & (1u << 17), 0);
    CHECK_EQ(pending & 0x20001u, 0x20001u);
    CHECK_EQ(after & 0x20001u, 1);
    CHECK_EQ(other & (1u << 17), 1u << 17);
}

TEST(hw_registers_write_and_read_back_through_static_buffers)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t gpu = session(&ctr_srv_gsp_gpu), out[12];
    ctr_write32(BUF, 0x18300000u);
    ctr_write32(BUF + 4u, 0x00080341u);
    uint32_t w[] = { 0x00010082u, 0x400468u, 8, 8u << 14 | 2u, BUF };
    CHECK_EQ(request(c, gpu, w, 5, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    ctr_write32(BUF + 0x10u, 0x0000FFFFu);
    ctr_write32(BUF + 0x14u, 0x0000FF00u);
    uint32_t m[] = { 0x00020084u, 0x40046Cu, 4, 4u << 14 | 2u, BUF + 0x10u, 4u << 14 | 1u << 10 | 2u, BUF + 0x14u };
    CHECK_EQ(request(c, gpu, m, 7, out), RL_OK);
    CHECK_EQ(ctr_gsp_reg_read(0x40046Cu), 0x0008FF41u);
    ctr_thread *t = ctr_self(c);
    ctr_write32(t->tls + 0x180u, 8u << 14 | 2u);
    ctr_write32(t->tls + 0x184u, BUF + 0x20u);
    uint32_t r[] = { 0x00040080u, 0x400468u, 8 };
    CHECK_EQ(request(c, gpu, r, 3, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(ctr_read32(BUF + 0x20u), 0x18300000u);
    CHECK_EQ(ctr_read32(BUF + 0x24u), 0x0008FF41u);
}

TEST(display_transfer_scales_the_register_dimensions_before_checking_the_output_span)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t ev, code;
    CHECK(registered(caller(), &ev, &code) != 0);
    uint32_t in = linear(0x4000), out = in + 0x3000u;
    for (uint32_t y = 0; y < 32; y++)
        for (uint32_t x = 0; x < 64; x++)
            ctr_write32(in + 4u * ctr_tile_index(x, y, 64), (x & ~1u) << 24 | (y & ~1u) << 16 | 0xFFu);
    ctr_write32(out + 2048u, 0xAABBCCDDu);
    ctr_lock();
    ctr_gsp_reg_write(0x400C00u, ctr_gsp_to_phys(in) >> 3);
    ctr_gsp_reg_write(0x400C04u, ctr_gsp_to_phys(out) >> 3);
    ctr_gsp_reg_write(0x400C08u, 32u << 16 | 64u);
    ctr_gsp_reg_write(0x400C0Cu, 32u << 16 | 64u);
    ctr_gsp_reg_write(0x400C10u, CTR_XF_SCALE_XY << 24 | CTR_XF_FLIP_V);
    ctr_gsp_reg_write(0x400C18u, 1);
    ctr_unlock();
    CHECK_EQ(ctr_read32(out), 0x001E00FFu);
    CHECK_EQ(ctr_read32(out + 2044u), 0x3E0000FFu);
    CHECK_EQ(ctr_read32(out + 2048u), 0xAABBCCDDu);
    CHECK_EQ(ctr_gsp_reg_read(0x400C18u), 0x100u);
    CHECK_EQ(shm8(0xC), CTR_IRQ_PPF);
}

TEST(psc1_fills_the_last_vram_bytes_with_the_alternate_24_bit_code)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t ev, code;
    CHECK(registered(caller(), &ev, &code) != 0);
    uint32_t last = CTR_VRAM + CTR_VRAM_SIZE - 24u, pa = ctr_gsp_to_phys(last);
    ctr_lock();
    ctr_gsp_reg_write(CTR_GX_REGS + 0x20u, pa >> 3);
    ctr_gsp_reg_write(CTR_GX_REGS + 0x24u, (pa + 24u) >> 3);
    ctr_gsp_reg_write(CTR_GX_REGS + 0x28u, 0xFFAABBCCu);
    ctr_gsp_reg_write(CTR_GX_REGS + 0x2Cu, 3u << 8 | 1u);
    ctr_unlock();
    CHECK_EQ(ctr_read32(last), 0xCCAABBCCu);
    CHECK_EQ(ctr_read32(last + 20u), 0xAABBCCAAu);
    CHECK_EQ(ctr_gsp_reg_read(CTR_GX_REGS + 0x2Cu), 0x302u);
    CHECK_EQ(shm8(0xC), CTR_IRQ_PSC1);
}

TEST(a_memory_fill_runs_from_its_registers)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t ev, code;
    CHECK(registered(c, &ev, &code) != 0);
    uint32_t a = linear(0x1000);
    uint32_t pa = ctr_gsp_to_phys(a);
    ctr_lock();
    ctr_gsp_reg_write(CTR_GX_REGS + 0x10u, pa >> 3);
    ctr_gsp_reg_write(CTR_GX_REGS + 0x14u, (pa + 0x100u) >> 3);
    ctr_gsp_reg_write(CTR_GX_REGS + 0x18u, 0xAABBCCDDu);
    ctr_gsp_reg_write(CTR_GX_REGS + 0x1Cu, 2u << 8 | 1u);
    ctr_unlock();
    CHECK_EQ(ctr_read32(a), 0xAABBCCDDu);
    CHECK_EQ(ctr_read32(a + 0xFCu), 0xAABBCCDDu);
    CHECK_EQ(ctr_read32(a + 0x100u), 0);
    CHECK_EQ(ctr_gsp_reg_read(CTR_GX_REGS + 0x1Cu) & 3u, 2u);
    CHECK_EQ(shm8(1), 1);
    CHECK_EQ(shm8(0xC), CTR_IRQ_PSC0);
}

/** @brief Queues the 8 words cmd in thread 0's GX command queue (as gspSubmitGxCommand does). */
static void submit(const uint32_t cmd[8])
{
    uint32_t hdr = ctr_read32(SHM + 0x800u);
    uint32_t idx = hdr & 0xFFu, total = hdr >> 8 & 0xFFu;
    uint32_t slot = (idx + total) % 15u;
    for (uint32_t i = 0; i < 8; i++)
        ctr_write32(SHM + 0x800u + 0x20u * (1u + slot) + 4u * i, cmd[i]);
    ctr_write32(SHM + 0x800u, (hdr & 0xFFFF00FFu) | (total + 1u) << 8);
}

static void unrendered_list_completion(bool gx)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t ev, code;
    uint32_t gpu = registered(c, &ev, &code);
    CHECK(gpu != 0);
    ctr_gsp_reg_write(CTR_GX_REGS + 0x1084u, 0x5Au);
    ctr_gsp_reg_write(CTR_GX_REGS + 0x10C0u, 0xFFFFFFEFu);
    CHECK(!event_set(c, ev));
    if (gx) {
        const uint32_t list[8] = { 0x01000101u, CTR_VRAM, 16u, 1u };
        const uint32_t trig[] = { 0x000C0000u };
        uint32_t out[12];
        submit(list);
        CHECK_EQ(request(c, gpu, trig, 1, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
    } else {
        ctr_gsp_reg_write(CTR_GX_REGS + 0x18E0u, 2u);
        ctr_gsp_reg_write(CTR_GX_REGS + 0x18E8u, CTR_VRAM_PHYS >> 3);
        ctr_gsp_reg_write(CTR_GX_REGS + 0x18F0u, 1u);
    }
    CHECK_EQ(ctr_gsp_cmdlists(NULL), 1u);
    CHECK(event_set(c, ev));
    CHECK_EQ(shm8(1), 1u);
    CHECK_EQ(shm8(0xC), CTR_IRQ_P3D);
    CHECK_EQ(ctr_gsp_reg_read(CTR_GX_REGS + 0x1044u), 0u);
}

TEST(unrendered_list_completes_with_extended_irq_mask_through_mmio) { unrendered_list_completion(false); }
TEST(unrendered_list_completes_with_extended_irq_mask_through_gx) { unrendered_list_completion(true); }

TEST(a_dual_gx_fill_signals_only_psc0_after_filling_both_buffers)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t ev, code, out[12], trig[] = { 0x000C0000u };
    uint32_t gpu = registered(c, &ev, &code);
    uint32_t fill[8] = { 0x01000102u, CTR_VRAM, 0x1122u, CTR_VRAM + 8u, CTR_VRAM + 8u, 0x55667788u,
                         CTR_VRAM + 16u, 0x02010001u };
    submit(fill);
    CHECK_EQ(request(c, gpu, trig, 1, out), RL_OK);
    CHECK_EQ(ctr_read32(CTR_VRAM), 0x11221122u);
    CHECK_EQ(ctr_read32(CTR_VRAM + 12u), 0x55667788u);
    CHECK_EQ(shm8(1), 1);
    CHECK_EQ(shm8(0xC), CTR_IRQ_PSC0);
    fill[1] = 0;
    submit(fill);
    CHECK_EQ(request(c, gpu, trig, 1, out), RL_OK);
    CHECK_EQ(shm8(1), 2);
    CHECK_EQ(shm8(0xD), CTR_IRQ_PSC1);
}

TEST(the_gx_queue_runs_a_fill_and_a_display_transfer)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t ev, code;
    uint32_t gpu = registered(c, &ev, &code);
    CHECK(gpu != 0);
    uint32_t src = linear(0x1000), dst = CTR_VRAM;
    uint32_t fill[8] = { 0x01000102u, src, 0x11223344u, src + 16u * 16u * 4u, 0, 0, 0, 2u << 8 | 1u };
    submit(fill);
    uint32_t xfer[8] = { 0x01000103u, src, dst, 16u << 16 | 16u, 16u << 16 | 16u, CTR_PX_RGB8 << 12, 0, 0 };
    submit(xfer);
    uint32_t out[12], trig[] = { 0x000C0000u };
    CHECK_EQ(request(c, gpu, trig, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(shm8(0x800), 2);
    CHECK_EQ(shm8(0x801), 0);
    uint8_t px[3];
    CHECK(ctr_read(dst + 3u * 17u, px, 3));
    CHECK_EQ(px[0], 0x33);
    CHECK_EQ(px[1], 0x22);
    CHECK_EQ(px[2], 0x11);
    CHECK_EQ(shm8(1), 2);
    CHECK_EQ(shm8(0xC), CTR_IRQ_PSC0);
    CHECK_EQ(shm8(0xD), CTR_IRQ_PPF);
}

TEST(the_gx_queue_runs_a_texture_copy_and_a_dma)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t ev, code;
    uint32_t gpu = registered(c, &ev, &code);
    uint32_t src = linear(0x1000), dst = src + 0x800u;
    for (uint32_t i = 0; i < 64; i++)
        ctr_write32(src + 4u * i, i);
    uint32_t copy[8] = { 0x01000104u, src, dst, 32, 1u << 16 | 1u, 0, CTR_XF_RAW_COPY, 0 };
    submit(copy);
    uint32_t dma[8] = { 0x01000100u, src, dst + 0x100u, 8, 0, 0, 0, 0 };
    submit(dma);
    uint32_t out[12], trig[] = { 0x000C0000u };
    CHECK_EQ(request(c, gpu, trig, 1, out), RL_OK);
    CHECK_EQ(ctr_read32(dst), 0);
    CHECK_EQ(ctr_read32(dst + 16u), 8);
    CHECK_EQ(ctr_read32(dst + 0x104u), 1);
    CHECK_EQ(shm8(0xC), CTR_IRQ_PPF);
    CHECK_EQ(shm8(0xD), CTR_IRQ_DMA);
}

static ctr_gsp_cmdlist g_seen;
static int g_seen_count;

static void on_list(const ctr_gsp_cmdlist *l, void *user)
{
    (void)user;
    g_seen = *l;
    g_seen_count++;
}

static void retired_gsp_probe(rl_ctx *c)
{
    uint32_t ev = 0, registration = 0, out[12];
    uint32_t gpu = registered(c, &ev, &registration);
    CHECK(gpu && ev);
    CHECK_EQ(registration, 0x2A07u);
    CHECK(!event_set(c, ev));
    uint32_t src = linear(0x1000), dst = src + 0x800u;
    CHECK(src != 0);
    const uint32_t payload[] = { 0x1EA5B473u, 0xA8B54711u, 0u, 0u };
    const uint32_t guard[] = { 0xFACECDBAu, 0x22446688u, 0x91A3557Du, 0xC0FFEE17u };
    CHECK(ctr_write(src, payload, sizeof payload));
    CHECK(ctr_write(dst, guard, sizeof guard));
    const uint32_t pending_list[8] = { 0x01000101u, src, sizeof payload, 1u };
    const uint32_t pending_dma[8] = { 0x01000100u, src, dst, 8u };
    submit(pending_list);
    submit(pending_dma);
    uint8_t before[0x1000], after[sizeof before];
    CHECK(ctr_read(SHM, before, sizeof before));

    g_seen_count = 0;
    ctr_gsp_set_cmdlist_hook(on_list, NULL);
    const uint32_t list[] = { 0x00060082u, src, sizeof payload, (sizeof payload << 14u) | 2u, src };
    const uint32_t dma[] = { 0x000700C2u, src, dst, 8u, 0u, CTR_CUR_PROCESS };
    bool is_dma = ctr_read32(BUF) != 0;
    CHECK_EQ(request(c, gpu, is_dma ? dma : list, is_dma ? 6u : 5u, out), RL_OK);
    CHECK_EQ(out[0], is_dma ? 0x00070040u : 0x00060040u);
    CHECK_EQ(out[1], 0u);
    uint32_t ram[4];
    CHECK(ctr_read(src, ram, sizeof ram));
    CHECK_EQ(memcmp(ram, payload, sizeof ram), 0);
    CHECK(ctr_read(dst, ram, sizeof ram));
    CHECK_EQ(memcmp(ram, guard, sizeof ram), 0);
    CHECK(ctr_read(SHM, after, sizeof after));
    CHECK_EQ(memcmp(before, after, sizeof before), 0);
    CHECK_EQ(g_seen_count, 0);
    CHECK_EQ(ctr_gsp_cmdlists(NULL), 0u);
    CHECK(!event_set(c, ev));

    const uint32_t trigger[] = { 0x000C0000u };
    CHECK_EQ(request(c, gpu, trigger, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(g_seen_count, 1);
    CHECK_EQ(ctr_gsp_cmdlists(NULL), 1u);
    CHECK(event_set(c, ev));
    CHECK_EQ(shm8(0xC), CTR_IRQ_P3D);
    CHECK_EQ(shm8(0xD), CTR_IRQ_DMA);
    CHECK(ctr_read(dst, ram, sizeof ram));
    CHECK_EQ(ram[0], payload[0]);
    CHECK_EQ(ram[1], payload[1]);
    CHECK_EQ(ram[2], guard[2]);
    CHECK_EQ(ram[3], guard[3]);
    ctr_write32(BUF + 4u, 0x47535052u);
}

static uint64_t entry_retired_gsp(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    retired_gsp_probe(c);
    ctr_gsp_set_cmdlist_hook(NULL, NULL);
    return ctr_p.exiting ? RL_PENDING : (uint64_t)svc(c, 0x03);
}

static void run_retired_gsp(uint32_t mode)
{
    static const rl_fn_entry fn = { TEXT, 4, RL_FN_MAY_UNWIND, entry_retired_gsp };
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fns = &fn, .fn_count = 1,
        .name = "3ds-gsp-retired",
    };
    const rl_unit *const units[] = { &unit };
    if (!T_FIXTURE(boot()))
        return;
    CHECK_EQ(rl_units_register(units, 1), 0);
    ctr_write32(BUF, mode);
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT, 0x30, &code), 0);
    CHECK_EQ(code, 0u);
    CHECK_EQ(ctr_read32(BUF + 4u), 0x47535052u);
}

TEST(gsp_retired_command_list) { run_retired_gsp(0); }
TEST(gsp_retired_dma) { run_retired_gsp(1); }

TEST(a_command_list_goes_to_the_hook_and_signals_p3d)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t ev, code;
    uint32_t gpu = registered(c, &ev, &code);
    g_seen_count = 0;
    ctr_gsp_set_cmdlist_hook(on_list, NULL);
    uint32_t list = linear(0x1000);
    uint32_t cmd[8] = { 0x01000101u, list, 0x200, 1, 0, 0, 0, 0 };
    submit(cmd);
    uint32_t out[12], trig[] = { 0x000C0000u };
    CHECK_EQ(request(c, gpu, trig, 1, out), RL_OK);
    CHECK_EQ(g_seen_count, 1);
    CHECK_EQ(g_seen.addr, list);
    CHECK_EQ(g_seen.size, 0x200);
    CHECK_EQ(g_seen.flags, 1);
    ctr_gsp_cmdlist last;
    CHECK_EQ(ctr_gsp_cmdlists(&last), 1);
    CHECK_EQ(shm8(0xC), CTR_IRQ_P3D);
    ctr_gsp_set_cmdlist_hook(NULL, NULL);
}

/** @brief A BGR8 top framebuffer at fb with screen pixel (x, y) red and the rest blue. */
static void top_pattern(uint32_t fb, uint32_t x, uint32_t y)
{
    static uint8_t img[CTR_TOP_W * CTR_SCREEN_H * 3];
    for (uint32_t i = 0; i < sizeof img; i += 3) {
        img[i] = 0xFF;
        img[i + 1] = 0;
        img[i + 2] = 0;
    }
    uint8_t *p = img + 3u * (x * CTR_SCREEN_H + (CTR_SCREEN_H - 1u - y));
    p[0] = 0;
    p[2] = 0xFF;
    ctr_write(fb, img, sizeof img);
}

TEST(pdc_colour_tables_increment_wrap_and_transform_each_channel)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t gpu = session(&ctr_srv_gsp_gpu), out[12];
    uint32_t fb = linear(0x47000);
    top_pattern(fb, 0, 0);
    uint32_t swap[] = { 0x00050200u, 0, 0, fb, fb, 720, CTR_PX_RGB8 | 1u << 6, 0, 0 };
    CHECK_EQ(request(c, gpu, swap, 9, out), RL_OK);
    ctr_write32(BUF, 0xFF112233u);
    ctr_write32(BUF + 4u, 0x00445566u);
    ctr_gsp_reg_write(0x400480u, 0x1FFu);
    uint32_t repeat[] = { 0x00030082u, 0x400484u, 8, 8u << 14 | 2u, BUF };
    CHECK_EQ(request(c, gpu, repeat, 5, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    ctr_gsp_reg_write(0x400480u, 255);
    ctr_gsp_reg_write(0x400580u, 255);
    CHECK_EQ(ctr_gsp_reg_read(0x400484u), 0x112233u);
    CHECK_EQ(ctr_gsp_reg_read(0x400584u), 0xFFFFFFu);
    CHECK_EQ(ctr_gsp_reg_read(0x400484u), 0x445566u);
    CHECK_EQ(ctr_gsp_reg_read(0x400584u), 0);
    static uint8_t rgb[CTR_TOP_WIDE_W * CTR_SCREEN_H * 3];
    CHECK(ctr_lcd_frame(0, CTR_EYE_LEFT, rgb, NULL));
    CHECK_EQ(rgb[0], 0x33);
    CHECK_EQ(rgb[1], 0x55);
    CHECK_EQ(rgb[2], 0x44);
    CHECK_EQ(rgb[3], 0x66);
    CHECK_EQ(rgb[4], 0x55);
    CHECK_EQ(rgb[5], 0x11);
}

TEST(set_buffer_swap_points_the_top_screen_at_a_framebuffer)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t gpu = session(&ctr_srv_gsp_gpu), out[12];
    uint32_t fb = linear(0x47000);
    top_pattern(fb, 10, 20);
    uint32_t swap[] = { 0x00050200u, 0, 1, fb, fb, 240u * 3u, CTR_PX_RGB8 | 1u << 6, 1, 0 };
    CHECK_EQ(request(c, gpu, swap, 9, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    ctr_gsp_screen s;
    ctr_gsp_screen_get(0, &s);
    CHECK_EQ(s.left, ctr_gsp_to_phys(fb));
    CHECK_EQ(s.format, CTR_PX_RGB8);
    CHECK_EQ(s.stride, 720);
    static uint8_t rgb[CTR_TOP_WIDE_W * CTR_SCREEN_H * 3];
    uint32_t w = 0;
    CHECK(ctr_lcd_frame(0, CTR_EYE_LEFT, rgb, &w));
    CHECK_EQ(w, CTR_TOP_W);
    CHECK(!s.wide);
    const uint8_t *p = rgb + 3u * (20u * CTR_TOP_W + 10u);
    CHECK_EQ(p[0], 0xFF);
    CHECK_EQ(p[2], 0);
    CHECK_EQ(rgb[2], 0xFF);
    uint32_t black[] = { 0x000B0040u, 1 };
    CHECK_EQ(request(c, gpu, black, 2, out), RL_OK);
    CHECK(!ctr_lcd_frame(0, CTR_EYE_LEFT, rgb, NULL));
    CHECK_EQ(rgb[2], 0);
}

TEST(gsp_lcd_fill_overrides_each_panel_independently)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t gpu = session(&ctr_srv_gsp_gpu), out[12];
    uint32_t fb = linear(0x47000);
    top_pattern(fb, 0, 0);
    uint32_t swap[] = { 0x00050200u, 0, 0, fb, fb, 720, CTR_PX_RGB8 | 1u << 6, 0, 0 };
    CHECK_EQ(request(c, gpu, swap, 9, out), RL_OK);
    static uint8_t rgb[CTR_TOP_WIDE_W * CTR_SCREEN_H * 3];
    ctr_thread *t = ctr_self(c);
    ctr_write32(t->tls + 0x180u, 4u << 14 | 2u);
    ctr_write32(t->tls + 0x184u, BUF + 4);
    uint32_t w[] = { 0x00010082u, 0x202204, 4, 4u << 14 | 2u, BUF };
    ctr_write32(BUF, 0x01563412);
    CHECK_EQ(request(c, gpu, w, 5, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t r[] = { 0x00040080u, 0x202204, 4 };
    CHECK_EQ(request(c, gpu, r, 3, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(ctr_read32(BUF + 4), 0x01563412);
    w[1] = 0x202a04;
    ctr_write32(BUF, 0x01030201);
    CHECK_EQ(request(c, gpu, w, 5, out), RL_OK);
    CHECK(ctr_lcd_frame(1, CTR_EYE_LEFT, rgb, NULL));
    CHECK_EQ(rgb[0], 1);
    CHECK_EQ(rgb[CTR_BOTTOM_W * CTR_SCREEN_H * 3 - 1], 3);
    CHECK(ctr_lcd_frame(0, CTR_EYE_LEFT, rgb, NULL));
    CHECK_EQ(rgb[0], 0x12);
    CHECK_EQ(rgb[1], 0x34);
    CHECK_EQ(rgb[2], 0x56);
    w[1] = 0x202204;
    ctr_write32(BUF, 0x00563412);
    CHECK_EQ(request(c, gpu, w, 5, out), RL_OK);
    CHECK(ctr_lcd_frame(0, CTR_EYE_LEFT, rgb, NULL));
    CHECK_EQ(rgb[0], 255);
}

TEST(forcing_backlights_on_does_not_override_display_disable_or_force_black)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t gpu = session(&ctr_srv_gsp_gpu), lcd = session(&ctr_srv_gsp_lcd), out[12];
    uint32_t fb = linear(0x47000);
    top_pattern(fb, 0, 0);
    uint32_t swap[] = { 0x00050200u, 0, 0, fb, fb, 720, CTR_PX_RGB8 | 1u << 6, 0, 0 };
    CHECK_EQ(request(c, gpu, swap, 9, out), RL_OK);
    uint32_t off[] = { 0x00120040u, 1 };
    CHECK_EQ(request(c, lcd, off, 2, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    static uint8_t rgb[CTR_TOP_WIDE_W * CTR_SCREEN_H * 3];
    CHECK(!ctr_lcd_frame(0, CTR_EYE_LEFT, rgb, NULL));
    ctr_gsp_reg_write(0x4000C0u, 0x20000000u);
    CHECK(ctr_lcd_frame(0, CTR_EYE_LEFT, rgb, NULL));
    CHECK_EQ(rgb[0], 255);
    ctr_gsp_reg_write(0x400474u, 0x10500u);
    CHECK(!ctr_lcd_frame(0, CTR_EYE_LEFT, rgb, NULL));
    CHECK_EQ(rgb[0], 0);
    ctr_gsp_reg_write(0x400474u, 0x10701u);
    CHECK(ctr_lcd_frame(0, CTR_EYE_LEFT, rgb, NULL));
    ctr_lcd_force_black(true);
    CHECK(!ctr_lcd_frame(0, CTR_EYE_LEFT, rgb, NULL));
    ctr_lcd_force_black(false);
    ctr_gsp_reg_write(0x4000C0u, 0);
    CHECK(!ctr_lcd_frame(0, CTR_EYE_LEFT, rgb, NULL));
}

TEST(a_wide_top_framebuffer_is_read_at_800_columns)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t gpu = session(&ctr_srv_gsp_gpu), out[12];
    static uint8_t img[CTR_TOP_WIDE_W * CTR_SCREEN_H * 2];
    for (uint32_t x = 0; x < CTR_TOP_WIDE_W; x++)
        for (uint32_t y = 0; y < CTR_SCREEN_H; y++) {
            uint16_t v = x == 799u && y == 5u ? 0x001Fu : x >= 400u ? 0x07E0u : 0xF800u;
            uint8_t *p = img + 2u * (x * CTR_SCREEN_H + (CTR_SCREEN_H - 1u - y));
            p[0] = (uint8_t)v;
            p[1] = (uint8_t)(v >> 8);
        }
    uint32_t fb = linear(0x5E000);
    ctr_write(fb, img, sizeof img);
    uint32_t swap[] = { 0x00050200u, 0, 0, fb, fb, 240u * 2u, CTR_PX_RGB565 | 1u << 8, 0, 0 };
    CHECK_EQ(request(c, gpu, swap, 9, out), RL_OK);
    ctr_gsp_screen s;
    ctr_gsp_screen_get(0, &s);
    CHECK(s.wide);
    CHECK(!s.stereo);
    static uint8_t rgb[CTR_TOP_WIDE_W * CTR_SCREEN_H * 3];
    uint32_t w = 0;
    CHECK(ctr_lcd_frame(0, CTR_EYE_LEFT, rgb, &w));
    CHECK_EQ(w, CTR_TOP_WIDE_W);
    const uint8_t *left = rgb + 3u * (100u * CTR_TOP_WIDE_W + 10u);
    const uint8_t *right = rgb + 3u * (100u * CTR_TOP_WIDE_W + 600u);
    const uint8_t *corner = rgb + 3u * (5u * CTR_TOP_WIDE_W + 799u);
    CHECK_EQ(left[0], 0xFF);
    CHECK_EQ(right[1], 0xFF);
    CHECK_EQ(right[0], 0);
    CHECK_EQ(corner[2], 0xFF);
    CHECK_EQ(corner[1], 0);
    uint32_t small = linear(0x2F000);
    uint32_t narrow[] = { 0x00050200u, 0, 0, small, small, 240u * 2u, CTR_PX_RGB565, 0, 0 };
    CHECK_EQ(request(c, gpu, narrow, 9, out), RL_OK);
    ctr_lcd_frame(0, CTR_EYE_LEFT, rgb, &w);
    CHECK_EQ(w, CTR_TOP_W);
    uint32_t two_d[] = { 0x00050200u, 0, 1, fb, fb, 240u * 2u, CTR_PX_RGB565 | 1u << 6, 0, 0 };
    CHECK_EQ(request(c, gpu, two_d, 9, out), RL_OK);
    ctr_gsp_screen_get(0, &s);
    CHECK(!s.wide);
    CHECK(ctr_lcd_frame(0, CTR_EYE_LEFT, rgb, &w));
    CHECK_EQ(w, CTR_TOP_W);
    uint32_t bottom[] = { 0x00050200u, 1, 0, fb, fb, 240u * 2u, CTR_PX_RGB565, 0, 0 };
    CHECK_EQ(request(c, gpu, bottom, 9, out), RL_OK);
    ctr_gsp_screen_get(1, &s);
    CHECK(!s.wide);
}

TEST(the_shared_framebuffer_info_takes_effect_at_vblank)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t ev, code;
    CHECK(registered(c, &ev, &code) != 0);
    uint32_t left = linear(0x26000), right = linear(0x26000);
    uint32_t info = SHM + 0x200u + 0x40u;
    uint32_t words[7] = { 0, left, right, 240u * 2u, CTR_PX_RGB565, 0, 0 };
    for (uint32_t i = 0; i < 7; i++)
        ctr_write32(info + 4u + 0x1Cu + 4u * i, words[i]);
    ctr_write32(info, 1u | 1u << 8);
    ctr_lock();
    ctr_gsp_vblank();
    ctr_unlock();
    CHECK_EQ(ctr_read32(info) >> 8 & 0xFFu, 0);
    ctr_gsp_screen s;
    ctr_gsp_screen_get(1, &s);
    CHECK_EQ(s.left, ctr_gsp_to_phys(left));
    CHECK_EQ(s.format, CTR_PX_RGB565);
    CHECK_EQ(s.stride, 480);
}

TEST(the_top_screen_in_stereo_keeps_both_eyes)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t gpu = session(&ctr_srv_gsp_gpu), out[12];
    uint32_t left = linear(0x47000), right = linear(0x47000);
    top_pattern(left, 0, 0);
    top_pattern(right, 1, 0);
    uint32_t swap[] = { 0x00050200u, 0, 0, left, right, 240u * 3u, CTR_PX_RGB8 | 1u << 5, 0, 0 };
    CHECK_EQ(request(c, gpu, swap, 9, out), RL_OK);
    ctr_gsp_screen s;
    ctr_gsp_screen_get(0, &s);
    CHECK(s.stereo);
    CHECK_EQ(s.right, ctr_gsp_to_phys(right));
    static uint8_t rgb[CTR_TOP_WIDE_W * CTR_SCREEN_H * 3];
    CHECK(ctr_lcd_frame(0, CTR_EYE_LEFT, rgb, NULL));
    CHECK_EQ(rgb[0], 0xFF);
    CHECK_EQ(rgb[3], 0);
    CHECK(ctr_lcd_frame(0, CTR_EYE_RIGHT, rgb, NULL));
    CHECK_EQ(rgb[0], 0);
    CHECK_EQ(rgb[3], 0xFF);
}

TEST(gsp_lcd_keeps_brightness_and_backlights)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t lcd = session(&ctr_srv_gsp_lcd), out[12];
    uint32_t set[] = { 0x000B0080u, 1, 3 };
    CHECK_EQ(request(c, lcd, set, 3, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t get[] = { 0x00150040u, 1 };
    CHECK_EQ(request(c, lcd, get, 2, out), RL_OK);
    CHECK_EQ(out[0], 0x00150080u);
    CHECK_EQ(out[2], 3);
    uint32_t gpu = session(&ctr_srv_gsp_gpu);
    uint32_t fb = linear(0x26000);
    uint32_t swap[] = { 0x00050200u, 1, 0, fb, fb, 240u * 2u, CTR_PX_RGB565, 0, 0 };
    CHECK_EQ(request(c, gpu, swap, 9, out), RL_OK);
    static uint8_t rgb[CTR_BOTTOM_W * CTR_SCREEN_H * 3];
    CHECK(ctr_lcd_frame(1, CTR_EYE_LEFT, rgb, NULL));
    uint32_t off[] = { 0x00120040u, 2 };
    CHECK_EQ(request(c, lcd, off, 2, out), RL_OK);
    CHECK(!ctr_lcd_frame(1, CTR_EYE_LEFT, rgb, NULL));
    uint32_t on[] = { 0x000F0000u };
    CHECK_EQ(request(c, lcd, on, 1, out), RL_OK);
    CHECK(ctr_lcd_frame(1, CTR_EYE_LEFT, rgb, NULL));
}

static void check_lcd_brightness_limits(uint32_t header, uint32_t low, uint32_t high, uint32_t screen)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t lcd = session(&ctr_srv_gsp_lcd), out[12];
    uint32_t get[] = { 0x00150040u, screen };
    const uint32_t values[][2] = {{ low - 1, low }, { low, low }, { low + 1, low + 1 },
                                  { high - 1, high - 1 }, { high, high }, { high + 1, high },
                                  { UINT32_MAX, high }};
    for (size_t i = 0; i < sizeof values / sizeof values[0]; ++i) {
        uint32_t set[] = { header, screen, values[i][0] };
        CHECK_EQ(request(c, lcd, set, 3, out), RL_OK);
        CHECK_EQ(out[0], (header & 0xffff0000u) | 0x40u);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(request(c, lcd, get, 2, out), RL_OK);
        CHECK_EQ(out[0], 0x00150080u);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], values[i][1]);
    }
}

TEST(gsp_lcd_clamps_raw_brightness_requests)
{
    check_lcd_brightness_limits(0x000A0080u, 0x10u, 0xACu, 1);
}

TEST(gsp_lcd_clamps_level_brightness_requests)
{
    check_lcd_brightness_limits(0x000B0080u, 1, 5, 2);
}

TEST(rights_and_capture_info_answer)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t gpu = session(&ctr_srv_gsp_gpu), out[12];
    uint32_t acq[] = { 0x00160042u, 0, 0, CTR_CUR_PROCESS };
    CHECK_EQ(request(c, gpu, acq, 4, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t fb = linear(0x47000);
    uint32_t swap[] = { 0x00050200u, 0, 0, fb, fb, 240u * 3u, CTR_PX_RGB8, 0, 0 };
    CHECK_EQ(request(c, gpu, swap, 9, out), RL_OK);
    uint32_t cap[] = { 0x00180000u };
    CHECK_EQ(request(c, gpu, cap, 1, out), RL_OK);
    CHECK_EQ(out[0], 0x00180240u);
    CHECK_EQ(out[2], fb);
    CHECK_EQ(out[4], CTR_PX_RGB8);
    CHECK_EQ(out[5], 720);
    static const uint32_t ids[] = { 0x00170000u, 0x00140000u };
    for (uint32_t i = 0; i < sizeof ids / sizeof ids[0]; i++) {
        uint32_t w[] = { ids[i] };
        CHECK_EQ(request(c, gpu, w, 1, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
    }
    uint32_t flush[] = { 0x00080082u, fb, 0x100, 0, CTR_CUR_PROCESS };
    CHECK_EQ(request(c, gpu, flush, 5, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
}

static void vram_rights_probe(rl_ctx *c)
{
    uint32_t mode = ctr_read32(BUF);
    uint32_t flags = mode == 2 ? 1u : 2u;
    uint32_t gpu = session(&ctr_srv_gsp_gpu), out[12];
    CHECK(gpu != 0);
    if (mode == 5u) {
        const uint32_t req[] = { 0x001B0000u };
        CHECK_EQ(request(c, gpu, req, 1, out), RL_OK);
        CHECK_EQ(out[0], 0x001B0040u);
        CHECK_EQ(out[1], 0xD8202A06u);
        return;
    }
    if (mode == 6u || mode == 7u) {
        const uint32_t req[] = { 0x001E0080u, mode == 6u ? 0x40u : 0x20u, mode == 7u ? 0x40u : 0x20u };
        CHECK_EQ(request(c, gpu, req, 3, out), RL_OK);
        CHECK_EQ(out[0], 0x001E0040u);
        CHECK_EQ(out[1], 0xE0E02BE8u);
        return;
    }
    if (mode == 3u || mode == 4u) {
        bool invalidate = mode == 4u;
        uint32_t header = invalidate ? 0x00090082u : 0x00080082u;
        uint32_t linear_page = linear(CTR_PAGE);
        CHECK(linear_page != 0);
        uint32_t addresses[] = { linear_page + 0x100u, CTR_VRAM + 0x100u, BUF, CTR_LINEAR_END - 8u };
        uint32_t results[] = { CTR_OK, invalidate ? CTR_OK : 0xE0E02BF5u, 0xE0E02BF5u, 0xE0E02BF5u };
        for (unsigned i = 0; i < 4; i++) {
            const uint32_t req[] = { header, addresses[i], 16u, 0, CTR_CUR_PROCESS };
            CHECK_EQ(request(c, gpu, req, 5, out), RL_OK);
            CHECK_EQ(out[0], (header & 0xFFFF0000u) | 0x40u);
            CHECK_EQ(out[1], results[i]);
        }
        return;
    }
    uint32_t event = new_event(c);
    CHECK(event != 0);
    const uint32_t reg[] = { 0x00130042u, flags, 0, event };
    CHECK_EQ(request(c, gpu, reg, 4, out), RL_OK);
    CHECK_EQ(out[0], 0x00130082u);
    ctr_write32(CTR_VRAM + 0x1000u, 0x173047A5u);
    const uint32_t acquire[] = { 0x00160042u, 0, 0, CTR_CUR_PROCESS };
    CHECK_EQ(request(c, gpu, acquire, 4, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    if (mode == 9u) {
        const uint32_t cmd[] = { 0x001B0000u };
        CHECK_EQ(request(c, gpu, cmd, 1, out), RL_PENDING);
        return;
    }
    for (unsigned i = 0; i < 2; i++) {
        const uint32_t cmd[] = { mode ? 0x001A0000u : 0x00190000u };
        CHECK_EQ(request(c, gpu, cmd, 1, out), RL_OK);
        CHECK_EQ(out[0], cmd[0] | 0x40u);
        CHECK_EQ(out[1], (flags & 1u) ? CTR_OK : 0xD8202A06u);
        CHECK_EQ(ctr_read32(CTR_VRAM + 0x1000u), 0x173047A5u);
    }
}

static void priority_compat_probe(rl_ctx *c)
{
    uint32_t gpu = session(&ctr_srv_gsp_gpu), out[12];
    CHECK(gpu != 0);
    const uint32_t pairs[][2] = { { 0x10, 0x11 }, { 0x3F, 0x3F }, { 0x20, 0x21 } };
    for (unsigned i = 0; i < sizeof pairs / sizeof pairs[0]; i++) {
        const uint32_t req[] = { 0x001E0080u, pairs[i][0], pairs[i][1] };
        CHECK_EQ(request(c, gpu, req, 3, out), RL_OK);
        CHECK_EQ(out[0], 0x001E0040u);
        CHECK_EQ(out[1], CTR_OK);
    }
}

static uint64_t entry_vram_rights(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    if (ctr_read32(BUF) == 10u)
        priority_compat_probe(c);
    else
        vram_rights_probe(c);
    return ctr_p.exiting ? RL_PENDING : (uint64_t)svc(c, 0x03);
}

static void run_vram_rights(uint32_t flags)
{
    static const rl_fn_entry fn = { TEXT, 4, RL_FN_MAY_UNWIND, entry_vram_rights };
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = &fn,
        .name = "3ds-gsp-vram-rights",
    };
    const rl_unit *const units[] = { &unit };
    if (!T_FIXTURE(boot()))
        return;
    CHECK_EQ(rl_units_register(units, 1), 0);
    ctr_write32(BUF, flags);
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT, 0x30, &code), 0);
    CHECK_EQ(code, (flags == 8u || flags == 9u) ? RL_EXIT_SOFTWARE : 0u);
}

TEST(gsp_vram_save_requires_registration_flag_bit_zero) { run_vram_rights(0); }
TEST(gsp_vram_restore_requires_registration_flag_bit_zero) { run_vram_rights(1); }
TEST(gsp_vram_restore_without_saved_state_leaves_memory_unchanged) { run_vram_rights(2); }
TEST(gsp_cache_range_flush_requires_linear_memory) { run_vram_rights(3); }
TEST(gsp_cache_range_invalidate_accepts_linear_memory_and_vram) { run_vram_rights(4); }
TEST(gsp_reset_gpu_core_requires_gpu_rights) { run_vram_rights(5); }
TEST(gsp_internal_priorities_reject_out_of_range_service_priority) { run_vram_rights(6); }
TEST(gsp_internal_priorities_reject_out_of_range_queue_priority) { run_vram_rights(7); }
TEST(gsp_internal_priorities_accept_the_corroborated_range) { run_vram_rights(10); }
enum {
    SNAP_LEFT = CTR_VRAM + 0x273000u,
    SNAP_RIGHT = CTR_VRAM + 0x2B9800u,
    SNAP_BOTTOM = CTR_VRAM + 0x4C7800u,
    SNAP_OTHER = CTR_VRAM + 0x380000u,
};

static void snapshot_tick(unsigned phase)
{
    ctr_gsp_screen top;
    ctr_lock();
    ctr_gsp_screen_get(0, &top);
    uint32_t expected = ctr_gsp_to_phys(phase == 1 ? ctr_read32(BUF + 4) : SNAP_LEFT);
    uint32_t copied = ctr_read32(SNAP_LEFT);
    uint64_t ticks = ctr_gsp_next_vblank(&(bool){ false });
    ctr_gsp_vblank();
    ctr_write32(BUF, phase);
    ctr_unlock();
    CHECK_EQ(top.left, expected);
    CHECK_EQ(copied, phase == 1 ? 0x11223344u : 0xA1A2A3A4u);
    CHECK(ticks != 0);
}

static uint64_t snapshot_blank(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    snapshot_tick(c->r[0]);
    return (uint64_t)svc(c, 0x09);
}

static bool snapshot_send(rl_ctx *c, uint32_t gpu, unsigned phase)
{
    c->r[0] = 0x31;
    c->r[1] = TEXT + 4u;
    c->r[2] = phase;
    c->r[3] = 0x0FF00000u;
    c->r[4] = (uint32_t)-2;
    if (svc(c, 0x08) != RL_OK || c->r[0] != CTR_OK)
        return false;
    uint32_t thread = c->r[1], out[12];
    const uint32_t cmd[] = { phase == 1 ? 0x00190000u : 0x001A0000u };
    if (request(c, gpu, cmd, 1, out) != RL_OK)
        return false;
    bool reply = out[0] == (cmd[0] | 0x40u) && out[1] == CTR_OK;
    bool latched = ctr_read32(BUF) == phase;
    c->r[0] = thread;
    return svc(c, 0x23) == RL_OK && c->r[0] == CTR_OK && reply && latched;
}

static void snapshot_roundtrip(rl_ctx *c)
{
    uint32_t gpu = session(&ctr_srv_gsp_gpu), fb = linear(0xE0000u), out[12];
    CHECK(gpu != 0 && fb != 0);
    const uint32_t reg[] = { 0x00130042u, 1, 0, new_event(c) };
    const uint32_t acquire[] = { 0x00160042u, 0, 0, CTR_CUR_PROCESS };
    const uint32_t top[] = { 0x00050200u, 0, 1, fb, fb + 0x50000u, 736, 0x21, 1, 0 };
    const uint32_t bottom[] = { 0x00050200u, 1, 0, fb + 0xA0000u, 0, 736, 1, 0, 0 };
    CHECK_EQ(request(c, gpu, reg, 4, out), RL_OK);
    CHECK_EQ(request(c, gpu, acquire, 4, out), RL_OK);
    CHECK_EQ(request(c, gpu, top, 9, out), RL_OK);
    CHECK_EQ(request(c, gpu, bottom, 9, out), RL_OK);
    ctr_write32(BUF + 4, fb);
    ctr_write32(fb, 0x11223344u);
    ctr_write32(fb + 736u, 0x55667788u);
    ctr_write32(fb + 0x50000u, 0x3241ABCDu);
    ctr_write32(fb + 0xA0000u, 0x8D3EF532u);
    ctr_write32(SNAP_LEFT, 0xA1A2A3A4u);
    ctr_write32(SNAP_OTHER, 0x99996666u);
    CHECK(snapshot_send(c, gpu, 1));
    ctr_gsp_screen scan;
    ctr_gsp_screen_get(0, &scan);
    CHECK_EQ(scan.left, ctr_gsp_to_phys(SNAP_LEFT));
    CHECK_EQ(scan.right, ctr_gsp_to_phys(SNAP_RIGHT));
    CHECK_EQ(scan.stride, 720);
    CHECK_EQ(ctr_read32(SNAP_LEFT + 720u), 0x55667788u);
    CHECK_EQ(ctr_read32(SNAP_RIGHT), 0x3241ABCDu);
    CHECK_EQ(ctr_read32(SNAP_BOTTOM), 0x8D3EF532u);
    for (unsigned phase = 2; phase <= 3; phase++) {
        if (phase == 3) {
            const uint32_t changed[] = { 0x00050200u, 0, 1, SNAP_LEFT, SNAP_RIGHT, 720, 0x21, 1, 0 };
            CHECK_EQ(request(c, gpu, changed, 9, out), RL_OK);
        }
        ctr_write32(SNAP_LEFT, 0);
        ctr_write32(SNAP_OTHER, 0);
        CHECK(snapshot_send(c, gpu, phase));
        ctr_gsp_screen_get(0, &scan);
        CHECK_EQ(scan.left, ctr_gsp_to_phys(fb));
        CHECK_EQ(scan.right, ctr_gsp_to_phys(fb + 0x50000u));
        CHECK_EQ(scan.stride, 736);
        CHECK_EQ(ctr_read32(SNAP_LEFT), 0xA1A2A3A4u);
        CHECK_EQ(ctr_read32(SNAP_OTHER), 0x99996666u);
    }
}

static uint64_t snapshot_guest(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    snapshot_roundtrip(c);
    return ctr_p.exiting ? RL_PENDING : (uint64_t)svc(c, 0x03);
}

TEST(gsp_vram_snapshot_copies_pixels_and_restores_twice_at_vblank)
{
    static const rl_fn_entry fns[] = {
        { TEXT, 4, RL_FN_MAY_UNWIND, snapshot_guest },
        { TEXT + 4, 4, RL_FN_MAY_UNWIND, snapshot_blank },
    };
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 2, .fns = fns,
        .name = "3ds-gsp-snapshot",
    };
    const rl_unit *const units[] = { &unit };
    if (!T_FIXTURE(boot()))
        return;
    CHECK_EQ(rl_units_register(units, 1), 0);
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT, 0x30, &code), 0);
    CHECK_EQ(code, 0);
}
TEST(gsp_reset_gpu_core_with_rights_stops_without_real_reset) { run_vram_rights(9); }

TEST(gsp_lcd_led_force_off_writes_only_the_shared_page_byte)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t lcd = session(&ctr_srv_gsp_lcd), out[12];
    uint32_t addr = CTR_SHARED_PAGE + 0x84u;
    uint32_t before = ctr_read32(addr);
    CHECK_EQ(before & 0xffu, 0u);
    for (uint32_t step = 0; step < 2; ++step) {
        uint32_t state = 1u - step;
        uint32_t cmd[] = { 0x00130040u, state };
        CHECK_EQ(request(c, lcd, cmd, 2, out), RL_OK);
        CHECK_EQ(out[0], 0x00130040u);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(ctr_read32(addr), before | state);
    }
}

TEST(srv_hands_out_the_gsp_services)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_services_install();
    CHECK(ctr_service_find("gsp::Gpu") == &ctr_srv_gsp_gpu);
    CHECK(ctr_service_find("gsp::Lcd") == &ctr_srv_gsp_lcd);
}
