/**
 * @file spu.c
 * @brief The Cell SPU CPU layer: the descriptor the core allocates contexts
 * from, the channels lifted code reads and writes, the MFC (DMA, list DMA,
 * the atomic commands over a 128-byte reservation service), the mailboxes,
 * the signal registers, the decrementer and the events. Guest-neutral: what
 * a blocked access parks on and where main storage is come in through
 * spu.h's hooks.
 */
#include "spu.h"
#include <relift/finish.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RESV_SLOTS 4096u
#define LINE 128u

static uint64_t g_versions[RESV_SLOTS];
static char g_resv_lock;

static void chan_lock(rl_spu_chan *h)
{
    while (__atomic_test_and_set(&h->lock, __ATOMIC_ACQUIRE)) {
    }
}

static void chan_unlock(rl_spu_chan *h) { __atomic_clear(&h->lock, __ATOMIC_RELEASE); }

static uint64_t *slot_of(uint64_t line) { return &g_versions[(line / LINE) % RESV_SLOTS]; }

static void resv_acquire(void)
{
    while (__atomic_test_and_set(&g_resv_lock, __ATOMIC_ACQUIRE)) {
    }
}

static void resv_release(void) { __atomic_clear(&g_resv_lock, __ATOMIC_RELEASE); }

static uint64_t def_version(void *user, uint64_t line)
{
    (void)user;
    return __atomic_load_n(slot_of(line), __ATOMIC_ACQUIRE);
}

static bool def_commit(void *user, uint64_t line, uint64_t ver, uint8_t *dst, const uint8_t *src)
{
    (void)user;
    resv_acquire();
    uint64_t *s = slot_of(line);
    bool ok = __atomic_load_n(s, __ATOMIC_ACQUIRE) == ver;
    if (ok) {
        memcpy(dst, src, LINE);
        __atomic_add_fetch(s, 1, __ATOMIC_RELEASE);
    }
    resv_release();
    return ok;
}

static void def_touch(void *user, uint64_t ea, uint64_t size)
{
    (void)user;
    if (size == 0)
        return;
    uint64_t first = ea & ~(uint64_t)(LINE - 1), last = (ea + size - 1) & ~(uint64_t)(LINE - 1);
    for (uint64_t l = first;; l += LINE) {
        __atomic_add_fetch(slot_of(l), 1, __ATOMIC_RELEASE);
        if (l == last)
            break;
    }
}

static const rl_spu_resv_ops g_default_resv = { def_version, def_commit, def_touch };

const rl_spu_resv_ops *rl_spu_default_resv(void) { return &g_default_resv; }

static const rl_spu_resv_ops *resv_of(const rl_ctx *c)
{
    return c->ch.ops && c->ch.ops->resv ? c->ch.ops->resv : &g_default_resv;
}

static void *resv_user(const rl_ctx *c) { return c->ch.ops ? c->ch.ops->resv_user : NULL; }

void rl_spu_set_ls(rl_ctx *c, uint8_t *ls) { c->ls = ls; }

void rl_spu_set_ops(rl_ctx *c, const rl_spu_ops *ops, void *user)
{
    c->ch.ops = ops;
    c->ch.user = user;
}

void rl_spu_set_main(rl_ctx *c, uint8_t *main_mem, uint64_t size)
{
    c->ch.main_mem = main_mem;
    c->ch.main_size = size;
}

static uint32_t dec_value(const rl_ctx *c)
{
    const rl_spu_chan *h = &c->ch;
    return h->dec_on ? h->dec_base - (uint32_t)(h->ticks - h->dec_at) : 0;
}

void rl_spu_advance(rl_ctx *c, uint64_t ticks)
{
    uint32_t before = dec_value(c);
    c->ch.ticks += ticks;
    uint32_t after = dec_value(c);
    if (c->ch.dec_on && !(before >> 31) && (after >> 31))
        c->ch.event_latch |= RL_SPU_EVENT_DEC;
}

static uint8_t *map_ea(rl_ctx *c, uint64_t ea, uint32_t size, bool write)
{
    if (c->ch.ops && c->ch.ops->ea_map)
        return c->ch.ops->ea_map(c, ea, size, write);
    if (!c->ch.main_mem || ea > c->ch.main_size || size > c->ch.main_size - ea)
        return NULL;
    return c->ch.main_mem + ea;
}

