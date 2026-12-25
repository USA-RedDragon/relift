/**
 * @file sh7604.c
 * @brief The SH7604 on-chip modules (sh7604.h): the register file at
 * 0xFFFFFE00 with the access rules of the hardware manual, the interrupt
 * controller's arbitration, the FRT, WDT, DIVU and DMAC timelines caught up
 * on access and moved by one scheduler event each, and the cache arrays.
 *
 * Prescalers count from scheduler tick 0: a module clocked at φ/n steps at
 * every multiple of n * ratio ticks. A DMA unit takes one bus access time
 * (dma_access_ticks) per read and per write; its memory accesses happen when
 * the DMAC is caught up (an access to the chip or the DMAC's own event at the
 * soonest end a channel can reach), not at each unit's own tick.
 */
#include "sh7604.h"

#include "sh.h"

#include <string.h>

enum {
    O_SMR = 0x00,
    O_SSR = 0x04,
    O_TIER = 0x10,
    O_FTCSR = 0x11,
    O_FRCH = 0x12,
    O_FRCL = 0x13,
    O_OCRH = 0x14,
    O_OCRL = 0x15,
    O_TCR = 0x16,
    O_TOCR = 0x17,
    O_FICRH = 0x18,
    O_FICRL = 0x19,
    O_IPRB = 0x60,
    O_VCRA = 0x62,
    O_VCRB = 0x64,
    O_VCRC = 0x66,
    O_VCRD = 0x68,
    O_DRCR0 = 0x71,
    O_DRCR1 = 0x72,
    O_WTCSR = 0x80,
    O_WTCNT = 0x81,
    O_RSTW = 0x82,
    O_RSTCSR = 0x83,
    O_SBYCR = 0x91,
    O_CCR = 0x92,
    O_ICR = 0xE0,
    O_IPRA = 0xE2,
    O_VCRWDT = 0xE4,
    O_DIVU = 0x100,
    O_UBC = 0x140,
    O_DMA = 0x180,
    O_DMAOR = 0x1B0,
    O_BSC = 0x1E0,
};

#define FTCSR_ICF 0x80u
#define FTCSR_OCFA 0x08u
#define FTCSR_OCFB 0x04u
#define FTCSR_OVF 0x02u
#define FTCSR_CCLRA 0x01u
#define TIER_ICIE 0x80u
#define TIER_OCIAE 0x08u
#define TIER_OCIBE 0x04u
#define TIER_OVIE 0x02u
#define TOCR_OCRS 0x10u
#define TCR_IEDG 0x80u

#define WTCSR_OVF 0x80u
#define WTCSR_WT 0x40u
#define WTCSR_TME 0x20u
#define RSTCSR_WOVF 0x80u
#define RSTCSR_RSTE 0x40u
#define RSTCSR_RSTS 0x20u

#define DVCR_OVF 0x1u
#define DVCR_OVFIE 0x2u

#define CHCR_DE 0x0001u
#define CHCR_TE 0x0002u
#define CHCR_IE 0x0004u
#define CHCR_TA 0x0008u
#define CHCR_TB 0x0010u
#define CHCR_DL 0x0020u
#define CHCR_DS 0x0040u
#define CHCR_AM 0x0100u
#define CHCR_AR 0x0200u
#define DMAOR_DME 0x1u
#define DMAOR_NMIF 0x2u
#define DMAOR_AE 0x4u
#define DMAOR_PR 0x8u

#define CCR_CE 0x01u
#define CCR_CP 0x10u

#define ICR_NMIL 0x8000u
#define ICR_NMIE 0x0100u
#define ICR_VECMD 0x0001u

#define DIV_TICKS 39u
#define DIV_OVF_TICKS 6u

static const uint16_t frt_div[3] = {8, 32, 128};
static const uint16_t wdt_div[8] = {2, 64, 128, 256, 512, 1024, 4096, 8192};

static uint64_t edges(uint64_t from, uint64_t to, uint64_t period) { return to / period - from / period; }

static uint64_t edge_at(uint64_t from, uint64_t n, uint64_t period) { return (from / period + n) * period; }

static rl_sched *sched_of(const rl_sh7604 *sh) { return sh->dev.sched; }

static void post(rl_sh7604 *sh, rl_event *e, uint64_t when)
{
    rl_sched *s = sched_of(sh);
    if (s)
        rl_sched_post(s, e, when);
}

static void cancel(rl_sh7604 *sh, rl_event *e)
{
    rl_sched *s = sched_of(sh);
    if (s)
        rl_sched_cancel(s, e);
}

static uint32_t frt_period(const rl_sh7604 *sh)
{
    uint32_t cks = sh->tcr & 3u;
    return cks < 3 ? frt_div[cks] * sh->ratio : 0;
}

static uint32_t frt_step(rl_sh7604 *sh)
{
    uint32_t v = sh->frc;
    if (v == sh->ocra)
        sh->ftcsr |= FTCSR_OCFA;
    if (v == sh->ocrb)
        sh->ftcsr |= FTCSR_OCFB;
    if (v == sh->ocra && (sh->ftcsr & FTCSR_CCLRA))
        sh->frc = 0;
    else {
        sh->frc = (uint16_t)(v + 1u);
        if (v == 0xFFFFu)
            sh->ftcsr |= FTCSR_OVF;
    }
    return sh->frc;
}

static uint64_t frt_next_edge(const rl_sh7604 *sh)
{
    uint64_t a = ((uint32_t)sh->ocra - sh->frc) & 0xFFFFu, b = ((uint32_t)sh->ocrb - sh->frc) & 0xFFFFu,
             o = (0xFFFFu - (uint32_t)sh->frc) & 0xFFFFu;
    uint64_t e = a < b ? a : b;
    return (e < o ? e : o) + 1u;
}

static void frt_catch(rl_sh7604 *sh, uint64_t now)
{
    uint64_t p = frt_period(sh);
    if (now <= sh->frt_now)
        return;
    uint64_t n = p ? edges(sh->frt_now, now, p) : 0;
    sh->frt_now = now;
    while (n) {
        uint64_t e = frt_next_edge(sh);
        if (e > n) {
            sh->frc = (uint16_t)(sh->frc + n);
            break;
        }
        sh->frc = (uint16_t)(sh->frc + e - 1u);
        uint8_t before = sh->ftcsr;
        frt_step(sh);
        n -= e;
        bool periodic = (sh->ftcsr & FTCSR_CCLRA) && sh->frc == 0 && (sh->ftcsr & FTCSR_OCFA) &&
                        ((sh->ftcsr & FTCSR_OCFB) || sh->ocrb > sh->ocra);
        if (sh->ftcsr == before && periodic)
            n %= (uint64_t)sh->ocra + 1u;
    }
}

