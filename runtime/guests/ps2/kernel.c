/**
 * @file kernel.c
 * @brief The EE kernel's system calls as high-level code, and the IOP side
 * of the SIF command and RPC protocol (ps2.h).
 *
 * A system call takes its number in v1 and its arguments in a0 to a3 and
 * t0 to t3, and gives its result in v0 (sign-extended to 64 bits). The
 * numbers and argument structures are ps2sdk's (ee/kernel/include
 * syscallnr.h and kernel.h); negative numbers are the interrupt-context
 * forms.
 *
 * The SIF: SifSetDma copies each transfer to the IOP's RAM. A transfer to
 * the IOP's command buffer is a command packet (header: size, dest, cid,
 * opt), which the IOP side answers as its sifcmd and sifrpc modules do:
 * INIT_CMD with opt 0 gives the EE's receive buffer, INIT_CMD with opt 1
 * (the EE's SifInitRpc) is answered by SET_SREG(0, 1), RPC_BIND by RPC_END
 * with the server, and RPC_CALL to the fileio server (sid 0x80000001) runs
 * the call and answers by its return data and RPC_END. An answer is
 * delivered as the IOP's SIF0 DMA: the packet lands in the EE's receive
 * buffer and the kernel runs the DMAC channel 5 handlers, once interrupts
 * are enabled, at the end of a system call.
 */
#include "ps2_int.h"

#include <stdio.h>
#include <string.h>

enum {
    SYS_EXIT = 4,
    ADD_INTC_HANDLER = 16,
    REMOVE_INTC_HANDLER = 17,
    ADD_DMAC_HANDLER = 18,
    REMOVE_DMAC_HANDLER = 19,
    ENABLE_INTC = 20,
    DISABLE_INTC = 21,
    ENABLE_DMAC = 22,
    DISABLE_DMAC = 23,
    EXIT_THREAD = 35,
    EXIT_DELETE_THREAD = 36,
    IWAKEUP_THREAD = -52,
    SETUP_THREAD = 60,
    SETUP_HEAP = 61,
    END_OF_HEAP = 62,
    CREATE_SEMA = 64,
    DELETE_SEMA = 65,
    SIGNAL_SEMA = 66,
    ISIGNAL_SEMA = -67,
    POLL_SEMA = 69,
    IPOLL_SEMA = -70,
    WAIT_SEMA = 68,
    FLUSH_CACHE = 100,
    SIF_SET_DMA = 119,
    SIF_SET_DCHAIN = 120,
    SIF_SET_REG = 121,
    SIF_GET_REG = 122,
};

/** @brief Where the IOP's command layer receives: its packet buffer in IOP RAM (any address it would give). */
#define IOP_CMDBUF 0x00001000u
/** @brief The fileio server's receive buffer in IOP RAM. */
#define IOP_FIO_BUF 0x00010000u
/** @brief The fileio server's descriptor in IOP RAM, the server field of RPC_END. */
#define IOP_FIO_SERVER 0x00011000u
/** @brief The fileio server's sid. */
#define FIO_SID 0x80000001u
/** @brief Where the kernel runs handlers: a stack in the kernel's RAM, below the program. */
#define HANDLER_STACK 0x000F0000u
/** @brief The return address the kernel gives a handler: no code is there. */
#define HANDLER_RET 0x00000FF0u

static uint32_t rd32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}
static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

static uint32_t arg(const rl_ctx *c, unsigned n) { return (uint32_t)rl_r5900_gpr(c, n < 4 ? 4 + n : 8 + n - 4); }

static bool interrupts_on(const rl_ctx *c)
{
    uint32_t st = c->cp0_status;
    return (st & 1u) && (st & 0x10000u) && !(st & 6u);
}