static bool xfer_ok(uint32_t lsa, uint64_t ea, uint32_t size)
{
    if (size > 16384u)
        return false;
    if ((uint64_t)lsa + size > RL_SPU_LS_SIZE)
        return false;
    if (size >= 16)
        return (size & 15) == 0 && (lsa & 15) == 0 && (ea & 15) == 0;
    if (size == 0)
        return true;
    if (size != 1 && size != 2 && size != 4 && size != 8)
        return false;
    return (lsa & (size - 1)) == 0 && (ea & (size - 1)) == 0 && (lsa & 15) == (ea & 15);
}

static bool xfer(rl_ctx *c, bool get, uint32_t lsa, uint64_t ea, uint32_t size)
{
    if (!c->ls || !xfer_ok(lsa, ea, size))
        return false;
    if (size == 0)
        return true;
    uint8_t *m = map_ea(c, ea, size, !get);
    if (!m)
        return false;
    if (get) {
        memcpy(c->ls + lsa, m, size);
    } else {
        memcpy(m, c->ls + lsa, size);
        resv_of(c)->touch(resv_user(c), ea, size);
    }
    return true;
}

static void list_run(rl_ctx *c, unsigned tag)
{
    rl_spu_chan *h = &c->ch;
    uint32_t bit = 1u << tag;
    uint32_t list = h->stall[tag].list, left = h->stall[tag].left, lsa = h->stall[tag].lsa;
    bool get = h->stall[tag].get;
    uint64_t eah = (uint64_t)h->stall[tag].eah << 32;
    h->stall[tag].on = 0;
    while (left >= 8) {
        if ((uint64_t)list + 8 > RL_SPU_LS_SIZE || (list & 7)) {
            h->dma_faults++;
            break;
        }
        const uint8_t *e = c->ls + list;
        uint32_t w0 = (uint32_t)e[0] << 24 | (uint32_t)e[1] << 16 | (uint32_t)e[2] << 8 | e[3];
        uint32_t eal = (uint32_t)e[4] << 24 | (uint32_t)e[5] << 16 | (uint32_t)e[6] << 8 | e[7];
        uint32_t size = w0 & 0xFFFF;
        bool stall = (w0 >> 31) != 0;
        list += 8;
        left -= 8;
        if (size) {
            if (!xfer(c, get, lsa, eah | eal, size)) {
                h->dma_faults++;
                break;
            }
            lsa += (size + 15) & ~15u;
        }
        if (stall) {
            h->stall[tag].on = 1;
            h->stall[tag].list = list;
            h->stall[tag].left = left;
            h->stall[tag].lsa = lsa;
            h->stall_report |= bit;
            h->tag_pending |= bit;
            h->event_latch |= RL_SPU_EVENT_LIST_STALL;
            return;
        }
    }
    h->tag_pending &= ~bit;
}

static bool atomic_cmd(rl_ctx *c, uint32_t op)
{
    rl_spu_chan *h = &c->ch;
    uint64_t ea = ((uint64_t)h->eah << 32 | h->eal) & ~(uint64_t)(LINE - 1);
    uint32_t lsa = h->lsa & ~(LINE - 1);
    if (!c->ls || (uint64_t)lsa + LINE > RL_SPU_LS_SIZE)
        return false;
    const rl_spu_resv_ops *r = resv_of(c);
    void *u = resv_user(c);
    uint8_t *m = map_ea(c, ea, LINE, op != RL_MFC_GETLLAR);
    if (!m)
        return false;
    switch (op) {
    case RL_MFC_GETLLAR:
        h->resv_ver = r->version(u, ea);
        memcpy(c->ls + lsa, m, LINE);
        h->resv_held = 1;
        h->resv_line = ea;
        h->atomic_stat = RL_MFC_GETLLAR_DONE;
        break;
    case RL_MFC_PUTLLC:
        if (h->resv_held && h->resv_line == ea && r->commit(u, ea, h->resv_ver, m, c->ls + lsa)) {
            h->atomic_stat = 0;
        } else {
            h->atomic_stat = RL_MFC_PUTLLC_FAILED;
            h->event_latch |= RL_SPU_EVENT_LLR_LOST;
        }
        h->resv_held = 0;
        break;
    case RL_MFC_PUTLLUC:
    case RL_MFC_PUTQLLUC:
        memcpy(m, c->ls + lsa, LINE);
        r->touch(u, ea, LINE);
        h->atomic_stat = op == RL_MFC_PUTLLUC ? RL_MFC_PUTLLUC_DONE : RL_MFC_PUTLLUC_DONE;
        break;
    default: return false;
    }
    h->atomic_valid = 1;
    return true;
}

