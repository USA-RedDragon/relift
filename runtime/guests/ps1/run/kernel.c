/**
 * @file kernel.c
 * @brief The kernel a PS-EXE calls, in C (ps1run.h): the A0h, B0h and C0h
 * call vectors (function number in $t1), the syscalls of
 * EnterCriticalSection and ExitCriticalSection, and a small event table.
 * relift never reads the console's BIOS: a call that is not here stops the
 * guest with its name and number, so each missing function is found by a
 * program that uses it.
 *
 * Facts: psx-spx "BIOS Function Summary" (the numbers and arguments) and
 * "BIOS Event Functions".
 */
#include "ps1run.h"
#include "kernel_libc.h"

#include <stdint.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EVENTS 32u
/** @brief Where the kernel's data struct that B0 table entry 91 points at is placed: the libapi card and pad code (InitCARD) reads two kernel function addresses at +2180 and +2196 and jumps through them. */
#define KERNEL_STRUCT 0x2000u
#define EVENT_HANDLE 0xF1000000u

/** @brief Event states: free, open (disabled), enabled, and ready (delivered, not yet tested). */
enum { EV_FREE, EV_OPEN, EV_ENABLED, EV_READY };

typedef struct event {
    uint32_t state;
    uint32_t cls;
    uint32_t spec;
    uint32_t mode;
    uint32_t handler;
} event;

static event g_events[EVENTS];

/** @brief The four priority chains of interrupt and exception handlers (SysEnqIntRP): guest addresses of the first element, 0 for none. */
static uint32_t g_chain[4];
/** @brief Set by ReturnFromException while the chain runs: the handlers of lower priority are skipped. */
static bool g_chain_done;
/** @brief The exit structure of SetCustomExitFromException (guest address), 0 for the kernel's own default: its function runs after the chains with the registers it holds. */
static uint32_t g_exit;
/** @brief Where ReturnFromException goes while the exception handler runs guest code (it never returns on the console), and whether that is so now. */
static jmp_buf g_rfe;
static bool g_in_exception;
/** @brief ChangeClearRCnt's flag per root counter (3 is the vblank): whether the kernel's handler acknowledges the counter's IRQ itself. The console starts with all four set. */
static uint32_t g_clear_rcnt[4] = {1, 1, 1, 1};

static uint32_t rd32(rl_ctx *c, uint32_t a)
{
    uint32_t v = 0;
    rl_ps1_read(c->machine, a & 0x1FFFFFFFu, 4, &v);
    return v;
}

static void wr32(rl_ctx *c, uint32_t a, uint32_t v) { rl_ps1_write(c->machine, a & 0x1FFFFFFFu, 4, v); }

/** @brief Calls the lifted guest function at addr from C (arguments already in $a0..$a3) and returns its $v0, or 0 when it is not lifted. */
static uint32_t call_guest(rl_ctx *c, uint8_t *mem, uint32_t addr)
{
    rl_fn f = rl_jump_find(c, addr);
    if (!f) {
        rl_guest_fatal(c, "ps1", "the kernel calls guest 0x%08x, which is not lifted", addr);
        return 0;
    }
    const uint32_t magic = 0x80000F00u;
    uint32_t depth = c->depth;
    c->r[31] = magic;
    rl_r3000a_call(c, magic);
    uint64_t rc = f(c, mem);
    c->depth = depth;
    if (rc != magic)
        rl_guest_fatal(c, "ps1", "a kernel call of guest 0x%08x returned to 0x%llx", addr, (unsigned long long)rc);
    return c->r[2];
}

/** @brief Leaves the vector the way a `jr $ra` does (the caller has set $v0): a lifted function returns the guest address it goes on at. */
static uint64_t back(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->time.budget -= 4;
    return c->r[31];
}

static event *event_of(uint32_t h) { return (h & 0xFFFFFF00u) == EVENT_HANDLE && (h & 0xFFu) < EVENTS ? &g_events[h & 0xFFu] : NULL; }