static void frt_plan(rl_sh7604 *sh)
{
    uint64_t p = frt_period(sh);
    if (!p) {
        cancel(sh, &sh->frt_ev);
        return;
    }
    uint16_t frc = sh->frc;
    uint8_t ftcsr = sh->ftcsr;
    uint64_t best = UINT64_MAX;
    uint32_t want = 0;
    if (sh->tier & TIER_OCIAE && !(ftcsr & FTCSR_OCFA))
        want |= FTCSR_OCFA;
    if (sh->tier & TIER_OCIBE && !(ftcsr & FTCSR_OCFB))
        want |= FTCSR_OCFB;
    if (sh->tier & TIER_OVIE && !(ftcsr & FTCSR_OVF))
        want |= FTCSR_OVF;
    if (want & FTCSR_OCFA)
        best = (((uint32_t)sh->ocra - frc) & 0xFFFFu) + 1u;
    if (want & FTCSR_OCFB) {
        uint64_t b = (((uint32_t)sh->ocrb - frc) & 0xFFFFu) + 1u;
        bool reach = !(ftcsr & FTCSR_CCLRA) || b <= (((uint32_t)sh->ocra - frc) & 0xFFFFu) + 1u;
        if (reach && b < best)
            best = b;
    }
    if (want & FTCSR_OVF) {
        uint64_t o = (0xFFFFu - (uint32_t)frc) + 1u;
        bool reach = !(ftcsr & FTCSR_CCLRA) || o < (((uint32_t)sh->ocra - frc) & 0xFFFFu) + 1u;
        if (reach && o < best)
            best = o;
    }
    if (best == UINT64_MAX)
        cancel(sh, &sh->frt_ev);
    else
        post(sh, &sh->frt_ev, edge_at(sh->frt_now, best, p));
}

static uint64_t wdt_period(const rl_sh7604 *sh) { return (uint64_t)wdt_div[sh->wtcsr & 7u] * sh->ratio; }

static void wdt_overflow(rl_sh7604 *sh)
{
    if (!(sh->wtcsr & WTCSR_WT)) {
        sh->wtcsr |= WTCSR_OVF;
        return;
    }
    sh->rstcsr |= RSTCSR_WOVF;
    sh->wtcnt = 0;
    sh->wtcsr = 0x18;
    if (sh->rstcsr & RSTCSR_RSTE && sh->bus.reset)
        sh->bus.reset(sh->bus.opaque, (sh->rstcsr & RSTCSR_RSTS) != 0);
}

static void wdt_catch(rl_sh7604 *sh, uint64_t now)
{
    if (now <= sh->wdt_now)
        return;
    if (!(sh->wtcsr & WTCSR_TME)) {
        sh->wdt_now = now;
        return;
    }
    uint64_t p = wdt_period(sh);
    uint64_t n = edges(sh->wdt_now, now, p);
    uint64_t to_ovf = 256u - sh->wtcnt;
    if (n < to_ovf) {
        sh->wtcnt = (uint8_t)(sh->wtcnt + n);
        sh->wdt_now = now;
        return;
    }
    sh->wdt_now = edge_at(sh->wdt_now, to_ovf, p);
    sh->wtcnt = 0;
    wdt_overflow(sh);
    if (sh->wtcsr & WTCSR_TME) {
        n = edges(sh->wdt_now, now, p);
        sh->wtcnt = (uint8_t)n;
    }
    sh->wdt_now = now;
}

static void wdt_plan(rl_sh7604 *sh)
{
    bool want = sh->wtcsr & WTCSR_TME && (sh->wtcsr & WTCSR_WT || !(sh->wtcsr & WTCSR_OVF));
    if (!want) {
        cancel(sh, &sh->wdt_ev);
        return;
    }
    post(sh, &sh->wdt_ev, edge_at(sh->wdt_now, 256u - sh->wtcnt, wdt_period(sh)));
}

static void div_finish(rl_sh7604 *sh)
{
    if (!sh->busy)
        return;
    sh->busy = false;
    sh->dvdnth = sh->res_h;
    sh->dvdntl = sh->res_l;
    if (sh->res_ovf)
        sh->dvcr |= DVCR_OVF;
    cancel(sh, &sh->div_ev);
}

static void div_start(rl_sh7604 *sh, uint64_t now)
{
    int64_t dividend = (int64_t)((uint64_t)sh->dvdnth << 32 | sh->dvdntl);
    int32_t divisor = (int32_t)sh->dvsr;
    bool ovf = divisor == 0 || (dividend == INT64_MIN && divisor == -1);
    int64_t q = 0, r = 0;
    if (!ovf) {
        q = dividend / divisor;
        r = dividend % divisor;
        ovf = q > INT32_MAX || q < INT32_MIN;
    }
    sh->res_ovf = ovf;
    if (!ovf) {
        sh->res_h = (uint32_t)r;
        sh->res_l = (uint32_t)q;
    } else {
        sh->res_h = sh->dvdnth;
        bool negative = (dividend < 0) != (divisor < 0);
        sh->res_l = sh->dvcr & DVCR_OVFIE ? sh->dvdntl : negative ? 0x80000000u : 0x7FFFFFFFu;
    }
    sh->busy = true;
    sh->done = now + (uint64_t)(ovf ? DIV_OVF_TICKS : DIV_TICKS) * sh->ratio;
    post(sh, &sh->div_ev, sh->done);
}

static void div_catch(rl_sh7604 *sh, uint64_t now)
{
    if (sh->busy && now >= sh->done)
        div_finish(sh);
}

static void div_wait(rl_sh7604 *sh, uint64_t now)
{
    if (!sh->busy)
        return;
    if (now < sh->done) {
        uint64_t ticks = sh->done - now;
        sh->div_stall_ticks += ticks;
        rl_sched *s = sched_of(sh);
        rl_sched_cpu *k = s ? rl_sched_current(s) : NULL;
        if (k)
            rl_sched_stall(k, (ticks + sh->ratio - 1u) / sh->ratio);
    }
    div_finish(sh);
}

static uint32_t dma_size(uint32_t chcr) { return 1u << (chcr >> 10 & 3u); }