static bool mfc_command(rl_ctx *c, uint32_t cmd)
{
    rl_spu_chan *h = &c->ch;
    uint32_t op = cmd & 0xFFFF;
    h->class_id = cmd >> 16;
    bool ok;
    if (op == RL_MFC_GETLLAR || op == RL_MFC_PUTLLC || op == RL_MFC_PUTLLUC ||
        op == RL_MFC_PUTQLLUC) {
        ok = atomic_cmd(c, op);
    } else {
        uint32_t dir = op & 0xE0;
        bool get = dir == RL_MFC_GET;
        bool put = dir == RL_MFC_PUT;
        if (op == RL_MFC_BARRIER || op == RL_MFC_EIEIO || op == RL_MFC_SYNC) {
            ok = true;
        } else if (!get && !put) {
            ok = false;
        } else if (op & RL_MFC_LIST) {
            unsigned tag = h->tag & 31;
            if (h->stall[tag].on || !c->ls || (uint64_t)h->eal + h->size > RL_SPU_LS_SIZE) {
                ok = false;
            } else {
                h->stall[tag].get = get;
                h->stall[tag].list = h->eal;
                h->stall[tag].left = h->size;
                h->stall[tag].lsa = h->lsa;
                h->stall[tag].eah = h->eah;
                h->tag_pending |= 1u << tag;
                uint32_t faults = h->dma_faults;
                list_run(c, tag);
                ok = h->dma_faults == faults;
            }
        } else {
            ok = xfer(c, get, h->lsa, (uint64_t)h->eah << 32 | h->eal, h->size);
        }
    }
    if (!ok)
        h->dma_faults++;
    return ok;
}

static uint32_t event_status(rl_ctx *c)
{
    const rl_spu_chan *h = &c->ch;
    uint32_t s = h->event_latch | RL_SPU_EVENT_QUEUE_AVAILABLE;
    if (h->in_count)
        s |= RL_SPU_EVENT_IN_MBOX;
    if (!h->out_full)
        s |= RL_SPU_EVENT_OUT_MBOX;
    if (!h->out_intr_full)
        s |= RL_SPU_EVENT_OUT_INTR_MBOX;
    if (h->sig_valid[0])
        s |= RL_SPU_EVENT_SIGNAL1;
    if (h->sig_valid[1])
        s |= RL_SPU_EVENT_SIGNAL2;
    return s;
}

uint32_t rl_spu_event_status(rl_ctx *c)
{
    chan_lock(&c->ch);
    uint32_t s = event_status(c);
    chan_unlock(&c->ch);
    return s;
}

uint32_t rl_spu_ext_cond(rl_ctx *c) { return (rl_spu_event_status(c) & c->ch.event_mask) != 0; }

void rl_spu_set_interrupts(rl_ctx *c, unsigned taken, unsigned enable)
{
    if (taken)
        c->ch.int_enable = enable & 1u;
}

bool rl_spu_in_mbox_write(rl_ctx *c, uint32_t v)
{
    rl_spu_chan *h = &c->ch;
    chan_lock(h);
    bool ok = h->in_count < 4u;
    if (ok)
        h->in_mbox[h->in_count++] = v;
    chan_unlock(h);
    return ok;
}

bool rl_spu_out_mbox_read(rl_ctx *c, uint32_t *v)
{
    rl_spu_chan *h = &c->ch;
    chan_lock(h);
    bool ok = h->out_full != 0;
    if (ok) {
        *v = h->out_mbox;
        h->out_full = 0;
    }
    chan_unlock(h);
    return ok;
}