static uint32_t open_event(rl_ctx *c)
{
    for (uint32_t i = 0; i < EVENTS; i++) {
        if (g_events[i].state == EV_FREE) {
            g_events[i] = (event){EV_OPEN, c->r[4], c->r[5], c->r[6], c->r[7]};
            return EVENT_HANDLE | i;
        }
    }
    return 0xFFFFFFFFu;
}

/** @brief DeliverEvent: an enabled event of the class and spec runs its callback (mode 1000h, staying busy) or is marked ready (mode 2000h). */
static uint32_t deliver(rl_ctx *c, uint8_t *mem, uint32_t cls, uint32_t spec)
{
    for (uint32_t i = 0; i < EVENTS; i++) {
        event *e = &g_events[i];
        if (e->state < EV_ENABLED || e->cls != cls || e->spec != spec)
            continue;
        if (e->mode == 0x1000u && e->handler)
            call_guest(c, mem, e->handler);
        else if (e->mode != 0x1000u)
            e->state = EV_READY;
    }
    return 0;
}

void ps1_kernel_signal(rl_ctx *c, uint8_t *mem, uint32_t cls, uint32_t spec)
{
    uint32_t saved[32], hi = c->hi, lo = c->lo;
    memcpy(saved, c->r, sizeof saved);
    deliver(c, mem, cls, spec);
    memcpy(c->r, saved, sizeof saved);
    c->hi = hi;
    c->lo = lo;
}

/** @brief UnDeliverEvent: ready mode 2000h events of the class and spec go back to busy. */
static void undeliver(uint32_t cls, uint32_t spec)
{
    for (uint32_t i = 0; i < EVENTS; i++)
        if (g_events[i].state == EV_READY && g_events[i].cls == cls && g_events[i].spec == spec && g_events[i].mode == 0x2000u)
            g_events[i].state = EV_ENABLED;
}

void ps1_kernel_enable_card_irq(rl_ctx *c)
{
    uint32_t mask = rd32(c, 0x1F801074u);
    wr32(c, 0x1F801074u, mask | RL_PS1_IRQ_VBLANK);
    /* Leave IEc off in a callback on the exception stack. RFE restores it. */
    if (!g_in_exception) {
        c->cp0_status |= RL_R3000A_SR_IEC | (1u << 10);
        rl_r3000a_cp0_sync(c);
    }
}

static void ktrace(const char *v, rl_ctx *c)
{
    static unsigned n;
    if (getenv("RELIFT_KDBG") && n++ < 300)
        fprintf(stderr, "k %s(%02Xh) a0=%x a1=%x a2=%x ra=%x\n", v, c->r[9], c->r[4], c->r[5], c->r[6], c->r[31]);
}

static uint64_t kernel_a(rl_ctx *c, uint8_t *mem)
{
    ktrace("A", c);
    if (ps1_kernel_card_call(c, mem, 'A', c->r[9]))
        return back(c, mem);
    switch (c->r[9]) {
    /* coverage: ps1/modes bios.A0.49 */
    case 0x49: /* GPU_cw(word): a GP0 command word; returns gpu_sync's value */
        rl_ps1_gp0(rl_ps1_run_current()->m, c->r[4]);
        return (c->r[2] = 0, back(c, mem));
    case 0x72: /* CdRemove: the disc driver is the program's */
        return (c->r[2] = 0, back(c, mem));
    case 0x44: /* FlushCache: invalidate the modeled instruction cache. */
        rl_ps1_icache_flush(rl_ps1_run_current()->m);
        return (c->r[2] = (0), back(c, mem));
    default:
        if (ps1_kernel_libc(c, 'A', c->r[9]))
            return back(c, mem);
        return (uint64_t)rl_guest_fatal(c, "ps1", "kernel call A(%02Xh) is not implemented", c->r[9]);
    }
}

static void init_pad(rl_ps1_run *r, unsigned port, uint32_t addr, uint32_t len)
{
    uint32_t phys = addr & 0x1FFFFFFFu;
    r->pad_buf[port] = NULL;
    r->pad_len[port] = 0;
    if (!addr || !len || phys >= RL_PS1_RAM_SIZE || len > RL_PS1_RAM_SIZE - phys)
        return;
    r->pad_buf[port] = rl_ps1_ram(r->m) + phys;
    r->pad_len[port] = len;
    memset(r->pad_buf[port], 0, len);
}