/** @brief Runs the handler fn(a0, a1, a2) on the kernel's handler stack in interrupt context; the thread's registers stay. */
static bool run_handler(rl_ee *m, rl_ctx *c, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2)
{
    static rl_ctx saved;
    memcpy(&saved, c, offsetof(rl_ctx, pc));
    m->in_handler = true;
    rl_r5900_set_gpr(c, 4, a0);
    rl_r5900_set_gpr(c, 5, a1);
    rl_r5900_set_gpr(c, 6, a2);
    rl_r5900_set_gpr(c, 29, HANDLER_STACK);
    rl_r5900_set_gpr(c, 31, HANDLER_RET);
    c->cp0_status = (c->cp0_status | 2u) & ~0x18u;
    uint64_t r = rl_r5900_call_guest(c, m->mem, fn, HANDLER_RET);
    m->in_handler = false;
    if (r != RL_OK)
        return false;
    memcpy(c, &saved, offsetof(rl_ctx, pc));
    return true;
}

/** @brief Delivers the IOP's waiting replies when the SIF0 interrupt can be taken. Returns false when a handler stopped the guest. */
static bool deliver(rl_ee *m, rl_ctx *c)
{
    while (m->replies && !m->in_handler && interrupts_on(c) && (m->dmac_mask & (1u << 5)) && m->ee_pktbuf) {
        rl_ee_reply r = m->reply[0];
        memmove(&m->reply[0], &m->reply[1], (m->replies - 1) * sizeof r);
        m->replies--;
        if (r.n && !rl_ee_write_mem(m, r.dest, r.data, r.n))
            return rl_guest_fatal(c, "ps2", "SIF0 data to 0x%08x is not in RAM", r.dest) == RL_OK;
        if (!rl_ee_write_mem(m, m->ee_pktbuf, r.pkt, r.size))
            return rl_guest_fatal(c, "ps2", "the EE's SIF receive buffer 0x%08x is not in RAM", m->ee_pktbuf) == RL_OK;
        for (unsigned i = 0; i < RL_EE_HANDLERS; i++) {
            rl_ee_handler h = m->dmac[i];
            if (h.id && h.cause == 5 && !run_handler(m, c, h.fn, 5, h.arg, 0))
                return false;
        }
    }
    return true;
}

static void reply(rl_ee *m, rl_ctx *c, uint32_t cid, const uint32_t *words, uint32_t nwords, uint32_t dest,
                  const void *data, uint32_t n)
{
    if (m->replies == RL_EE_REPLIES) {
        rl_guest_fatal(c, "ps2", "more than %u SIF replies wait", RL_EE_REPLIES);
        return;
    }
    rl_ee_reply *r = &m->reply[m->replies++];
    memset(r, 0, sizeof *r);
    r->size = 16u + 4u * nwords;
    wr32(r->pkt, r->size | (n << 8));
    wr32(r->pkt + 4, n ? dest : 0);
    wr32(r->pkt + 8, cid);
    for (uint32_t i = 0; i < nwords; i++)
        wr32(r->pkt + 16 + 4 * i, words[i]);
    r->dest = dest;
    r->n = n;
    if (n)
        memcpy(r->data, data, n);
}

/** @brief The fileio server's call rpc with its argument at arg in IOP RAM; gives its return value. */
static bool fileio(rl_ee *m, rl_ctx *c, uint32_t rpc, const uint8_t *a, int32_t *ret)
{
    switch (rpc) {
    case 3: { /* write: fd, ptr, size, mis, the first mis bytes */
        int32_t fd = (int32_t)rd32(a), size = (int32_t)rd32(a + 8), mis = (int32_t)rd32(a + 12);
        uint32_t ptr = rd32(a + 4);
        if (size < 0 || mis < 0 || mis > 16 || mis > size)
            return rl_guest_fatal(c, "ps2", "fileio write of %d bytes (%d unaligned)", size, mis) == RL_OK;
        static uint8_t buf[1u << 16];
        if ((uint32_t)size > sizeof buf)
            return rl_guest_fatal(c, "ps2", "fileio write of %d bytes", size) == RL_OK;
        memcpy(buf, a + 16, (size_t)mis);
        if (size > mis && !rl_ee_read_mem(m, ptr + (uint32_t)mis, buf + mis, (uint32_t)(size - mis)))
            return rl_guest_fatal(c, "ps2", "fileio write from 0x%08x", ptr) == RL_OK;
        if (fd == 1 || fd == 2)
            m->sink(m->sink_user, fd, buf, (size_t)size);
        *ret = fd == 1 || fd == 2 ? size : -9;
        return true;
    }
    default:
        return rl_guest_fatal(c, "ps2", "fileio rpc %u is not served", rpc) == RL_OK;
    }
}