static uint32_t dma_units_left(const rl_sh7604_dma *d)
{
    uint32_t t = d->tcr & 0xFFFFFFu;
    uint64_t n = t ? t : 0x1000000u;
    if ((d->chcr >> 10 & 3u) == 3u)
        n = (n + 3u) / 4u;
    return (uint32_t)n;
}

static bool dma_enabled(const rl_sh7604 *sh, const rl_sh7604_dma *d)
{
    return (d->chcr & (CHCR_DE | CHCR_TE)) == CHCR_DE && (sh->dmaor & (DMAOR_DME | DMAOR_NMIF | DMAOR_AE)) == DMAOR_DME;
}

static bool dma_requested(const rl_sh7604_dma *d)
{
    if (d->chcr & CHCR_AR)
        return true;
    if ((d->drcr & 3u) != 0)
        return false;
    if (d->chcr & CHCR_DS)
        return d->granted != 0;
    return d->dreq;
}

static bool dma_ready(const rl_sh7604 *sh, uint32_t ch) { return dma_enabled(sh, &sh->dma[ch]) && dma_requested(&sh->dma[ch]); }

static uint64_t dma_unit_ticks(const rl_sh7604 *sh, const rl_sh7604_dma *d)
{
    uint64_t access = sh->dma_access_ticks ? sh->dma_access_ticks : sh->ratio;
    uint32_t ts = d->chcr >> 10 & 3u;
    uint32_t n = ts == 3u ? 8u : (d->chcr & CHCR_TA) ? 1u : 2u;
    return access * n;
}

static uint32_t step_addr(uint32_t a, uint32_t mode, uint32_t size)
{
    if (mode == 1u)
        return a + size;
    if (mode == 2u)
        return a - size;
    return a;
}

static uint32_t bus_read(rl_sh7604 *sh, uint32_t a, uint32_t size)
{
    return sh->bus.read ? sh->bus.read(sh->bus.opaque, a, size) : 0;
}

static void bus_write(rl_sh7604 *sh, uint32_t a, uint32_t size, uint32_t v)
{
    if (sh->bus.write)
        sh->bus.write(sh->bus.opaque, a, size, v);
}

static bool dma_unit(rl_sh7604 *sh, uint32_t ch)
{
    rl_sh7604_dma *d = &sh->dma[ch];
    uint32_t ts = d->chcr >> 10 & 3u, size = dma_size(d->chcr);
    uint32_t dm = d->chcr >> 14 & 3u, sm = d->chcr >> 12 & 3u;
    uint32_t align = ts == 3u ? 4u : size;
    bool single = (d->chcr & CHCR_TA) && ts != 3u, to_mem = (d->chcr & CHCR_AM) != 0;
    bool check_src = !single || !to_mem, check_dst = !single || to_mem;
    if ((check_src && (d->sar & (align - 1u))) || (check_dst && (d->dar & (align - 1u)))) {
        sh->dmaor |= DMAOR_AE;
        if (sh->bus.dma_error)
            sh->bus.dma_error(sh->bus.opaque, ch);
        return false;
    }
    if (ts == 3u) {
        uint32_t buf[4];
        for (uint32_t i = 0; i < 4; i++)
            buf[i] = bus_read(sh, d->sar + 4u * i, 4);
        for (uint32_t i = 0; i < 4; i++)
            bus_write(sh, dm == 0u ? d->dar : d->dar + 4u * i, 4, buf[i]);
        d->sar += 16u;
        d->dar = step_addr(d->dar, dm, 16u);
        uint32_t t = d->tcr & 0xFFFFFFu;
        d->tcr = t > 4u ? t - 4u : 0u;
    } else {
        if (single && to_mem) {
            uint32_t v = sh->bus.dack_read ? sh->bus.dack_read(sh->bus.opaque, ch, size) : 0;
            bus_write(sh, d->dar, size, v);
            d->dar = step_addr(d->dar, dm, size);
        } else if (single) {
            uint32_t v = bus_read(sh, d->sar, size);
            if (sh->bus.dack_write)
                sh->bus.dack_write(sh->bus.opaque, ch, size, v);
            d->sar = step_addr(d->sar, sm, size);
        } else {
            uint32_t v = bus_read(sh, d->sar, size);
            bus_write(sh, d->dar, size, v);
            d->sar = step_addr(d->sar, sm, size);
            d->dar = step_addr(d->dar, dm, size);
        }
        d->tcr = (d->tcr - 1u) & 0xFFFFFFu;
    }
    if ((d->chcr & CHCR_DS) && d->granted && d->granted != UINT32_MAX)
        d->granted--;
    if (d->tcr == 0) {
        d->chcr |= CHCR_TE;
        d->granted = 0;
    }
    return true;
}

static int dma_pick(rl_sh7604 *sh)
{
    bool r0 = dma_ready(sh, 0), r1 = dma_ready(sh, 1);
    if (!r0 && !r1)
        return -1;
    if (r0 != r1)
        return r0 ? 0 : 1;
    if (!(sh->dmaor & DMAOR_PR))
        return 0;
    return (int)sh->rr_next;
}

static void dma_catch(rl_sh7604 *sh, uint64_t now)
{
    for (;;) {
        int ch = dma_pick(sh);
        if (ch < 0) {
            if (now > sh->dma_now)
                sh->dma_now = now;
            return;
        }
        uint64_t dur = dma_unit_ticks(sh, &sh->dma[ch]);
        if (sh->dma_now + dur > now)
            return;
        sh->dma_now += dur;
        if (!dma_unit(sh, (uint32_t)ch))
            continue;
        bool burst = (sh->dma[ch].chcr & CHCR_TB) && dma_ready(sh, (uint32_t)ch);
        if (!burst)
            sh->rr_next = (uint32_t)ch ^ 1u;
        else
            sh->rr_next = (uint32_t)ch;
    }
}

static void dma_plan(rl_sh7604 *sh)
{
    uint64_t best = UINT64_MAX;
    for (uint32_t ch = 0; ch < 2; ch++) {
        if (!dma_ready(sh, ch))
            continue;
        const rl_sh7604_dma *d = &sh->dma[ch];
        uint64_t units = dma_units_left(d);
        if ((d->chcr & CHCR_DS) && d->granted != UINT32_MAX && d->granted < units)
            units = d->granted;
        uint64_t t = sh->dma_now + units * dma_unit_ticks(sh, d);
        if (t < best)
            best = t;
    }
    if (best == UINT64_MAX)
        cancel(sh, &sh->dma_ev);
    else
        post(sh, &sh->dma_ev, best);
}