static void poll_pads(rl_ps1_run *r)
{
    if (!r->pad_started)
        return;
    for (unsigned port = 0; port < 2; port++) {
        uint8_t packet[4];
        uint8_t *dst = r->pad_buf[port];
        if (!dst)
            continue;
        size_t n = rl_ps1_pad_data(r->m, port, packet) ? sizeof packet : 1;
        if (n > r->pad_len[port])
            n = r->pad_len[port];
        memcpy(dst, packet, n);
    }
}

static uint64_t kernel_b(rl_ctx *c, uint8_t *mem)
{
    ktrace("B", c);
    if (c->r[9] == 0x5D)
        return ps1_kernel_card_wait(c, mem) == RL_OK ? back(c, mem) : RL_PENDING;
    if (ps1_kernel_card_call(c, mem, 'B', c->r[9]))
        return back(c, mem);
    event *e;
    switch (c->r[9]) {
    case 0x07: /* DeliverEvent(class, spec) */
        return (c->r[2] = (deliver(c, mem, c->r[4], c->r[5])), back(c, mem));
    case 0x08: /* OpenEvent(class, spec, mode, handler) */
        return (c->r[2] = (open_event(c)), back(c, mem));
    /* coverage: ps1/modes bios.B0.09 */
    case 0x09: /* CloseEvent(event) */
        if ((e = event_of(c->r[4])))
            e->state = EV_FREE;
        return (c->r[2] = 1, back(c, mem)); /* Also returns 1 for invalid handles. */
    case 0x0B: /* TestEvent(event): 1 once, if delivered */
        if ((e = event_of(c->r[4])) && e->state == EV_READY) {
            e->state = EV_ENABLED;
            return (c->r[2] = (1), back(c, mem));
        }
        return (c->r[2] = (0), back(c, mem));
    /* coverage: ps1/modes bios.B0.0C */
    case 0x0C: /* EnableEvent(event) */
        if ((e = event_of(c->r[4])) && e->state == EV_OPEN)
            e->state = EV_ENABLED;
        return (c->r[2] = 1, back(c, mem)); /* Also returns 1 for invalid handles. */
    /* coverage: ps1/modes bios.B0.0D */
    case 0x0D: /* DisableEvent(event) */
        if ((e = event_of(c->r[4])) && e->state >= EV_ENABLED)
            e->state = EV_OPEN;
        return (c->r[2] = 1, back(c, mem)); /* Also returns 1 for invalid handles. */
    case 0x35: { /* write(fd, src, len): fds 1 and 2 are the console, which prints to stderr */
        uint32_t src = c->r[5] & 0x1FFFFFFFu, len = c->r[6];
        if ((c->r[4] == 1 || c->r[4] == 2) && src < RL_PS1_RAM_SIZE && len <= RL_PS1_RAM_SIZE - src)
            fwrite(rl_ps1_ram(rl_ps1_run_current()->m) + src, 1, len, stderr);
        return (c->r[2] = len, back(c, mem));
    }
    case 0x0A: /* WaitEvent(event): 0 when disabled; else runs the machine (interrupts included) until it is ready, then 1 */
        if (!(e = event_of(c->r[4])) || e->state < EV_ENABLED)
            return (c->r[2] = 0, back(c, mem));
        for (uint64_t spins = 0; e->state != EV_READY; spins++) {
            if (spins > 200000000u)
                return (uint64_t)rl_guest_fatal(c, "ps1", "WaitEvent(0x%08x) never became ready", c->r[4]);
            uint32_t keep[32];
            memcpy(keep, c->r, sizeof keep);
            c->time.budget = 0;
            if (rl_sync(c, mem, c->r[31]) != RL_OK)
                return RL_PENDING;
            memcpy(c->r, keep, sizeof keep);
        }
        e->state = EV_ENABLED;
        return (c->r[2] = 1, back(c, mem));
    case 0x20: /* UnDeliverEvent(class, spec) */
        undeliver(c->r[4], c->r[5]);
        return (c->r[2] = 0, back(c, mem));
    case 0x57: { /* GetB0Table: the table is kernel memory; its entry 91 points at kernel data a C library clears at start */
        wr32(c, 0x874 + 364, KERNEL_STRUCT);
        return (c->r[2] = 0x874, back(c, mem));
    }
    /// coverage: ps1/modes bios.B0.12 bios.B0.13
    case 0x12: { /* InitPad(buf1, siz1, buf2, siz2): see psx-spx, BIOS Joypad Functions. */
        rl_ps1_run *r = rl_ps1_run_current();
        init_pad(r, 0, c->r[4], c->r[5]);
        init_pad(r, 1, c->r[6], c->r[7]);
        return (c->r[2] = 1, back(c, mem));
    }
    case 0x13: { /* StartPad: enable the default handler's vblank poll. */
        rl_ps1_run_current()->pad_started = true;
        uint32_t mask = rd32(c, 0x1F801074u);
        wr32(c, 0x1F801074u, mask | RL_PS1_IRQ_VBLANK);
        return (c->r[2] = 1, back(c, mem));
    }
    case 0x14: /* StopPad: leave IRQ0 enabled for any other registered vblank handlers. */
        rl_ps1_run_current()->pad_started = false;
        return (c->r[2] = 1, back(c, mem));
    case 0x17: /* ReturnFromException: ends the exception at once, the lower priorities and the exit's function skipped */
        if (g_in_exception) {
            g_chain_done = true;
            longjmp(g_rfe, 1);
        }
        return (c->r[2] = 0, back(c, mem));
    case 0x18: /* SetDefaultExitFromException */
        g_exit = 0;
        return (c->r[2] = 0, back(c, mem));
    case 0x19: /* SetCustomExitFromException(addr) */
        g_exit = c->r[4];
        return (c->r[2] = 0, back(c, mem));
    /// coverage: ps1/modes bios.B0.5B
    case 0x5B: /* ChangeClearPad(int): the pad driver is the runtime's. */
        return (c->r[2] = (0), back(c, mem));
    case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: { /* init_timer, get_timer, enable_timer_irq, disable_timer_irq, restart_timer */
        uint32_t t = c->r[4], reg = 0x1F801100u + t * 16u, v = 0;
        switch (c->r[9]) {
        case 0x02:
            if (t > 2)
                return (c->r[2] = 0, back(c, mem));
            rl_ps1_write(c->machine, reg + 4, 2, 0);
            rl_ps1_write(c->machine, reg + 8, 2, c->r[5] & 0xFFFFu);
            v = (c->r[6] & 0x10u) ? 0x49u : 0x48u;
            if (!(c->r[6] & 1u))
                v |= 0x100u;
            if (c->r[6] & 0x1000u)
                v |= 0x10u;
            rl_ps1_write(c->machine, reg + 4, 2, v);
            return (c->r[2] = 1, back(c, mem));
        case 0x03:
            if (t > 2)
                return (c->r[2] = 0, back(c, mem));
            rl_ps1_read(c->machine, reg, 2, &v);
            return (c->r[2] = v & 0xFFFFu, back(c, mem));
        case 0x04: case 0x05: {
            uint32_t bit = t < 3 ? 1u << (4 + t) : t == 3 ? 1u : 1u << (t & 31u), mask = 0;
            rl_ps1_read(c->machine, 0x1F801074u, 4, &mask);
            rl_ps1_write(c->machine, 0x1F801074u, 4, c->r[9] == 4 ? mask | bit : mask & ~bit);
            return (c->r[2] = c->r[9] == 4 ? (t < 3) : 1, back(c, mem));
        }
        default:
            if (t > 2)
                return (c->r[2] = 0, back(c, mem));
            rl_ps1_write(c->machine, reg, 2, 0);
            return (c->r[2] = 1, back(c, mem));
        }
    }
    default:
        if (ps1_kernel_libc(c, 'B', c->r[9]))
            return back(c, mem);
        return (uint64_t)rl_guest_fatal(c, "ps1", "kernel call B(%02Xh) is not implemented", c->r[9]);
    }
}