/** @brief The IOP's answer to a command packet the EE sent. */
static bool command(rl_ee *m, rl_ctx *c, const uint8_t *p)
{
    uint32_t cid = rd32(p + 8), opt = rd32(p + 12);
    switch (cid) {
    case 0x80000000u: /* CHANGE_SADDR */
        m->ee_pktbuf = rd32(p + 16);
        return true;
    case 0x80000002u: /* INIT_CMD */
        if (opt == 0) {
            m->ee_pktbuf = rd32(p + 16);
            m->sif_reg[4] |= 0x10000u;
        } else {
            uint32_t w[2] = {0, 1}; /* SET_SREG(SIF_SREG_RPCINIT, 1) */
            reply(m, c, 0x80000001u, w, 2, 0, NULL, 0);
        }
        return true;
    case 0x80000009u: { /* RPC_BIND */
        uint32_t sid = rd32(p + 32);
        if (sid != FIO_SID)
            return rl_guest_fatal(c, "ps2", "the IOP has no RPC server 0x%08x", sid) == RL_OK;
        /* RPC_END: rec_id, pkt_addr, rpc_id, client, cid, server, buff, cbuff */
        uint32_t w[8] = {rd32(p + 16), rd32(p + 20), rd32(p + 24), rd32(p + 28), cid, IOP_FIO_SERVER, IOP_FIO_BUF, 0};
        reply(m, c, 0x80000008u, w, 8, 0, NULL, 0);
        return true;
    }
    case 0x8000000Au: { /* RPC_CALL */
        uint32_t rpc = rd32(p + 32), recv = rd32(p + 40), rsize = rd32(p + 44), rmode = rd32(p + 48);
        uint32_t server = rd32(p + 52);
        if (server != IOP_FIO_SERVER)
            return rl_guest_fatal(c, "ps2", "an RPC call to server 0x%08x", server) == RL_OK;
        int32_t ret = 0;
        if (!fileio(m, c, rpc, m->iop + IOP_FIO_BUF, &ret))
            return false;
        uint8_t data[16] = {0};
        wr32(data, (uint32_t)ret);
        if (rmode) {
            uint32_t w[8] = {rd32(p + 16), rd32(p + 20), rd32(p + 24), rd32(p + 28), cid, 0, 0, 0};
            reply(m, c, 0x80000008u, w, 8, recv, data, rsize < 4 ? rsize : 4);
        }
        return true;
    }
    default:
        return rl_guest_fatal(c, "ps2", "SIF command 0x%08x is not served", cid) == RL_OK;
    }
}

/** @brief SifSetDma: count transfers of 16 bytes (src, dest, size, attr) at va. */
static int32_t sif_set_dma(rl_ee *m, rl_ctx *c, uint32_t va, uint32_t count, bool *ok)
{
    for (uint32_t i = 0; i < count; i++) {
        uint8_t t[16];
        if (!rl_ee_read_mem(m, va + 16 * i, t, 16)) {
            *ok = rl_guest_fatal(c, "ps2", "SifSetDma transfer list at 0x%08x", va) == RL_OK;
            return 0;
        }
        uint32_t src = rd32(t), dest = rd32(t + 4) & (RL_EE_IOP_RAM - 1u), size = rd32(t + 8);
        if (size > RL_EE_IOP_RAM - dest || !rl_ee_read_mem(m, src, m->iop + dest, size)) {
            *ok = rl_guest_fatal(c, "ps2", "SIF DMA of %u bytes from 0x%08x to IOP 0x%08x", size, src, dest) == RL_OK;
            return 0;
        }
        if (dest == IOP_CMDBUF && !command(m, c, m->iop + dest)) {
            *ok = false;
            return 0;
        }
    }
    *ok = true;
    return (int32_t)++m->dma_id;
}

