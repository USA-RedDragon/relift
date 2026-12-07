/**
 * @file exi.c
 * @brief EXI: three channels of CSR, MAR, LENGTH, CR and DATA at
 * 0xCC006800 + 0x14 * channel (YAGCD). An immediate transfer moves TLEN + 1
 * bytes of DATA from its high byte down and finishes at once here (TSTART
 * reads back clear). Device 1 on channel 0 is the IPL chip: the first
 * transfer after it is selected is its command word (bit 31 set for a
 * write, then the address); writes to the debug UART's address go to the
 * machine's UART.
 */
#include "gc_int.h"

enum {
    CSR = 0x0,
    MAR = 0x4,
    LEN = 0x8,
    CR = 0xC,
    DATA = 0x10,
    CHAN = 0x14,
    CS_MASK = 0x380,
    CS_DEV1 = 0x100,
    TSTART = 1,
    DMA = 2,
};

bool rl_gc_exi_owns(uint32_t a) { return a >= RL_GC_EXI_BASE && a < RL_GC_EXI_BASE + 3 * CHAN; }

uint32_t rl_gc_exi_read(rl_gc *m, uint32_t a)
{
    const rl_gc_exi_chan *c = &m->exi.ch[(a - RL_GC_EXI_BASE) / CHAN];
    switch ((a - RL_GC_EXI_BASE) % CHAN) {
    case CSR:
        return c->csr;
    case MAR:
        return c->mar;
    case LEN:
        return c->len;
    case CR:
        return c->cr;
    default:
        return c->data;
    }
}

static void transfer(rl_gc *m, unsigned ch, uint32_t cr)
{
    rl_gc_exi *x = &m->exi;
    bool ipl = ch == 0 && (x->ch[0].csr & CS_MASK) == CS_DEV1;
    bool write = ((cr >> 2) & 3) == 1;
    if (ipl && !(cr & DMA) && !write && x->ipl_have_cmd && (x->ipl_cmd & 0xFFFFFF00u) == RL_GC_IPL_RTC) {
        /* The real-time clock: seconds since 2000-01-01, the machine's RTC base (the guest's time base is its own: it sets it from this once at start). */
        x->ch[0].data = (uint32_t)m->rtc_base;
        return;
    }
    if (!ipl || (cr & DMA) || !write)
        return;
    uint32_t d = x->ch[0].data;
    if (!x->ipl_have_cmd) {
        x->ipl_have_cmd = true;
        x->ipl_cmd = d;
        return;
    }
    if ((x->ipl_cmd & 0x80000000u) && (x->ipl_cmd & 0x7FFFFF00u) == RL_GC_UART_ADDR) {
        unsigned n = ((cr >> 4) & 3) + 1;
        for (unsigned i = 0; i < n; i++)
            rl_gc_uart_put(m, (uint8_t)(d >> (24 - 8 * i)));
    }
}

void rl_gc_exi_write(rl_gc *m, uint32_t a, uint32_t v)
{
    unsigned ch = (a - RL_GC_EXI_BASE) / CHAN;
    rl_gc_exi_chan *c = &m->exi.ch[ch];
    switch ((a - RL_GC_EXI_BASE) % CHAN) {
    case CSR:
        if (ch == 0 && (v & CS_MASK) != (c->csr & CS_MASK))
            m->exi.ipl_have_cmd = false;
        c->csr = v;
        break;
    case MAR:
        c->mar = v;
        break;
    case LEN:
        c->len = v;
        break;
    case CR:
        c->cr = v;
        if (v & TSTART) {
            transfer(m, ch, v);
            c->cr &= ~(uint32_t)TSTART;
        }
        break;
    default:
        c->data = v;
        break;
    }
}