static uint64_t kernel_c(rl_ctx *c, uint8_t *mem)
{
    ktrace("C", c);
    if (ps1_kernel_card_call(c, mem, 'C', c->r[9]))
        return back(c, mem);
    switch (c->r[9]) {
    case 0x02: { /* SysEnqIntRP(priority, struc): at the head of the chain */
        uint32_t p = c->r[4] & 3u;
        wr32(c, c->r[5], g_chain[p]);
        g_chain[p] = c->r[5];
        return (c->r[2] = 0, back(c, mem));
    }
    case 0x03: { /* SysDeqIntRP(priority, struc): returns struc, or 0 when it was not in the chain */
        uint32_t p = c->r[4] & 3u, found = 0, prev = 0;
        for (uint32_t e = g_chain[p]; e && !found; prev = e, e = rd32(c, e)) {
            if (e != c->r[5])
                continue;
            found = e;
            if (prev)
                wr32(c, prev, rd32(c, e));
            else
                g_chain[p] = rd32(c, e);
        }
        return (c->r[2] = found, back(c, mem));
    }
    case 0x0A: { /* ChangeClearRCnt(t, flag): returns the old flag */
        uint32_t t = c->r[4] & 3u, old = g_clear_rcnt[t];
        g_clear_rcnt[t] = c->r[5] != 0;
        return (c->r[2] = old, back(c, mem));
    }
    /// coverage: ps1/modes bios.C0.0D
    case 0x0D: /* SetIrqAutoAck(irq, flag) */
        return (c->r[2] = 0, back(c, mem));
    default:
        return (uint64_t)rl_guest_fatal(c, "ps1", "kernel call C(%02Xh) is not implemented", c->r[9]);
    }
}