static void dma_kick(rl_sh7604 *sh, uint64_t now)
{
    if (!dma_ready(sh, 0) && !dma_ready(sh, 1))
        return;
    if (sh->dma_now < now)
        sh->dma_now = now;
}

static uint32_t source_level(const rl_sh7604 *sh, uint32_t src)
{
    switch (src) {
    case RL_SH7604_SRC_DIVU:
        return sh->ipra >> 12 & 15u;
    case RL_SH7604_SRC_DMA0:
    case RL_SH7604_SRC_DMA1:
        return sh->ipra >> 8 & 15u;
    case RL_SH7604_SRC_WDT:
    case RL_SH7604_SRC_REF:
        return sh->ipra >> 4 & 15u;
    case RL_SH7604_SRC_SCI_ERI:
    case RL_SH7604_SRC_SCI_RXI:
    case RL_SH7604_SRC_SCI_TXI:
    case RL_SH7604_SRC_SCI_TEI:
        return sh->iprb >> 12 & 15u;
    default:
        return sh->iprb >> 8 & 15u;
    }
}

static uint32_t source_vector(const rl_sh7604 *sh, uint32_t src)
{
    switch (src) {
    case RL_SH7604_SRC_DIVU:
        return sh->vcrdiv & 0x7Fu;
    case RL_SH7604_SRC_DMA0:
        return sh->dma[0].vcr & 0xFFu;
    case RL_SH7604_SRC_DMA1:
        return sh->dma[1].vcr & 0xFFu;
    case RL_SH7604_SRC_WDT:
        return sh->vcrwdt >> 8 & 0x7Fu;
    case RL_SH7604_SRC_REF:
        return sh->vcrwdt & 0x7Fu;
    case RL_SH7604_SRC_SCI_ERI:
        return sh->vcra >> 8 & 0x7Fu;
    case RL_SH7604_SRC_SCI_RXI:
        return sh->vcra & 0x7Fu;
    case RL_SH7604_SRC_SCI_TXI:
        return sh->vcrb >> 8 & 0x7Fu;
    case RL_SH7604_SRC_SCI_TEI:
        return sh->vcrb & 0x7Fu;
    case RL_SH7604_SRC_FRT_ICI:
        return sh->vcrc >> 8 & 0x7Fu;
    case RL_SH7604_SRC_FRT_OCI:
        return sh->vcrc & 0x7Fu;
    default:
        return sh->vcrd >> 8 & 0x7Fu;
    }
}

uint32_t rl_sh7604_pending(const rl_sh7604 *sh)
{
    uint32_t p = 0;
    uint8_t ssr = sh->sci[4], scr = sh->sci[2];
    if (sh->dvcr & DVCR_OVF && sh->dvcr & DVCR_OVFIE)
        p |= 1u << RL_SH7604_SRC_DIVU;
    for (uint32_t ch = 0; ch < 2; ch++)
        if ((sh->dma[ch].chcr & (CHCR_TE | CHCR_IE)) == (CHCR_TE | CHCR_IE))
            p |= 1u << (RL_SH7604_SRC_DMA0 + ch);
    if (sh->wtcsr & WTCSR_OVF && !(sh->wtcsr & WTCSR_WT))
        p |= 1u << RL_SH7604_SRC_WDT;
    if ((sh->bsc[4] & 0xC0u) == 0xC0u)
        p |= 1u << RL_SH7604_SRC_REF;
    if (scr & 0x40u && ssr & 0x38u)
        p |= 1u << RL_SH7604_SRC_SCI_ERI;
    if (scr & 0x40u && ssr & 0x40u)
        p |= 1u << RL_SH7604_SRC_SCI_RXI;
    if (scr & 0x80u && ssr & 0x80u)
        p |= 1u << RL_SH7604_SRC_SCI_TXI;
    if (scr & 0x04u && ssr & 0x04u)
        p |= 1u << RL_SH7604_SRC_SCI_TEI;
    if (sh->ftcsr & FTCSR_ICF && sh->tier & TIER_ICIE)
        p |= 1u << RL_SH7604_SRC_FRT_ICI;
    if ((sh->ftcsr & FTCSR_OCFA && sh->tier & TIER_OCIAE) || (sh->ftcsr & FTCSR_OCFB && sh->tier & TIER_OCIBE))
        p |= 1u << RL_SH7604_SRC_FRT_OCI;
    if (sh->ftcsr & FTCSR_OVF && sh->tier & TIER_OVIE)
        p |= 1u << RL_SH7604_SRC_FRT_OVI;
    return p;
}

static int best_source(const rl_sh7604 *sh, uint32_t *level)
{
    uint32_t p = rl_sh7604_pending(sh), lv = 0;
    int best = -1;
    for (uint32_t s = 0; s < RL_SH7604_SOURCES; s++) {
        if (!(p & 1u << s))
            continue;
        uint32_t l = source_level(sh, s);
        if (l > lv) {
            lv = l;
            best = (int)s;
        }
    }
    *level = lv;
    return best;
}

uint32_t rl_sh7604_level(const rl_sh7604 *sh)
{
    uint32_t lv;
    (void)best_source(sh, &lv);
    return sh->irl > lv ? sh->irl : lv;
}

uint32_t rl_sh7604_ack(rl_sh7604 *sh, uint32_t level)
{
    if (level >= 16u)
        return RL_SH_VEC_NMI;
    if (sh->irl && sh->irl >= level) {
        if (sh->icr & ICR_VECMD && sh->bus.irl_vector)
            return sh->bus.irl_vector(sh->bus.opaque, sh->irl) & 0x7Fu;
        return 64u + sh->irl / 2u;
    }
    uint32_t lv;
    int s = best_source(sh, &lv);
    return s >= 0 ? source_vector(sh, (uint32_t)s) : 64u + level / 2u;
}

static void irq_update(rl_sh7604 *sh)
{
    uint32_t lv = rl_sh7604_level(sh);
    if (lv == sh->out_level)
        return;
    sh->out_level = lv;
    if (sh->cpu)
        rl_sh_irq(sh->cpu, lv);
    if (sh->bus.irq_out)
        sh->bus.irq_out(sh->bus.opaque, lv);
}

static void plan(rl_sh7604 *sh)
{
    frt_plan(sh);
    wdt_plan(sh);
    dma_plan(sh);
    irq_update(sh);
}