bool rl_spu_out_intr_mbox_read(rl_ctx *c, uint32_t *v)
{
    rl_spu_chan *h = &c->ch;
    chan_lock(h);
    bool ok = h->out_intr_full != 0;
    if (ok) {
        *v = h->out_intr_mbox;
        h->out_intr_full = 0;
    }
    chan_unlock(h);
    return ok;
}

void rl_spu_signal_write(rl_ctx *c, unsigned which, uint32_t v)
{
    rl_spu_chan *h = &c->ch;
    which &= 1u;
    chan_lock(h);
    h->sig[which] = h->sig_or[which] && h->sig_valid[which] ? h->sig[which] | v : v;
    h->sig_valid[which] = 1;
    chan_unlock(h);
}

void rl_spu_signal_set_or(rl_ctx *c, unsigned which, bool or_mode) { c->ch.sig_or[which & 1u] = or_mode; }

static bool tag_ready(const rl_spu_chan *h)
{
    uint32_t stat = ~h->tag_pending & h->tag_mask;
    switch (h->tag_update) {
    case 1: return true;
    case 2: return stat != 0;
    case 3: return stat == h->tag_mask;
    default: return false;
    }
}

static int try_rdch(rl_ctx *c, unsigned ca, uint32_t *v)
{
    rl_spu_chan *h = &c->ch;
    *v = 0;
    switch (ca) {
    case RL_SPU_RD_EVENT_STAT: *v = event_status(c) & h->event_mask; return *v ? RL_SPU_OK : RL_SPU_WOULD_BLOCK;
    case RL_SPU_RD_SIG_NOTIFY1:
    case RL_SPU_RD_SIG_NOTIFY2: {
        unsigned i = ca == RL_SPU_RD_SIG_NOTIFY2;
        if (!h->sig_valid[i])
            return RL_SPU_WOULD_BLOCK;
        *v = h->sig[i];
        h->sig[i] = 0;
        h->sig_valid[i] = 0;
        return RL_SPU_OK;
    }
    case RL_SPU_RD_DEC: *v = dec_value(c); return RL_SPU_OK;
    case RL_SPU_RD_EVENT_MASK: *v = h->event_mask; return RL_SPU_OK;
    case RL_MFC_RD_TAG_MASK: *v = h->tag_mask; return RL_SPU_OK;
    case RL_SPU_RD_MACH_STAT: *v = h->int_enable << 1; return RL_SPU_OK;
    case RL_SPU_RD_SRR0: *v = c->srr0; return RL_SPU_OK;
    case RL_MFC_RD_TAG_STAT:
        if (!tag_ready(h))
            return RL_SPU_WOULD_BLOCK;
        *v = ~h->tag_pending & h->tag_mask;
        h->tag_update = 0;
        h->event_latch &= ~(uint32_t)RL_SPU_EVENT_TAG_UPDATE;
        return RL_SPU_OK;
    case RL_MFC_RD_LIST_STALL_STAT:
        if (!h->stall_report)
            return RL_SPU_WOULD_BLOCK;
        *v = h->stall_report;
        h->stall_report = 0;
        return RL_SPU_OK;
    case RL_MFC_RD_ATOMIC_STAT:
        if (!h->atomic_valid)
            return RL_SPU_WOULD_BLOCK;
        *v = h->atomic_stat;
        h->atomic_valid = 0;
        return RL_SPU_OK;
    case RL_SPU_RD_IN_MBOX:
        if (!h->in_count)
            return RL_SPU_WOULD_BLOCK;
        *v = h->in_mbox[0];
        memmove(h->in_mbox, h->in_mbox + 1, (h->in_count - 1) * sizeof h->in_mbox[0]);
        h->in_count--;
        return RL_SPU_OK;
    default: return RL_SPU_OK;
    }
}