/**
 * @brief The kernel's default vblank handler (priority chain 1, after the
 * program's own elements): it acknowledges IRQ0 and delivers event class
 * F2000003h (root counter 3, the software vblank counter), spec 2, which
 * runs the callbacks a library's ResetGraph and VSync installed. Facts from
 * the console BIOS run under the oracle (vb.exe): with interrupts enabled
 * and I_MASK bit 0 set, ten ready edges of that event arrive in ten
 * vblanks; I_STAT bit 0 is never seen set (the handler acknowledges it);
 * events of class F0000001h (IRQ0) are not delivered. ChangeClearRCnt(3, 0)
 * stops the acknowledge only: with it the oracle still delivers ten events
 * in ten vblanks and a program element that acknowledges every second
 * call is called twice per vblank (vb2.exe), so a program's own interrupt
 * dispatcher (the exit function of SetCustomExitFromException) sees I_STAT
 * bit 0 set.
 */
static void default_vblank(rl_ctx *c, uint8_t *mem)
{
    if (!(rl_ps1_irq_stat(c->machine) & RL_PS1_IRQ_VBLANK))
        return;
    if (g_clear_rcnt[3])
        rl_ps1_write(c->machine, 0x1F801070u, 4, ~(uint32_t)RL_PS1_IRQ_VBLANK);
    poll_pads(rl_ps1_run_current());
    ps1_kernel_card_vblank(c, mem);
    deliver(c, mem, 0xF2000003u, 2);
}

/**
 * @brief The general exception vector (0x80000080) for an interrupt: the
 * handlers of the four priority chains run in order (each element's first
 * function, then its second when the first returned nonzero), the way the
 * console's exception handler does, until one calls ReturnFromException;
 * then the interrupted code goes on with its registers as they were.
 */