void rl_sh7604_catch_up(rl_sh7604 *sh, uint64_t now)
{
    frt_catch(sh, now);
    wdt_catch(sh, now);
    div_catch(sh, now);
    dma_catch(sh, now);
    plan(sh);
}

static uint8_t sci_read(rl_sh7604 *sh, uint32_t o)
{
    if (o == O_SSR)
        sh->ssr_read = sh->sci[4];
    return sh->sci[o];
}

static void sci_write(rl_sh7604 *sh, uint32_t o, uint8_t v)
{
    if (o == O_SSR) {
        uint8_t clear = (uint8_t)(sh->ssr_read & ~v & 0xF8u);
        sh->sci[4] = (uint8_t)((sh->sci[4] & ~clear & 0xFEu) | (v & 1u));
        sh->ssr_read &= (uint8_t)~clear;
    } else if (o != 5u) {
        sh->sci[o] = v;
    }
}

static uint8_t frt_read(rl_sh7604 *sh, uint32_t o)
{
    uint16_t ocr = sh->tocr & TOCR_OCRS ? sh->ocrb : sh->ocra;
    switch (o) {
    case O_TIER:
        return (uint8_t)((sh->tier & 0x8Eu) | 1u);
    case O_FTCSR:
        sh->ftcsr_read = sh->ftcsr;
        return sh->ftcsr;
    case O_FRCH:
        sh->temp = (uint8_t)sh->frc;
        return (uint8_t)(sh->frc >> 8);
    case O_FRCL:
        return sh->temp;
    case O_OCRH:
        return (uint8_t)(ocr >> 8);
    case O_OCRL:
        return (uint8_t)ocr;
    case O_TCR:
        return (uint8_t)(sh->tcr & 0x83u);
    case O_TOCR:
        return (uint8_t)((sh->tocr & 0x13u) | 0xE0u);
    case O_FICRH:
        sh->temp = (uint8_t)sh->ficr;
        return (uint8_t)(sh->ficr >> 8);
    case O_FICRL:
        return sh->temp;
    default:
        return 0;
    }
}

static void frt_write(rl_sh7604 *sh, uint32_t o, uint8_t v)
{
    switch (o) {
    case O_TIER:
        sh->tier = (uint8_t)((v & 0x8Eu) | 1u);
        break;
    case O_FTCSR: {
        uint8_t clear = (uint8_t)(sh->ftcsr_read & ~v & 0x8Eu);
        sh->ftcsr = (uint8_t)((sh->ftcsr & ~clear & 0x8Eu) | (v & FTCSR_CCLRA));
        sh->ftcsr_read &= (uint8_t)~clear;
        break;
    }
    case O_FRCH:
    case O_OCRH:
    case O_FICRH:
        sh->temp = v;
        break;
    case O_FRCL:
        sh->frc = (uint16_t)(sh->temp << 8 | v);
        break;
    case O_OCRL:
        if (sh->tocr & TOCR_OCRS)
            sh->ocrb = (uint16_t)(sh->temp << 8 | v);
        else
            sh->ocra = (uint16_t)(sh->temp << 8 | v);
        break;
    case O_TCR:
        sh->tcr = (uint8_t)(v & 0x83u);
        break;
    case O_TOCR:
        sh->tocr = (uint8_t)((v & 0x13u) | 0xE0u);
        break;
    default:
        break;
    }
}

static uint8_t wdt_read(rl_sh7604 *sh, uint32_t o)
{
    switch (o) {
    case O_WTCSR:
        sh->wtcsr_read = sh->wtcsr;
        return (uint8_t)(sh->wtcsr | 0x18u);
    case O_WTCNT:
        return sh->wtcnt;
    case O_RSTCSR:
        sh->rstcsr_read = sh->rstcsr;
        return (uint8_t)(sh->rstcsr | 0x1Fu);
    default:
        return 0xFF;
    }
}

static void wdt_write16(rl_sh7604 *sh, uint32_t o, uint16_t v, uint64_t now)
{
    uint8_t hi = (uint8_t)(v >> 8), lo = (uint8_t)v;
    if (o == O_WTCSR && hi == 0x5Au) {
        sh->wtcnt = lo;
        sh->wdt_now = now;
    } else if (o == O_WTCSR && hi == 0xA5u) {
        bool clear = sh->wtcsr_read & WTCSR_OVF && !(lo & WTCSR_OVF);
        uint8_t ovf = clear ? 0 : sh->wtcsr & WTCSR_OVF;
        sh->wtcsr = (uint8_t)(ovf | (lo & 0x67u) | 0x18u);
        if (clear)
            sh->wtcsr_read &= (uint8_t)~WTCSR_OVF;
        if (!(sh->wtcsr & WTCSR_TME))
            sh->wtcnt = 0;
        sh->wdt_now = now;
    } else if (o == O_RSTW && hi == 0xA5u && lo == 0) {
        if (sh->rstcsr_read & RSTCSR_WOVF) {
            sh->rstcsr &= (uint8_t)~RSTCSR_WOVF;
            sh->rstcsr_read &= (uint8_t)~RSTCSR_WOVF;
        }
    } else if (o == O_RSTW && hi == 0x5Au) {
        sh->rstcsr = (uint8_t)((sh->rstcsr & RSTCSR_WOVF) | (lo & 0x60u) | 0x1Fu);
    }
}

static void ccr_write(rl_sh7604 *sh, uint8_t v)
{
    if (v & CCR_CP) {
        memset(sh->cache.valid, 0, sizeof sh->cache.valid);
        memset(sh->cache.lru, 0, sizeof sh->cache.lru);
    }
    sh->ccr = (uint8_t)(v & 0xCFu);
}

static uint8_t read8(rl_sh7604 *sh, uint32_t o)
{
    if (o < 0x06u)
        return sci_read(sh, o);
    if (o >= O_TIER && o <= O_FICRL)
        return frt_read(sh, o);
    if (o == O_DRCR0 || o == O_DRCR1)
        return sh->dma[o - O_DRCR0].drcr;
    if (o >= O_WTCSR && o <= O_RSTCSR)
        return wdt_read(sh, o);
    if (o == O_SBYCR)
        return sh->sbycr;
    if (o == O_CCR)
        return sh->ccr;
    if (o >= O_UBC && o < O_UBC + 64u)
        return sh->ubc[o - O_UBC];
    return 0;
}

