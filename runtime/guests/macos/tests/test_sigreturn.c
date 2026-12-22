#include "mac_priv.h"
#include "runner.h"

#include <string.h>

static const rl_guest_desc guest = {
    .name = "macos-sigreturn-test",
    .page_size = MAC_PAGE,
    .address_bits = MAC_VA_BITS,
    .tick_hz = 1000000000,
};

#define UC (MAC_STACK_TOP - MAC_PAGE)
#define MC (UC + 64)

static int restore(rl_ctx *c, uint64_t uc, uint64_t token, int *pend)
{
    const uint64_t a[8] = { uc, 30, token };
    uint64_t r[2] = { 0 };
    return mac_bsd(c, mac.vm.base, 184, a, r, pend);
}

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, sizeof v); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, sizeof v); }


#if defined(RL_MAC_X64)
#define MC_SIZE 712
#define SAVED_GPRS 16
#else
#define MC_SIZE 816
#define SAVED_GPRS 31
#endif
#define SAVED_SP (MAC_STACK_TOP - 0x180)
#define SAVED_PC UINT64_C(0x100000ab4)
#define TOKEN UINT64_C(0x58f94be7c51fa893)
#define MASK ((1u << 29) | (1u << 8) | (1u << 16))

static struct rl_thread *space(void)
{
    memset(&mac, 0, sizeof mac);
#if defined(RL_MAC_X64)
    if (rl_core_init(&guest, rl_x64_cpu()) != 0 || rl_vm_init_size(&mac.vm, 4ull << RL_SLOT_SHIFT, 0) != 0)
        return NULL;
    const uint16_t slots[] = { MAC_SLOT_LO, MAC_SLOT_NANO, MAC_SLOT_HI };
    if (rl_vm_slots_init(&mac.vm, slots, 3) != 0)
        return NULL;
    mac_x64_install();
#else
    if (rl_core_init(&guest, rl_arm64_cpu()) != 0 || rl_vm_init(&mac.vm, MAC_RESERVE_BITS, 0) != 0)
        return NULL;
#endif
    rl_set_mem_base(mac.vm.base);
    if (rl_vm_set(&mac.vm, UC, MAC_PAGE, RL_VM_RW, 1, RL_VM_FRESH) != 0)
        return NULL;
    return rl_thread_alloc();
}

static void done(struct rl_thread *t)
{
    rl_thread_free(t);
    rl_vm_destroy(&mac.vm);
    rl_units_reset();
}

static uint64_t saved_gpr(unsigned i) { return UINT64_C(0x0102030405060708) + i; }

static void frame(void)
{
    uint8_t uc[56] = { 0 }, mc[MC_SIZE] = { 0 };
    put32(uc, 1);
    put32(uc + 4, MASK);
    put64(uc + 40, sizeof mc);
    put64(uc + 48, MC);
    for (unsigned i = 0; i < SAVED_GPRS; i++)
        put64(mc + 16 + 8 * i, saved_gpr(i));
#if defined(RL_MAC_X64)
    put64(mc + 72, SAVED_SP);
    put64(mc + 144, SAVED_PC);
    put64(mc + 152, 0x35d7);
    put64(mc + 160, 0x2b);
    const uint16_t fcw = 0x077f;
    memcpy(mc + 192, &fcw, sizeof fcw);
    put32(mc + 216, 0x5f80);
    for (unsigned i = 0; i < 16; i++)
        memset(mc + 352 + 16 * i, (int)i + 0x40, 16);
#else
    put64(mc + 264, SAVED_SP);
    put64(mc + 272, SAVED_PC);
    put32(mc + 280, 0xa0001000u);
    put32(mc + 284, 1);
    for (unsigned i = 0; i < 32; i++)
        memset(mc + 288 + 16 * i, (int)i + 0x40, 16);
    put32(mc + 800, 0x08000001);
    put32(mc + 804, 0x00080000);
#endif
    rl_vm_kernel_write(&mac.vm, UC, uc, sizeof uc);
    rl_vm_kernel_write(&mac.vm, MC, mc, sizeof mc);
}

static void register_frame(const rl_ctx *c)
{
    mac.sigframe.owner = c;
    mac.sigframe.ucontext = UC;
    mac.sigframe.token = TOKEN;
}

TEST(kill_zero_reports_the_guest_process_exists)
{
    struct rl_thread *t = space();
    CHECK(t != NULL);
    uint64_t r[2] = { 0 };
    int pend = 0;
    CHECK_EQ(mac_bsd(t->ctx, mac.vm.base, 20, (uint64_t[8]){ 0 }, r, &pend), 0);
    CHECK(r[0] != 0);
    const uint64_t a[8] = { r[0], 0 };
    CHECK_EQ(mac_bsd(t->ctx, mac.vm.base, 37, a, r, &pend), 0);
    CHECK_EQ(pend, 0);
    done(t);
}

TEST(sigreturn_rejects_a_frame_that_was_not_delivered)
{
    struct rl_thread *t = space();
    CHECK(t != NULL);
    frame();
    int pend = 0;
    CHECK_EQ(restore(t->ctx, UC, UC, &pend), 22);
    CHECK_EQ(pend, 0);
    CHECK_EQ(rl_common(t->ctx)->pend.kind, RL_PEND_NONE);
    done(t);
}