static uint64_t kernel_exception(rl_ctx *c, uint8_t *mem)
{
    uint32_t code = c->cp0_cause >> 2 & 31u;
    if (code != RL_R3000A_EXC_INT)
        return (uint64_t)rl_guest_fatal(c, "ps1", "exception %s at 0x%08x has no kernel handler", rl_r3000a_exc_name(code), c->cp0_epc);
    uint32_t saved[32], hi = c->hi, lo = c->lo, epc = c->cp0_epc;
    memcpy(saved, c->r, sizeof saved);
    g_chain_done = false;
    uint32_t depth0 = c->depth;
    g_in_exception = true;
    if (setjmp(g_rfe) == 0) {
    for (uint32_t p = 0; p < 4 && !g_chain_done; p++) {
        for (uint32_t e = g_chain[p]; e && !g_chain_done; e = rd32(c, e)) {
            uint32_t first = rd32(c, e + 8), second = rd32(c, e + 4);
            if (first && call_guest(c, mem, first) && second && !g_chain_done)
                call_guest(c, mem, second);
        }
        if (p == 1 && !g_chain_done)
            default_vblank(c, mem);
    }
    if (!g_chain_done && g_exit) {
        /* The exit's function runs with the registers of its structure (pc, sp, fp, s0..s7, gp) and $v0 = 1, and ends in ReturnFromException. */
        uint32_t x = g_exit, pc = rd32(c, x);
        c->r[29] = rd32(c, x + 4);
        c->r[30] = rd32(c, x + 8);
        for (uint32_t i = 0; i < 8; i++)
            c->r[16 + i] = rd32(c, x + 12 + 4 * i);
        c->r[28] = rd32(c, x + 0x2C);
        c->r[2] = 1;
        c->r[4] = c->r[5] = c->r[6] = c->r[7] = 0;
        if (pc)
            call_guest(c, mem, pc);
    }
    }
    g_in_exception = false;
    c->depth = depth0;
    memcpy(c->r, saved, sizeof saved);
    c->hi = hi;
    c->lo = lo;
    rl_r3000a_rfe(c);
    rl_r3000a_cp0_sync(c);
    c->time.budget -= 40;
    /* The interrupted code resumes where the scheduler's interrupt entry left it: this closes the entry's host frame, as a lifted return to the frame does. */
    c->pc = epc;
    return rl_r3000a_irq_return(c, mem);
}

/**
 * @brief A `syscall` instruction (trap code 8; the program goes on at the
 * next word): $a0 picks the call. EnterCriticalSection returns in $v0
 * whether interrupts were on (Status.IEc and IM2) and turns them off;
 * ExitCriticalSection turns them on.
 */
int rl_ps1_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    if (code != 8u)
        return rl_guest_fatal(c, "ps1", "trap %u is not implemented", code);
    switch (c->r[4]) {
    case 1:
        c->r[2] = (c->cp0_status & (RL_R3000A_SR_IEC | 1u << 10)) == (RL_R3000A_SR_IEC | 1u << 10);
        c->cp0_status &= ~(uint32_t)(RL_R3000A_SR_IEC | 1u << 10);
        break;
    case 2:
        c->cp0_status |= RL_R3000A_SR_IEC | 1u << 10;
        break;
    default:
        return rl_guest_fatal(c, "ps1", "syscall %u is not implemented", c->r[4]);
    }
    rl_r3000a_cp0_sync(c);
    c->time.budget -= 8;
    return 0;
}

/** @brief The kernel's card functions behind KERNEL_STRUCT+2180 and +2196: no memory card answers (the card driver is not the runtime's yet). */
static uint64_t kernel_card(rl_ctx *c, uint8_t *mem)
{
    return (c->r[2] = 0, back(c, mem));
}

static rl_fn kernel_lookup(rl_ctx *c, uint64_t pc)
{
    (void)c;
    if ((pc & 0x1FFFFFFFu) == KERNEL_STRUCT + 2180u || (pc & 0x1FFFFFFFu) == KERNEL_STRUCT + 2196u)
        return kernel_card;
    switch (pc & 0x1FFFFFFFu) {
    case 0xA0: return kernel_a;
    case 0xB0: return kernel_b;
    case 0xC0: return kernel_c;
    case 0x80: return kernel_exception;
    default: return NULL;
    }
}

void rl_ps1_kernel_install(void) { rl_r3000a_set_lookup_hook(kernel_lookup); }