static void write8(rl_sh7604 *sh, uint32_t o, uint8_t v)
{
    if (o < 0x06u)
        sci_write(sh, o, v);
    else if (o >= O_TIER && o <= O_FICRL)
        frt_write(sh, o, v);
    else if (o == O_DRCR0 || o == O_DRCR1)
        sh->dma[o - O_DRCR0].drcr = (uint8_t)(v & 3u);
    else if (o == O_SBYCR)
        sh->sbycr = (uint8_t)((v & 0xDFu) | 0x20u);
    else if (o == O_CCR)
        ccr_write(sh, v);
    else if (o >= O_UBC && o < O_UBC + 64u)
        sh->ubc[o - O_UBC] = v;
}

static bool is_word_reg(uint32_t o)
{
    return (o >= O_IPRB && o < O_VCRD + 2u) || (o >= O_ICR && o < O_VCRWDT + 2u);
}

static uint16_t *word_reg(rl_sh7604 *sh, uint32_t o, uint16_t *mask)
{
    switch (o & ~1u) {
    case O_IPRB:
        *mask = 0xFF00u;
        return &sh->iprb;
    case O_VCRA:
        *mask = 0x7F7Fu;
        return &sh->vcra;
    case O_VCRB:
        *mask = 0x7F7Fu;
        return &sh->vcrb;
    case O_VCRC:
        *mask = 0x7F7Fu;
        return &sh->vcrc;
    case O_VCRD:
        *mask = 0x7F00u;
        return &sh->vcrd;
    case O_ICR:
        *mask = ICR_NMIE | ICR_VECMD;
        return &sh->icr;
    case O_IPRA:
        *mask = 0xFFF0u;
        return &sh->ipra;
    default:
        *mask = 0x7F7Fu;
        return &sh->vcrwdt;
    }
}

static uint16_t read16(rl_sh7604 *sh, uint32_t o)
{
    uint16_t m;
    uint16_t v = *word_reg(sh, o, &m);
    if ((o & ~1u) == O_ICR)
        v = (uint16_t)((v & ~ICR_NMIL) | (sh->nmi_pin ? ICR_NMIL : 0));
    return v;
}

static void write16(rl_sh7604 *sh, uint32_t o, uint16_t v)
{
    uint16_t m;
    uint16_t *r = word_reg(sh, o, &m);
    *r = (uint16_t)((*r & ~m) | (v & m));
}

static uint32_t *long_reg(rl_sh7604 *sh, uint32_t o)
{
    if (o >= O_DMA && o < O_DMA + 0x20u) {
        rl_sh7604_dma *d = &sh->dma[(o - O_DMA) >> 4];
        switch (o & 0xCu) {
        case 0x0u:
            return &d->sar;
        case 0x4u:
            return &d->dar;
        case 0x8u:
            return &d->tcr;
        default:
            return &d->chcr;
        }
    }
    if (o == 0x1A0u)
        return &sh->dma[0].vcr;
    if (o == 0x1A8u)
        return &sh->dma[1].vcr;
    if (o == O_DMAOR)
        return &sh->dmaor;
    return NULL;
}

static uint32_t read32(rl_sh7604 *sh, uint32_t o, uint64_t now)
{
    if (o >= O_DIVU && o < O_DIVU + 0x18u) {
        div_wait(sh, now);
        switch (o - O_DIVU) {
        case 0x00:
            return sh->dvsr;
        case 0x04:
        case 0x14:
            return sh->dvdntl;
        case 0x08:
            return sh->dvcr;
        case 0x0C:
            return sh->vcrdiv;
        default:
            return sh->dvdnth;
        }
    }
    if (o >= O_BSC) {
        uint32_t i = (o - O_BSC) >> 2;
        if (i >= 7u)
            return 0;
        uint16_t v = sh->bsc[i];
        if (i == 0)
            v = (uint16_t)((v & 0x7FFFu) | (sh->slave ? 0x8000u : 0));
        return v;
    }
    uint32_t *r = long_reg(sh, o);
    if (!r)
        return 0;
    if (o >= O_DMA && o < O_DMA + 0x20u && (o & 0xCu) == 0xCu)
        sh->dma[(o - O_DMA) >> 4].te_read = sh->dma[(o - O_DMA) >> 4].chcr;
    if (o == O_DMAOR)
        sh->dmaor_read = sh->dmaor;
    if (o >= O_DMA && o < O_DMA + 0x20u && (o & 0xCu) == 0x8u)
        return *r & 0xFFFFFFu;
    return *r;
}

static void write_div(rl_sh7604 *sh, uint32_t reg, uint32_t size, uint32_t sub, uint32_t v, uint64_t now)
{
    div_wait(sh, now);
    bool narrow = reg == 0x08u || reg == 0x0Cu;
    if (size != 4u && !(narrow && size == 2u && sub == 2u))
        return;
    switch (reg) {
    case 0x00:
        sh->dvsr = v;
        break;
    case 0x04:
        sh->dvdntl = v;
        sh->dvdnth = (uint32_t)((int32_t)v >> 31);
        div_start(sh, now);
        break;
    case 0x08:
        sh->dvcr = v & 3u;
        break;
    case 0x0C:
        sh->vcrdiv = v & 0x7Fu;
        break;
    case 0x10:
        sh->dvdnth = v;
        break;
    case 0x14:
        sh->dvdntl = v;
        div_start(sh, now);
        break;
    default:
        break;
    }
}

static const uint16_t bsc_mask[7] = {0x1FF7u, 0xFFFFu, 0xFFFFu, 0xFFFFu, 0x00F8u, 0x00FFu, 0x00FFu};