static int try_wrch(rl_ctx *c, unsigned ca, uint32_t v)
{
    rl_spu_chan *h = &c->ch;
    switch (ca) {
    case RL_SPU_WR_EVENT_MASK: h->event_mask = v; break;
    case RL_SPU_WR_EVENT_ACK: h->event_latch &= ~v; break;
    case RL_SPU_WR_DEC:
        h->dec_base = v;
        h->dec_at = h->ticks;
        h->dec_on = 1;
        break;
    case RL_SPU_WR_SRR0: c->srr0 = v; break;
    case RL_MFC_LSA: h->lsa = v; break;
    case RL_MFC_EAH: h->eah = v; break;
    case RL_MFC_EAL: h->eal = v; break;
    case RL_MFC_SIZE: h->size = v; break;
    case RL_MFC_TAG_ID: h->tag = v & 31u; break;
    case RL_MFC_CMD: mfc_command(c, v); break;
    case RL_MFC_WR_TAG_MASK: h->tag_mask = v; break;
    case RL_MFC_WR_TAG_UPDATE:
        if (v > 2)
            break;
        h->tag_update = v + 1;
        if (tag_ready(h))
            h->event_latch |= RL_SPU_EVENT_TAG_UPDATE;
        break;
    case RL_MFC_WR_LIST_STALL_ACK:
        if (h->stall[v & 31u].on)
            list_run(c, v & 31u);
        break;
    case RL_SPU_WR_OUT_MBOX:
        if (h->out_full)
            return RL_SPU_WOULD_BLOCK;
        h->out_mbox = v;
        h->out_full = 1;
        break;
    case RL_SPU_WR_OUT_INTR_MBOX:
        if (h->out_intr_full)
            return RL_SPU_WOULD_BLOCK;
        h->out_intr_mbox = v;
        h->out_intr_full = 1;
        break;
    default: break;
    }
    return RL_SPU_OK;
}

int rl_spu_try_rdch(rl_ctx *c, unsigned ca, uint32_t *v)
{
    chan_lock(&c->ch);
    int r = try_rdch(c, ca, v);
    chan_unlock(&c->ch);
    return r;
}

int rl_spu_try_wrch(rl_ctx *c, unsigned ca, uint32_t v)
{
    chan_lock(&c->ch);
    int r = try_wrch(c, ca, v);
    chan_unlock(&c->ch);
    return r;
}

rl_u128 rl_spu_rdch(rl_ctx *c, unsigned ca)
{
    uint32_t v;
    c->ch.blocked = 0;
    while (rl_spu_try_rdch(c, ca, &v) == RL_SPU_WOULD_BLOCK) {
        if (!c->ch.ops || !c->ch.ops->wait || c->ch.ops->wait(c, ca)) {
            c->ch.blocked = ca + 1u;
            return 0;
        }
    }
    if (ca == RL_SPU_RD_IN_MBOX && c->ch.ops && c->ch.ops->wrote)
        c->ch.ops->wrote(c, ca);
    return (rl_u128)v << 96;
}

void rl_spu_wrch(rl_ctx *c, unsigned ca, rl_u128 v)
{
    c->ch.blocked = 0;
    while (rl_spu_try_wrch(c, ca, (uint32_t)(v >> 96)) == RL_SPU_WOULD_BLOCK) {
        if (!c->ch.ops || !c->ch.ops->wait || c->ch.ops->wait(c, ca)) {
            c->ch.blocked = ca + 1u;
            return;
        }
    }
    if (c->ch.ops && c->ch.ops->wrote)
        c->ch.ops->wrote(c, ca);
}

static uint32_t rchcnt(rl_ctx *c, unsigned ca)
{
    rl_spu_chan *h = &c->ch;
    switch (ca) {
    case RL_SPU_RD_EVENT_STAT: return (event_status(c) & h->event_mask) != 0;
    case RL_SPU_RD_SIG_NOTIFY1: return h->sig_valid[0];
    case RL_SPU_RD_SIG_NOTIFY2: return h->sig_valid[1];
    case RL_MFC_RD_TAG_STAT: return tag_ready(h);
    case RL_MFC_RD_LIST_STALL_STAT: return h->stall_report != 0;
    case RL_MFC_RD_ATOMIC_STAT: return h->atomic_valid;
    case RL_SPU_RD_IN_MBOX: return h->in_count;
    case RL_SPU_WR_OUT_MBOX: return !h->out_full;
    case RL_SPU_WR_OUT_INTR_MBOX: return !h->out_intr_full;
    case RL_MFC_CMD: return 16;
    default: return 1;
    }
}