static int32_t add_handler(rl_ee *m, rl_ee_handler *tab, uint32_t cause, uint32_t fn, uint32_t a)
{
    for (unsigned i = 0; i < RL_EE_HANDLERS; i++)
        if (!tab[i].id) {
            tab[i] = (rl_ee_handler){.id = ++m->handler_id, .cause = cause, .fn = fn, .arg = a};
            return (int32_t)tab[i].id;
        }
    return -1;
}

static int32_t remove_handler(rl_ee_handler *tab, uint32_t cause, uint32_t id)
{
    for (unsigned i = 0; i < RL_EE_HANDLERS; i++)
        if (tab[i].id == id && tab[i].cause == cause) {
            tab[i].id = 0;
            return 0;
        }
    return -1;
}

static int32_t mask_bit(uint32_t *mask, uint32_t bit, bool on)
{
    uint32_t b = 1u << (bit & 31u);
    int32_t was = (*mask & b) != 0;
    *mask = on ? *mask | b : *mask & ~b;
    return was;
}

static rl_ee_sema *sema(rl_ee *m, uint32_t id) { return id < RL_EE_SEMAS && m->sema[id].used ? &m->sema[id] : NULL; }

/** @brief The system call in v1. Gives false when the guest stopped. */
/* coverage: ps2/modes ee.sys.0x04 ee.sys.0x10 ee.sys.0x11 ee.sys.0x12 ee.sys.0x13 ee.sys.0x14 ee.sys.0x15 */
/* coverage: ps2/modes ee.sys.0x16 ee.sys.0x17 ee.sys.0x23 ee.sys.0x24 ee.sys.0x34 ee.sys.0x3C ee.sys.0x3D */
/* coverage: ps2/modes ee.sys.0x3E ee.sys.0x40 ee.sys.0x41 ee.sys.0x42 ee.sys.0x43 ee.sys.0x44 ee.sys.0x45 */
/* coverage: ps2/modes ee.sys.0x64 ee.sys.0x77 ee.sys.0x78 */
static bool syscall(rl_ee *m, rl_ctx *c, int64_t *ret)
{
    int32_t n = (int32_t)(uint32_t)rl_r5900_gpr(c, 3);
    bool ok = true;
    rl_ee_sema *s;
    switch (n) {
    case SYS_EXIT:
    case EXIT_THREAD:
    case EXIT_DELETE_THREAD:
        rl_process_exit(n == SYS_EXIT ? arg(c, 0) : 0);
        return false;
    case SETUP_THREAD: {
        uint32_t stack = arg(c, 1), size = arg(c, 2);
        if (stack == UINT32_MAX)
            stack = RL_EE_RAM_SIZE - size;
        m->stack = stack;
        m->stack_size = size;
        *ret = (int32_t)(stack + size - 0x2A0u);
        return true;
    }
    case SETUP_HEAP: {
        uint32_t start = arg(c, 0), size = arg(c, 1);
        m->heap_end = size == UINT32_MAX ? m->stack : start + size;
        *ret = (int32_t)m->heap_end;
        return true;
    }
    case END_OF_HEAP:
        *ret = (int32_t)m->heap_end;
        return true;
    case FLUSH_CACHE:
    case IWAKEUP_THREAD:
        *ret = 0;
        return true;
    case ADD_INTC_HANDLER:
        *ret = add_handler(m, m->intc, arg(c, 0), arg(c, 1), arg(c, 3));
        return true;
    case ADD_DMAC_HANDLER:
        *ret = add_handler(m, m->dmac, arg(c, 0), arg(c, 1), arg(c, 3));
        return true;
    case REMOVE_INTC_HANDLER:
        *ret = remove_handler(m->intc, arg(c, 0), arg(c, 1));
        return true;
    case REMOVE_DMAC_HANDLER:
        *ret = remove_handler(m->dmac, arg(c, 0), arg(c, 1));
        return true;
    case ENABLE_INTC:
    case DISABLE_INTC:
        *ret = mask_bit(&m->intc_mask, arg(c, 0), n == ENABLE_INTC);
        return true;
    case ENABLE_DMAC:
    case DISABLE_DMAC:
        *ret = mask_bit(&m->dmac_mask, arg(c, 0), n == ENABLE_DMAC);
        return true;
    case CREATE_SEMA: {
        uint8_t p[12];
        if (!rl_ee_read_mem(m, arg(c, 0), p, 12))
            return rl_guest_fatal(c, "ps2", "CreateSema(0x%08x)", arg(c, 0)) == RL_OK;
        *ret = -1;
        for (uint32_t i = 0; i < RL_EE_SEMAS; i++)
            if (!m->sema[i].used) {
                int32_t init = (int32_t)rd32(p + 8), max = (int32_t)rd32(p + 4);
                m->sema[i] = (rl_ee_sema){.used = true, .count = init, .max = max, .init = init};
                *ret = (int32_t)i;
                break;
            }
        return true;
    }
    case DELETE_SEMA:
        s = sema(m, arg(c, 0));
        if (s)
            s->used = false;
        *ret = s ? (int32_t)arg(c, 0) : -1;
        return true;
    case SIGNAL_SEMA:
    case ISIGNAL_SEMA:
        s = sema(m, arg(c, 0));
        if (s && s->count < s->max)
            s->count++;
        *ret = s ? (int32_t)arg(c, 0) : -1;
        return true;
    case POLL_SEMA:
    case IPOLL_SEMA:
    case WAIT_SEMA:
        s = sema(m, arg(c, 0));
        if (s && s->count == 0 && n == WAIT_SEMA && !deliver(m, c))
            return false;
        if (s && s->count > 0) {
            s->count--;
            *ret = (int32_t)arg(c, 0);
        } else if (s && n == WAIT_SEMA) {
            return rl_guest_fatal(c, "ps2", "WaitSema(%u) waits forever: no other thread can signal it", arg(c, 0)) ==
                   RL_OK;
        } else {
            *ret = -1;
        }
        return true;
    case SIF_SET_DMA:
    case -SIF_SET_DMA:
        *ret = sif_set_dma(m, c, arg(c, 0), arg(c, 1), &ok);
        return ok;
    case SIF_SET_DCHAIN:
    case -SIF_SET_DCHAIN:
        *ret = 0;
        return true;
    case SIF_SET_REG: {
        uint32_t r = arg(c, 0), v = arg(c, 1);
        if (r & 0x80000000u)
            m->sif_soft[r & 31u] = v;
        else
            m->sif_reg[r & 7u] = v;
        *ret = 0;
        return true;
    }
    case SIF_GET_REG: {
        uint32_t r = arg(c, 0);
        if (r & 0x80000000u)
            *ret = (int32_t)m->sif_soft[r & 31u];
        else if (r == 2) /* SUBADDR: the IOP command layer's buffer */
            *ret = IOP_CMDBUF;
        else if (r == 4) /* SMFLAG: the IOP's SIF and command layer are up */
            *ret = (int32_t)(m->sif_reg[4] | 0x60000u);
        else
            *ret = (int32_t)m->sif_reg[r & 7u];
        return true;
    }
    default:
        return rl_guest_fatal(c, "ps2", "kernel call %d is not served", n) == RL_OK;
    }
}

int rl_ee_kernel_exception(rl_ee *m, rl_ctx *c, uint32_t code, uint64_t pc, uint32_t insn)
{
    uint32_t exc = (code & ~(uint32_t)RL_R5900_GUARD_IN_DELAY) - RL_R5900_GUARD_EXC;
    if (exc != 8 || (code & RL_R5900_GUARD_IN_DELAY))
        return rl_guest_stop_at(c, "exception", pc, "exception %u at 0x%08llx (instruction 0x%08x)", exc,
                                (unsigned long long)pc, insn);
    int64_t ret = 0;
    if (!syscall(m, c, &ret))
        return RL_PENDING;
    rl_r5900_set_gpr(c, 2, (uint64_t)ret);
    if (!deliver(m, c))
        return RL_PENDING;
    return 0;
}