static void write32(rl_sh7604 *sh, uint32_t o, uint32_t size, uint32_t sub, uint32_t v, uint64_t now)
{
    if (o >= O_DIVU && o < O_DIVU + 0x18u) {
        write_div(sh, o - O_DIVU, size, sub, v, now);
        return;
    }
    if (o >= O_BSC) {
        uint32_t i = (o - O_BSC) >> 2;
        if (size != 4u || i >= 7u || v >> 16 != 0xA55Au)
            return;
        if (i == 4u) {
            uint16_t clear = (uint16_t)(sh->bsc[4] & 0x80u & ~v);
            sh->bsc[4] = (uint16_t)((sh->bsc[4] & 0x80u & ~clear) | (v & 0x78u));
            return;
        }
        sh->bsc[i] = (uint16_t)(v & bsc_mask[i]);
        return;
    }
    uint32_t *r = long_reg(sh, o);
    if (!r || size != 4u)
        return;
    if (o >= O_DMA && o < O_DMA + 0x20u) {
        rl_sh7604_dma *d = &sh->dma[(o - O_DMA) >> 4];
        switch (o & 0xCu) {
        case 0x8u:
            d->tcr = v & 0xFFFFFFu;
            break;
        case 0xCu: {
            uint32_t clear = d->te_read & ~v & CHCR_TE;
            d->chcr = (d->chcr & CHCR_TE & ~clear) | (v & 0xFFFDu);
            d->te_read &= ~clear;
            break;
        }
        default:
            *r = v;
            break;
        }
    } else if (o == O_DMAOR) {
        uint32_t clear = sh->dmaor_read & ~v & (DMAOR_AE | DMAOR_NMIF);
        sh->dmaor = (sh->dmaor & (DMAOR_AE | DMAOR_NMIF) & ~clear) | (v & (DMAOR_PR | DMAOR_DME));
        sh->dmaor_read &= ~clear;
    } else {
        *r = v & 0xFFu;
    }
    dma_kick(sh, now);
}

static uint64_t reg_read(rl_sh7604 *sh, uint32_t o, uint32_t size, uint64_t now)
{
    if (o >= O_DIVU && (o < O_UBC || o >= O_DMA)) {
        uint32_t v = read32(sh, o & ~3u, now);
        uint32_t sub = o & 3u;
        if (size == 4u)
            return v;
        return v >> (8u * (4u - size - sub)) & (size == 2u ? 0xFFFFu : 0xFFu);
    }
    if (is_word_reg(o)) {
        if (size == 4u)
            return (uint64_t)read16(sh, o) << 16 | read16(sh, o + 2u);
        uint16_t v = read16(sh, o);
        return size == 2u ? v : (o & 1u) ? (v & 0xFFu) : (uint64_t)(v >> 8);
    }
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++)
        v = v << 8 | read8(sh, o + i);
    return v;
}

static void reg_write(rl_sh7604 *sh, uint32_t o, uint32_t size, uint32_t v, uint64_t now)
{
    if (o >= O_DIVU && (o < O_UBC || o >= O_DMA)) {
        write32(sh, o & ~3u, size, o & 3u, v, now);
        return;
    }
    if (o == O_WTCSR || o == O_RSTW) {
        if (size == 2u)
            wdt_write16(sh, o, (uint16_t)v, now);
        return;
    }
    if (o >= O_WTCSR && o <= O_RSTCSR)
        return;
    if (is_word_reg(o)) {
        if (size == 4u) {
            write16(sh, o, (uint16_t)(v >> 16));
            write16(sh, o + 2u, (uint16_t)v);
        } else if (size == 2u) {
            write16(sh, o, (uint16_t)v);
        } else {
            uint16_t cur = read16(sh, o);
            write16(sh, o, (o & 1u) ? (uint16_t)((cur & 0xFF00u) | (v & 0xFFu)) : (uint16_t)((cur & 0xFFu) | (v & 0xFFu) << 8));
        }
        return;
    }
    for (uint32_t i = 0; i < size; i++)
        write8(sh, o + i, (uint8_t)(v >> (8u * (size - 1u - i))));
}

static uint32_t aa_read(const rl_sh7604 *sh, uint32_t a)
{
    uint32_t e = a >> 4 & 63u, w = sh->ccr >> 6 & 3u;
    return (sh->cache.tag[w][e] & 0x1FFFFC00u) | (uint32_t)(sh->cache.lru[e] & 63u) << 4 | (sh->cache.valid[w][e] ? 4u : 0);
}

static void aa_write(rl_sh7604 *sh, uint32_t a, uint32_t v)
{
    uint32_t e = a >> 4 & 63u, w = sh->ccr >> 6 & 3u;
    sh->cache.tag[w][e] = a & 0x1FFFFC00u;
    sh->cache.valid[w][e] = (a & 4u) ? 1 : 0;
    sh->cache.lru[e] = (uint8_t)(v >> 4 & 63u);
}

static void purge_line(rl_sh7604 *sh, uint32_t a)
{
    uint32_t e = a >> 4 & 63u, tag = a & 0x1FFFFC00u;
    for (uint32_t w = 0; w < 4; w++)
        if (sh->cache.valid[w][e] && sh->cache.tag[w][e] == tag)
            sh->cache.valid[w][e] = 0;
}

uint64_t rl_sh7604_read(rl_sh7604 *sh, uint64_t addr, uint32_t size, uint64_t now)
{
    rl_sh7604_catch_up(sh, now);
    uint32_t a = (uint32_t)addr;
    uint64_t v = 0;
    if (addr >= RL_SH7604_REGS)
        v = reg_read(sh, a - (uint32_t)RL_SH7604_REGS, size, now);
    else if (addr >= RL_SH7604_DATA_ARRAY && addr < RL_SH7604_DATA_ARRAY + RL_SH7604_REGION_SIZE) {
        for (uint32_t i = 0; i < size; i++)
            v = v << 8 | sh->cache.data[(a + i) & 0xFFFu];
    } else if (addr >= RL_SH7604_ADDRESS_ARRAY && addr < RL_SH7604_ADDRESS_ARRAY + RL_SH7604_REGION_SIZE) {
        v = size == 4u ? aa_read(sh, a) : 0;
    }
    plan(sh);
    return v;
}

void rl_sh7604_write(rl_sh7604 *sh, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    rl_sh7604_catch_up(sh, now);
    uint32_t a = (uint32_t)addr, v = (uint32_t)value;
    if (addr >= RL_SH7604_REGS)
        reg_write(sh, a - (uint32_t)RL_SH7604_REGS, size, v, now);
    else if (addr >= RL_SH7604_DATA_ARRAY && addr < RL_SH7604_DATA_ARRAY + RL_SH7604_REGION_SIZE) {
        for (uint32_t i = 0; i < size; i++)
            sh->cache.data[(a + i) & 0xFFFu] = (uint8_t)(v >> (8u * (size - 1u - i)));
    } else if (addr >= RL_SH7604_ADDRESS_ARRAY && addr < RL_SH7604_ADDRESS_ARRAY + RL_SH7604_REGION_SIZE) {
        if (size == 4u)
            aa_write(sh, a, v);
    } else if (addr >= RL_SH7604_PURGE && addr < RL_SH7604_PURGE + RL_SH7604_REGION_SIZE) {
        purge_line(sh, a);
    }
    plan(sh);
}