uint32_t rl_spu_rchcnt(rl_ctx *c, unsigned ca)
{
    chan_lock(&c->ch);
    uint32_t r = rchcnt(c, ca);
    chan_unlock(&c->ch);
    return r;
}

bool rl_spu_mfc_command(rl_ctx *c, uint32_t cmd)
{
    chan_lock(&c->ch);
    bool ok = mfc_command(c, cmd);
    chan_unlock(&c->ch);
    return ok;
}

void rl_spu_reg_words(const rl_ctx *c, unsigned n, uint32_t w[4])
{
    for (unsigned i = 0; i < 4; i++)
        w[i] = (uint32_t)(c->r[n & 127] >> (96 - 32 * i));
}

void rl_spu_set_reg_words(rl_ctx *c, unsigned n, const uint32_t w[4])
{
    rl_u128 v = 0;
    for (unsigned i = 0; i < 4; i++)
        v = v << 32 | w[i];
    c->r[n & 127] = v;
}

static int deliver(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint32_t insn)
{
    if (c->ch.ops && c->ch.ops->trap)
        return c->ch.ops->trap(c, mem, code, pc, insn);
    rl_stop("spu", "trap 0x%x (word 0x%08x) at local store 0x%05llx with no guest layer to take it", code, insn,
            (unsigned long long)pc);
}

int rl_spu_trap(rl_ctx *c, uint8_t *mem, uint32_t code) { return deliver(c, mem, code, c->pc, 0); }

int rl_spu_guard_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint64_t insn)
{
    c->pc = pc;
    return deliver(c, mem, code, pc, (uint32_t)insn);
}

int rl_spu_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn)
{
    (void)mem;
    c->pc = pc;
    rl_stop("undefined instruction", "unliftable SPU instruction 0x%08x at local store 0x%05llx", (uint32_t)insn,
            (unsigned long long)pc);
}

uint64_t rl_spu_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
    if (deliver(c, mem, 0, c->pc, 0) != RL_OK)
        return RL_PENDING;
    rl_stop("missed code", "SPU transfer to local store 0x%05llx: no lifted code", (unsigned long long)c->pc);
}

uint64_t rl_spu_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    uint64_t site = c->pend.pc;
    c->pend.pc = 0;
    c->pend.code = 0;
    if (deliver(c, mem, 0, c->pc, 0) != RL_OK)
        return RL_PENDING;
    rl_stop("missed code", "SPU transfer from local store 0x%05llx to 0x%05llx: no lifted code", (unsigned long long)site,
            (unsigned long long)c->pc);
}

static void ctx_init(rl_ctx *c) { c->time.budget = INT64_MAX; }

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    snprintf(buf, n, "pc 0x%08llx, srr0 0x%08x, r0 %016llx%016llx", (unsigned long long)c->pc, c->srr0,
             (unsigned long long)(c->r[0] >> 64), (unsigned long long)c->r[0]);
}

static void regs(const rl_ctx *c, char *buf, size_t n)
{
    size_t k = 0;
    for (unsigned i = 0; i < 128 && k < n; i++) {
        int w = snprintf(buf + k, n - k, "r%-3u %016llx%016llx\n", i, (unsigned long long)(c->r[i] >> 64),
                         (unsigned long long)c->r[i]);
        if (w < 0)
            break;
        k += (size_t)w;
    }
    if (k < n)
        snprintf(buf + k, n - k, "pc %08llx  srr0 %08x\n", (unsigned long long)c->pc, c->srr0);
}

static uint64_t call_site(const rl_ctx *c)
{
    (void)c;
    return RL_SITE_NONE;
}

static const rl_cpu_desc g_spu = {
    .name = "spu",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_SPU_COMMON_OFFSET,
    .code_shift = RL_SPU_CODE_SHIFT,
    .big_endian = true,
    .time_offset = offsetof(rl_ctx, time),
    .ctx_init = ctx_init,
    .describe = describe,
    .regs = regs,
    .call_site = call_site,
};

const rl_cpu_desc *rl_spu_cpu(void) { return &g_spu; }