TEST(sigreturn_restores_the_registered_frame_and_redirects)
{
    struct rl_thread *t = space();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    frame();
    register_frame(c);
    mac.signal_mask = 1;
#if defined(RL_MAC_X64)
    c->r[RL_X64_RAX] = 0x20000b8;
    c->r[RL_X64_RDI] = UC;
    c->r[RL_X64_RSI] = 30;
    c->r[RL_X64_RDX] = TOKEN;
    c->r[RL_X64_RSP] = SAVED_SP - 0x80;
    CHECK_EQ(rl_x64_trap(c, mac.vm.base, RL_X64_TRAP_SYSCALL), RL_PENDING);
    static const unsigned order[] = { RL_X64_RAX, RL_X64_RBX, RL_X64_RCX, RL_X64_RDX, RL_X64_RDI, RL_X64_RSI,
                                     RL_X64_RBP, RL_X64_RSP, RL_X64_R8, RL_X64_R9, RL_X64_R10, RL_X64_R11,
                                     RL_X64_R12, RL_X64_R13, RL_X64_R14, RL_X64_R15 };
    for (unsigned i = 0; i < SAVED_GPRS; i++)
        CHECK_EQ(c->r[order[i]], i == 7 ? SAVED_SP : saved_gpr(i));
    CHECK_EQ(rl_x64_rflags(c) & 0x3fd7u, 0x7d7u);
    CHECK_EQ(c->mxcsr, 0x5f80);
    CHECK_EQ(c->fcw, 0x077f);
    for (unsigned i = 0; i < 16; i++) {
        uint8_t xmm[16];
        memset(xmm, (int)i + 0x40, sizeof xmm);
        CHECK(memcmp(&c->xmm[i], xmm, sizeof xmm) == 0);
    }
#else
    c->x[0] = UC;
    c->x[1] = 30;
    c->x[2] = TOKEN;
    c->x[16] = 184;
    CHECK_EQ(rl_svc(c, mac.vm.base, 0x80), RL_PENDING);
    for (unsigned i = 0; i < SAVED_GPRS; i++)
        CHECK_EQ(c->x[i], saved_gpr(i));
    CHECK_EQ(c->sp, SAVED_SP);
    CHECK_EQ(c->nzcv[0], 1);
    CHECK_EQ(c->nzcv[1], 0);
    CHECK_EQ(c->nzcv[2], 1);
    CHECK_EQ(c->nzcv[3], 0);
    CHECK_EQ(rl_mrs_fpsr(c), 0x08000001);
    CHECK_EQ(rl_mrs_fpcr(c), 0x00080000);
    for (unsigned i = 0; i < 32; i++) {
        uint8_t v[16];
        memset(v, (int)i + 0x40, sizeof v);
        CHECK(memcmp(&c->v[i], v, sizeof v) == 0);
    }
#endif
    CHECK_EQ(c->pc, SAVED_PC);
    CHECK_EQ(rl_common(c)->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(rl_common(c)->pend.pc, SAVED_PC);
    CHECK_EQ(rl_common(c)->pend.sp, RL_SP_NONE);
    CHECK_EQ(mac.signal_mask, 1u << 29);
    CHECK(mac_on_alt_stack());
    int pend = 0;
    rl_common(c)->pend.kind = RL_PEND_NONE;
    CHECK_EQ(restore(c, UC, TOKEN, &pend), 22);
    CHECK_EQ(pend, 0);
    const uint64_t reset[8] = { 0, MAC_UC_RESET_ALT_STACK };
    CHECK_EQ(mac_bsd(c, mac.vm.base, 184, reset, (uint64_t[2]){ 0 }, &pend), 0);
    CHECK(!mac_on_alt_stack());
    done(t);
}

TEST(sigreturn_rejects_bad_tokens_and_unreadable_frames_without_mutation)
{
    struct rl_thread *t = space();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    frame();
    register_frame(c);
    mac.signal_mask = 1;
    c->pc = SAVED_PC + 4;
    rl_ctx before;
    memcpy(&before, c, sizeof before);
    int pend = 0;
    CHECK_EQ(restore(c, UC, TOKEN ^ 1, &pend), 22);
    CHECK_EQ(restore(c, UC + 1, TOKEN, &pend), 22);
    uint64_t bad = 1;
    rl_vm_kernel_write(&mac.vm, UC + 40, &bad, sizeof bad);
    CHECK_EQ(restore(c, UC, TOKEN, &pend), 22);
    uint64_t size = MC_SIZE;
    rl_vm_kernel_write(&mac.vm, UC + 40, &size, sizeof size);

    bad = UC + MAC_PAGE - 16;
    rl_vm_kernel_write(&mac.vm, UC + 48, &bad, sizeof bad);
    CHECK_EQ(restore(c, UC, TOKEN, &pend), 14);
    CHECK_EQ(rl_vm_set(&mac.vm, UC, MAC_PAGE, RL_VM_NONE, 1, RL_VM_KEEP), 0);
    CHECK_EQ(restore(c, UC, TOKEN, &pend), 14);
    CHECK(memcmp(c, &before, sizeof before) == 0);
    CHECK_EQ(pend, 0);
    CHECK_EQ(mac.signal_mask, 1);
    CHECK(!mac_on_alt_stack());
    CHECK(mac.sigframe.owner == c);
    CHECK_EQ(mac.sigframe.ucontext, UC);
    CHECK_EQ(mac.sigframe.token, TOKEN);
    done(t);
}