void rl_sh7604_irl(rl_sh7604 *sh, uint32_t level, uint64_t now)
{
    rl_sh7604_catch_up(sh, now);
    sh->irl = (uint8_t)(level & 15u);
    irq_update(sh);
}

bool rl_sh7604_nmi(rl_sh7604 *sh, bool level, uint64_t now)
{
    rl_sh7604_catch_up(sh, now);
    bool rising = !sh->nmi_pin && level, falling = sh->nmi_pin && !level;
    sh->nmi_pin = level;
    bool edge = (sh->icr & ICR_NMIE) ? rising : falling;
    if (!edge)
        return false;
    sh->dmaor |= DMAOR_NMIF;
    if (sh->cpu)
        rl_sh_nmi(sh->cpu);
    plan(sh);
    return true;
}

void rl_sh7604_fti(rl_sh7604 *sh, bool level, uint64_t now)
{
    rl_sh7604_catch_up(sh, now);
    bool rising = !sh->fti && level, falling = sh->fti && !level;
    sh->fti = level;
    if ((sh->tcr & TCR_IEDG) ? rising : falling) {
        sh->ficr = sh->frc;
        sh->ftcsr |= FTCSR_ICF;
    }
    plan(sh);
}

void rl_sh7604_dreq(rl_sh7604 *sh, uint32_t ch, bool level, uint64_t now)
{
    rl_sh7604_catch_up(sh, now);
    rl_sh7604_dma *d = &sh->dma[ch & 1u];
    bool active = (d->chcr & CHCR_DL) ? level : !level;
    bool edge = active && !d->dreq;
    d->dreq = active;
    if (d->chcr & CHCR_DS && edge && dma_enabled(sh, d))
        d->granted = (d->chcr & CHCR_TB) ? UINT32_MAX : d->granted + 1u;
    dma_kick(sh, now);
    plan(sh);
}

static void dev_catch_up(rl_device *d, uint64_t from, uint64_t to)
{
    (void)from;
    rl_sh7604_catch_up(d->opaque, to);
}

static uint64_t dev_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now) { return rl_sh7604_read(d->opaque, addr, size, now); }

static void dev_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    rl_sh7604_write(d->opaque, addr, size, value, now);
}

static void ev_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    rl_sh7604_catch_up(e->opaque, when);
}

void rl_sh7604_reset(rl_sh7604 *sh, bool power_on)
{
    sh->ipra = sh->iprb = sh->vcra = sh->vcrb = sh->vcrc = sh->vcrd = sh->vcrwdt = 0;
    sh->icr = 0;
    sh->tier = 0x01;
    sh->ftcsr = 0;
    sh->frc = 0;
    sh->ocra = sh->ocrb = 0xFFFF;
    sh->ficr = 0;
    sh->tcr = 0;
    sh->tocr = 0xE0;
    sh->wtcsr = 0x18;
    sh->wtcnt = 0;
    if (power_on)
        sh->rstcsr = 0x1F;
    sh->dvcr = 0;
    sh->busy = false;
    for (uint32_t ch = 0; ch < 2; ch++) {
        sh->dma[ch].chcr = 0;
        sh->dma[ch].drcr = 0;
        sh->dma[ch].granted = 0;
        sh->dma[ch].te_read = 0;
    }
    sh->dmaor = 0;
    sh->rr_next = 1;
    static const uint16_t bsc_init[7] = {0x03F0u, 0x00FCu, 0xAAFFu, 0, 0, 0, 0};
    memcpy(sh->bsc, bsc_init, sizeof bsc_init);
    sh->ccr = 0;
    sh->sbycr = 0x60;
    static const uint8_t sci_init[6] = {0x00, 0xFF, 0x00, 0xFF, 0x84, 0x00};
    memcpy(sh->sci, sci_init, sizeof sci_init);
    memset(sh->ubc, 0, sizeof sh->ubc);
    cancel(sh, &sh->frt_ev);
    cancel(sh, &sh->wdt_ev);
    cancel(sh, &sh->div_ev);
    cancel(sh, &sh->dma_ev);
    irq_update(sh);
}

int rl_sh7604_init(rl_sh7604 *sh, rl_sched *s)
{
    if (!sh->ratio)
        sh->ratio = 1;
    sh->dev = (rl_device){.name = "sh7604", .catch_up = dev_catch_up, .read = dev_read, .write = dev_write, .opaque = sh, .line = RL_LINE_NONE};
    rl_event *evs[4] = {&sh->frt_ev, &sh->wdt_ev, &sh->div_ev, &sh->dma_ev};
    for (uint32_t i = 0; i < 4; i++)
        *evs[i] = (rl_event){.fire = ev_fire, .dev = &sh->dev, .opaque = sh};
    sh->nmi_pin = true;
    sh->out_level = 0;
    if (s && rl_sched_add_device(s, &sh->dev) != 0)
        return -1;
    sh->frt_now = sh->wdt_now = sh->dma_now = sh->dev.now;
    rl_sh7604_reset(sh, true);
    return 0;
}

int rl_sh7604_map(rl_sh7604 *sh, rl_sched *s, uint64_t observers)
{
    uint64_t obs = observers | rl_device_bit(&sh->dev);
    if (rl_sched_map(s, RL_SH7604_REGS, RL_SH7604_REGS_SIZE, &sh->dev, obs) != 0)
        return -1;
    if (rl_sched_map(s, RL_SH7604_PURGE, RL_SH7604_REGION_SIZE, &sh->dev, obs) != 0)
        return -1;
    if (rl_sched_map(s, RL_SH7604_ADDRESS_ARRAY, RL_SH7604_REGION_SIZE, &sh->dev, obs) != 0)
        return -1;
    return rl_sched_map(s, RL_SH7604_DATA_ARRAY, RL_SH7604_REGION_SIZE, &sh->dev, obs);
}

static uint32_t bind_ack(void *opaque, uint32_t level) { return rl_sh7604_ack(opaque, level); }

void rl_sh7604_bind(rl_sh7604 *sh, rl_ctx *c, rl_sh_ints *ints, uint32_t line)
{
    sh->cpu = c;
    if (ints) {
        ints->opaque = sh;
        ints->line = line;
        ints->ack = bind_ack;
    }
    if (c)
        rl_sh_irq(c, sh->out_level);
}
