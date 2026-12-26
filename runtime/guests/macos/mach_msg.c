/**
 * @file mach_msg.c
 * @brief mach_msg between the task's own ports, as xnu's mach_msg.c and ipc_kmsg.c do it: mach_msg2_trap (47) with the
 * header in its arguments, and the legacy mach_msg_trap (31) and mach_msg_overwrite_trap (32) that read it from the
 * buffer; and the notification requests (trap 77). A message is read from the user layout (12-byte port descriptors,
 * 16-byte out-of-line, port-array and guarded ones), its rights are taken by the space (mach_space.c) and it is queued
 * on the destination; a receive turns it round and writes the user layout back with the trailer asked for.
 * Out-of-line memory is copied at send and mapped fresh at receive; a deallocating send unmaps the sender's pages.
 * Messages to the kernel's own ports go to the MIG routines (mig.c). The answers were checked against the Mac
 * (oracle msg1.c, msg2.c and notify1.c on Mac14,3, macOS 26.4.1).
 */
#include "mac_priv.h"
#include "mach_ipc.h"
#include "mach_vm.h"
#include "mhost.h"

#include <stdlib.h>
#include <string.h>

enum {
    OPT_SEND = 0x1,
    OPT_RCV = 0x2,
    OPT_RCV_LARGE = 0x4,
    OPT_RCV_LARGE_IDENTITY = 0x8,
    OPT_SEND_TIMEOUT = 0x10,
    OPT_SEND_NOTIFY = 0x80,
    OPT_RCV_TIMEOUT = 0x100,
    OPT_RCV_VOUCHER = 0x800,
    BITS_USER = (int32_t)0x801f1f1f,
    BITS_COMPLEX = (int32_t)0x80000000,
    MSGT_MOVE_SEND = 17,
    MSGT_MOVE_SEND_ONCE = 18,
    MSGT_COPY_SEND = 19,
    MSGT_MAKE_SEND_ONCE = 21,
    MSGT_PORT_SEND_ONCE = 18,
    GUARD_FLAGS_MASK = 3,
    GUARD_UNGUARDED_ON_SEND = 2,
    MAX_BODY = (64 * 1024 * 1024 * 3) / 4 - 68,
    SEND_INVALID_DATA = 0x10000002,
    SEND_INVALID_DEST = 0x10000003,
    SEND_TIMED_OUT = 0x10000004,
    SEND_INVALID_VOUCHER = 0x10000005,
    SEND_MSG_TOO_SMALL = 0x10000008,
    SEND_INVALID_REPLY = 0x10000009,
    SEND_TOO_LARGE = 0x1000000e,
    SEND_INVALID_TYPE = 0x1000000f,
    SEND_INVALID_HEADER = 0x10000010,
    SEND_INVALID_OPTIONS = 0x10000013,
    RCV_TOO_LARGE = 0x10004004,
    RCV_INVALID_DATA = 0x10004008,
    KERN_MEMORY_ERROR = 10,
    KERN_NOT_SUPPORTED = 46,
    TRAILER_MAX = 68,
};

#define DEAD 0xffffffffu
#define VALID(n) ((n) != 0 && (n) != DEAD)
#define OPT_KOBJECT_CALL 0x200000000ull
#define OPT_MQ_CALL 0x400000000ull
#define OPT_SEND_ANY 0x800000000ull
#define OPT_DK_CALL 0x1000000000ull
#define OPT_VECTOR 0x100000000ull
#define OPT_CFI (OPT_KOBJECT_CALL | OPT_MQ_CALL | OPT_SEND_ANY | OPT_DK_CALL)

static uint32_t rd32(const uint8_t *b, uint32_t off)
{
    uint32_t v;
    memcpy(&v, b + off, 4);
    return v;
}

static uint64_t rd64(const uint8_t *b, uint32_t off)
{
    uint64_t v;
    memcpy(&v, b + off, 8);
    return v;
}

static void wr32(uint8_t *b, uint32_t off, uint32_t v) { memcpy(b + off, &v, 4); }

static void wr64(uint8_t *b, uint32_t off, uint64_t v) { memcpy(b + off, &v, 8); }

static uint32_t desc_usize(uint8_t type) { return type == MAC_DESC_PORT ? 12 : 16; }

static uint32_t copyin_type(uint32_t disp)
{
    if (disp == 16)
        return 16;
    return disp == MSGT_MOVE_SEND_ONCE || disp == MSGT_MAKE_SEND_ONCE ? 18 : 17;
}

/** @brief Unmaps the pages [at, at + size) covers, as vm_map_copyin with src_destroy and mach_vm_deallocate do. */
static void unmap(uint64_t at, uint64_t size)
{
    if (!size)
        return;
    uint64_t lo = at & ~(uint64_t)(MAC_PAGE - 1), hi = (at + size + MAC_PAGE - 1) & ~(uint64_t)(MAC_PAGE - 1);
    if (hi > lo)
        mac_vm_deallocate(lo, hi - lo);
}

/** @brief Maps n bytes fresh into the task as the kernel copies out-of-line data out; 0 for none. */
static uint64_t map_out(const void *data, uint64_t n)
{
    if (!n)
        return 0;
    uint64_t at = mac_alloc(n, 3);
    if (at && !mac_copyout(at, data, n))
        at = 0;
    return at;
}

/**
 * @brief Reads the descriptors and inline bytes of a message the sender wrote (the header already in m) from buf, as
 * ipc_kmsg_get_and_inflate_from_user and its measure step do: 0, or the mach_msg error. Out-of-line memory is read
 * now; memory the sender's address does not cover is marked for the space to fail at its turn.
 */
static uint32_t parse(mac_msg *m, uint64_t buf, uint32_t size, uint64_t opt)
{
    bool complex = (m->bits & (uint32_t)BITS_COMPLEX) != 0;
    uint32_t upos = complex ? 28 : 24;
    uint32_t rest = size - upos;
    uint8_t *raw = rest ? malloc(rest) : NULL;
    if (rest && (!raw || !mac_copyin(raw, buf + upos, rest))) {
        free(raw);
        return SEND_INVALID_DATA;
    }
    uint32_t dpos = 0;
    if (complex && m->ndesc) {
        m->desc = calloc(m->ndesc, sizeof *m->desc);
        if (!m->desc) {
            free(raw);
            return SEND_TOO_LARGE;
        }
        for (uint32_t i = 0; i < m->ndesc; i++) {
            if (dpos + 12 > rest) {
                free(raw);
                return SEND_MSG_TOO_SMALL;
            }
            uint8_t type = raw[dpos + 11];
            bool kcall = (opt & (OPT_KOBJECT_CALL | OPT_DK_CALL)) != 0;
            if (type > MAC_DESC_GUARDED || ((type == MAC_DESC_OOL_VOLATILE || type == MAC_DESC_GUARDED) && kcall)) {
                free(raw);
                return SEND_INVALID_TYPE;
            }
            if (dpos + desc_usize(type) > rest) {
                free(raw);
                return SEND_MSG_TOO_SMALL;
            }
            mac_kdesc *d = &m->desc[i];
            const uint8_t *u = raw + dpos;
            d->type = type;
            switch (type) {
            case MAC_DESC_PORT:
                d->name = rd32(u, 0);
                d->disp = u[10];
                break;
            case MAC_DESC_OOL:
            case MAC_DESC_OOL_VOLATILE:
                d->address = rd64(u, 0);
                d->dealloc = u[8];
                d->copy = u[9];
                d->count = rd32(u, 12);
                break;
            case MAC_DESC_OOL_PORTS:
                d->address = rd64(u, 0);
                d->dealloc = u[8];
                d->copy = u[9];
                d->disp = u[10];
                d->count = rd32(u, 12);
                break;
            default:
                d->context = rd64(u, 0);
                d->flags = (uint16_t)(u[8] | u[9] << 8);
                d->disp = u[10];
                d->name = rd32(u, 12);
                break;
            }
            dpos += desc_usize(type);
        }
        for (uint32_t i = 0; i < m->ndesc; i++) {
            mac_kdesc *d = &m->desc[i];
            if ((d->type == MAC_DESC_OOL || d->type == MAC_DESC_OOL_VOLATILE) && d->copy > 1) {
                free(raw);
                return SEND_INVALID_TYPE;
            }
            if (d->type == MAC_DESC_GUARDED &&
                (d->disp != 16 || !d->flags || (d->flags & ~GUARD_FLAGS_MASK) || ((d->flags & GUARD_UNGUARDED_ON_SEND) && d->context))) {
                free(raw);
                return SEND_INVALID_TYPE;
            }
        }
    }
    m->blen = rest - dpos;
    if (m->blen) {
        m->body = malloc(m->blen);
        if (!m->body) {
            free(raw);
            return SEND_TOO_LARGE;
        }
        memcpy(m->body, raw + dpos, m->blen);
    }
    free(raw);
    for (uint32_t i = 0; i < m->ndesc; i++) {
        mac_kdesc *d = &m->desc[i];
        if ((d->type == MAC_DESC_OOL || d->type == MAC_DESC_OOL_VOLATILE) && d->count) {
            d->data = malloc(d->count);
            d->bad = !d->data || !mac_copyin(d->data, d->address, d->count);
        } else if (d->type == MAC_DESC_OOL_PORTS && d->count) {
            d->names = malloc((uint64_t)d->count * 4);
            d->bad = !d->names || !mac_copyin(d->names, d->address, (uint64_t)d->count * 4);
        }
    }
    return 0;
}

/** @brief The header checks of ipc_kmsg_copyin_header_validate that need no name space. */
static uint32_t validate(const mac_msg *m)
{
    uint32_t dt = m->bits & 0x1f, rt = m->bits >> 8 & 0x1f, vt = m->bits >> 16 & 0x1f;
    if (m->bits & ~(uint32_t)BITS_USER)
        return SEND_INVALID_HEADER;
    if (rt == 0 ? m->local != 0 : (rt < MSGT_MOVE_SEND || rt > MSGT_MAKE_SEND_ONCE))
        return SEND_INVALID_HEADER;
    if (vt && ((vt != MSGT_MOVE_SEND && vt != MSGT_COPY_SEND) || m->voucher == DEAD))
        return SEND_INVALID_VOUCHER;
    if (dt < MSGT_MOVE_SEND || dt > MSGT_MAKE_SEND_ONCE)
        return SEND_INVALID_HEADER;
    if (!VALID(m->remote))
        return SEND_INVALID_DEST;
    if (m->remote == m->local && (dt == MSGT_MOVE_SEND_ONCE || rt == MSGT_MOVE_SEND_ONCE))
        return SEND_INVALID_DEST;
    return 0;
}

/** @brief Writes m in the user layout (header, descriptors, inline bytes) into out; its size. Out-of-line data is
 * mapped into the task now. */
static uint32_t layout(mac_msg *m, uint8_t *out, bool pseudo)
{
    bool complex = (m->bits & (uint32_t)BITS_COMPLEX) != 0;
    uint32_t pos = complex ? 28 : 24;
    for (uint32_t i = 0; complex && i < m->ndesc; i++) {
        mac_kdesc *d = &m->desc[i];
        uint8_t *u = out + pos;
        memset(u, 0, 16);
        switch (d->type) {
        case MAC_DESC_PORT:
            wr32(u, 0, d->name);
            u[10] = d->disp;
            break;
        case MAC_DESC_OOL:
        case MAC_DESC_OOL_VOLATILE: {
            uint64_t at = d->data ? map_out(d->data, d->count) : 0;
            wr64(u, 0, at);
            u[8] = d->copy == 1;
            u[9] = d->copy;
            wr32(u, 12, at ? d->count : 0);
            break;
        }
        case MAC_DESC_OOL_PORTS: {
            uint64_t at = d->count && d->names ? map_out(d->names, (uint64_t)d->count * 4) : 0;
            wr64(u, 0, at);
            u[8] = 1;
            u[9] = 1;
            u[10] = d->disp;
            wr32(u, 12, d->count);
            break;
        }
        default:
            wr64(u, 0, d->context);
            u[8] = (uint8_t)d->flags;
            u[9] = (uint8_t)(d->flags >> 8);
            u[10] = d->disp;
            wr32(u, 12, d->name);
            break;
        }
        u[11] = d->type;
        pos += desc_usize(d->type);
    }
    if (m->blen)
        memcpy(out + pos, m->body, m->blen);
    pos += m->blen;
    uint32_t h[6] = { m->bits, pseudo ? m->size : pos, m->remote, m->local, m->voucher, (uint32_t)m->id };
    memcpy(out, h, sizeof h);
    if (complex)
        wr32(out, 24, m->ndesc);
    return pos;
}

static uint64_t user_size(const mac_msg *m)
{
    bool complex = (m->bits & (uint32_t)BITS_COMPLEX) != 0;
    uint64_t n = complex ? 28 : 24;
    for (uint32_t i = 0; complex && i < m->ndesc; i++)
        n += desc_usize(m->desc[i].type);
    return n + m->blen;
}

/** @brief Unmaps what a deallocating send gave away: out-of-line memory and port-name arrays. */
static void dealloc_sent(const mac_kdesc *d, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        if ((d[i].type == MAC_DESC_OOL || d[i].type == MAC_DESC_OOL_VOLATILE) && d[i].dealloc)
            unmap(d[i].address, d[i].count);
        else if (d[i].type == MAC_DESC_OOL_PORTS && d[i].dealloc)
            unmap(d[i].address, (uint64_t)d[i].count * 4);
    }
}

/** @brief Ends the process as an EXC_GUARD of kGUARD_EXC_INVALID_OPTIONS does on the Mac. */
static uint32_t invalid_options(void)
{
    mac_die_by_signal(MAC_SIGKILL);
    return SEND_INVALID_OPTIONS;
}

/** @brief The send half for a message whose header is in m: 0 or the mach_msg error (with the buffer rewritten as a
 * pseudo-receive leaves it). */
static uint32_t do_send(mac_msg *m, uint64_t buf, uint32_t size, uint64_t opt, uint32_t timeout)
{
    if (size < 24 || (size & 3))
        return SEND_MSG_TOO_SMALL;
    if (size > MAX_BODY)
        return SEND_TOO_LARGE;
    if (m->bits & (uint32_t)BITS_COMPLEX) {
        if (size < 28 || m->ndesc > (size - 28) / 12)
            return SEND_MSG_TOO_SMALL;
    } else if (m->ndesc) {
        return SEND_TOO_LARGE;
    }
    m->size = size;
    uint32_t mr = parse(m, buf, size, opt);
    if (!mr)
        mr = validate(m);
    uint32_t vt = m->bits >> 16 & 0x1f, vname = m->voucher;
    if (!mr && vt && vname && mac_voucher_take(vname, &m->vright))
        mr = SEND_INVALID_VOUCHER;
    if (!mr && vt && !vname)
        m->vright = (mac_right){ 0, vt };
    if (mr) {
        mac_msg_release(m);
        return mr;
    }
    uint32_t flags = (opt & OPT_SEND_TIMEOUT ? MAC_SEND_FLAG_TIMEOUT : 0) | (opt & OPT_SEND_NOTIFY ? MAC_SEND_FLAG_NOTIFY : 0) |
                     ((opt & (OPT_KOBJECT_CALL | OPT_DK_CALL)) && !(opt & (OPT_MQ_CALL | OPT_SEND_ANY)) ? MAC_SEND_FLAG_KOBJECT_CALL : 0);
    mac_kdesc *keep = NULL;
    uint32_t nkeep = m->ndesc;
    if (nkeep && (keep = malloc(nkeep * sizeof *keep)))
        memcpy(keep, m->desc, nkeep * sizeof *keep);
    mr = mac_ipc_msg_send(m, flags, opt & OPT_SEND_TIMEOUT ? (int64_t)timeout * 1000000 : -1);
    if ((mr == 0 || mr == SEND_TIMED_OUT) && keep)
        dealloc_sent(keep, nkeep);
    free(keep);
    if (m->vright.port)
        mac_ipc_right_drop(m->vright);
    m->vright = (mac_right){ 0, 0 };
    if (mr == 0 && vt == MSGT_MOVE_SEND && vname)
        mac_ipc_deallocate(vname);
    if (mr == SEND_TIMED_OUT) {
        uint64_t n = user_size(m);
        uint8_t *out = malloc(n);
        if (out) {
            layout(m, out, true);
            mac_copyout(buf, out, n);
            free(out);
        }
    }
    mac_msg_release(m);
    return mr;
}

static uint32_t trailer_size(uint64_t opt)
{
    static const uint32_t size[5] = { 8, 12, 20, 52, 60 };
    uint32_t e = (uint32_t)(opt >> 24) & 0xf;
    return e < 5 ? size[e] : TRAILER_MAX;
}

/** @brief The format-0 trailer of a received message: seqno, the sender (the kernel's for a kernel message, else this
 * task's, as mach_port_peek reports it), the audit token, the port's context. */
static void trailer(uint8_t t[TRAILER_MAX], const mac_rcv *r)
{
    memset(t, 0, TRAILER_MAX);
    wr32(t, 4, r->trailer);
    wr32(t, 8, r->seqno);
    mh_identity ids;
    if (r->kernel || mh_ids(&ids) != 0) {
        wr32(t, 16, 1);
    } else {
        uint32_t s[10] = { ids.euid, ids.egid, ids.ruid, ids.euid, ids.egid, ids.ruid, ids.rgid, ids.pid, ids.sid, 1 };
        memcpy(t + 12, s, sizeof s);
    }
    wr64(t, 52, r->context);
}

/**
 * @brief The voucher a received message carries, as ipc_kmsg_copyout_header puts it: with MACH_RCV_VOUCHER it is put
 * into the space under the header's voucher name (the same voucher the sender named, oracle msgv.c), a move-send in
 * the bits; without
 * it, it is destroyed and the name and bits are 0. A sender's disposition with no voucher name stays in the bits only
 * for a receiver that asked for vouchers.
 */
static void voucher_out(mac_msg *m, uint64_t opt)
{
    mac_right v = m->vright;
    m->vright = (mac_right){ 0, 0 };
    if (!v.type)
        return;
    m->voucher = 0;
    if (!(opt & OPT_RCV_VOUCHER)) {
        mac_ipc_right_drop(v);
        return;
    }
    if (!v.port) {
        m->bits |= v.type << 16;
        return;
    }
    m->voucher = mac_ipc_copyout(v);
    m->bits |= (uint32_t)MSGT_MOVE_SEND << 16;
}

static uint32_t do_receive(uint32_t name, uint64_t buf, uint32_t size, uint64_t opt, uint32_t timeout)
{
    mac_rcv r = { .name = name, .opt = opt, .buf = buf, .size = size, .trailer = trailer_size(opt) };
    r.timeout_ns = opt & OPT_RCV_TIMEOUT ? (int64_t)timeout * 1000000 : -1;
    mac_msg m;
    uint32_t mr = mac_ipc_msg_receive(&r, &m);
    if (mr == RCV_TOO_LARGE && (opt & OPT_RCV_LARGE)) {
        if ((opt & OPT_RCV_LARGE_IDENTITY) && size >= 16 && !mac_copyout(buf + 12, &r.recv_name, 4))
            mr = RCV_INVALID_DATA;
        if (size >= 8 && !mac_copyout(buf + 4, &r.need, 4))
            mr = RCV_INVALID_DATA;
        return mr;
    }
    if (mr && mr != RCV_TOO_LARGE)
        return mr;
    voucher_out(&m, opt);
    uint64_t n = user_size(&m);
    if (n > size) {
        mac_msg_release(&m);
        return RCV_INVALID_DATA;
    }
    uint8_t *out = malloc(n + TRAILER_MAX);
    if (!out) {
        mac_msg_release(&m);
        return RCV_INVALID_DATA;
    }
    layout(&m, out, false);
    trailer(out + n, &r);
    uint64_t total = n + r.trailer > size ? size : n + r.trailer;
    if (!mac_copyout(buf, out, total))
        mr = RCV_INVALID_DATA;
    free(out);
    mac_msg_release(&m);
    return mr;
}

static uint64_t mach_msg_call(rl_ctx *c, const uint64_t a[8])
{
    uint64_t buf = a[0], opt = a[1];
    uint32_t timeout = (uint32_t)a[7];
    if (opt & OPT_VECTOR) {
        rl_report_unknown(0x4d53473200000000ull ^ opt, "macos", "mach_msg2 with vectors (options 0x%llx) is not answered",
                          (unsigned long long)opt);
        return SEND_INVALID_OPTIONS;
    }
    if (opt & OPT_SEND) {
        uint64_t cfi = opt & OPT_CFI;
        if (!cfi || (cfi & (cfi - 1))) {
            mac_ipc_guard_options(opt);
            return SEND_INVALID_OPTIONS;
        }
        uint32_t remote = (uint32_t)a[3];
        mac_ko ko = mac_ipc_kobject(remote, NULL);
        if (ko != MAC_KO_NONE) {
            if (!(opt & (OPT_KOBJECT_CALL | OPT_SEND_ANY)) || ((opt & OPT_KOBJECT_CALL) && !(opt & OPT_RCV)))
                return invalid_options();
            return mac_mig_msg2(c, a);
        }
        mac_msg m;
        memset(&m, 0, sizeof m);
        m.bits = (uint32_t)a[2];
        m.remote = remote;
        m.local = (uint32_t)(a[3] >> 32);
        m.voucher = (uint32_t)a[4];
        m.id = (int32_t)(a[4] >> 32);
        m.ndesc = (uint32_t)a[5];
        uint32_t mr = do_send(&m, buf, (uint32_t)(a[2] >> 32), opt, timeout);
        if (mr)
            return mr;
    }
    if (opt & OPT_RCV)
        return do_receive((uint32_t)(a[5] >> 32), buf, (uint32_t)a[6], opt, timeout);
    return 0;
}

uint64_t mac_mach_msg2(rl_ctx *c, const uint64_t a[8]) { return mach_msg_call(c, a); }

/**
 * @brief mach_msg_trap and mach_msg_overwrite_trap: msg, option, send_size, rcv_size, rcv_name, timeout, priority and
 * (32 only) the receive buffer. The header is read from the buffer. On Apple silicon the Mac refuses a send through
 * these traps to a process built with a current SDK (kGUARD_EXC_INVALID_OPTIONS ends it); an x86_64 process runs
 * translated, where the Mac allows them. A receive alone works on both.
 */
static uint64_t legacy(rl_ctx *c, const uint64_t a[8], uint64_t rcv_buf)
{
    uint64_t buf = a[0], opt = (uint32_t)a[1];
    uint32_t send_size = (uint32_t)a[2], rcv_size = (uint32_t)a[3], rcv_name = (uint32_t)a[4], timeout = (uint32_t)a[5];
    if (opt & OPT_SEND) {
        if (send_size < 24 || (send_size & 3))
            return SEND_MSG_TOO_SMALL;
        if (send_size > MAX_BODY)
            return SEND_TOO_LARGE;
        uint32_t h[7] = { 0 };
        if (!mac_copyin(h, buf, send_size >= 28 ? 28 : 24))
            return SEND_INVALID_DATA;
        if ((h[0] & (uint32_t)BITS_COMPLEX) && send_size < 28)
            return SEND_MSG_TOO_SMALL;
#if !defined(RL_MAC_X64)
        return invalid_options();
#else
        uint64_t m2[8] = { buf,
                           opt | OPT_SEND_ANY,
                           h[0] | (uint64_t)send_size << 32,
                           h[2] | (uint64_t)h[3] << 32,
                           h[4] | (uint64_t)h[5] << 32,
                           ((h[0] & (uint32_t)BITS_COMPLEX) ? h[6] : 0) | (uint64_t)rcv_name << 32,
                           rcv_size,
                           timeout };
        if (mac_ipc_kobject(h[2], NULL) != MAC_KO_NONE) {
            if (!(opt & OPT_RCV) || (rcv_buf && rcv_buf != buf)) {
                rl_report_unknown(0x4c4547414359ull, "macos", "mach_msg_trap to a kernel port without a receive in place is not answered");
                return SEND_INVALID_DEST;
            }
            m2[1] = opt | OPT_KOBJECT_CALL;
            return mac_mig_msg2(c, m2);
        }
        mac_msg m;
        memset(&m, 0, sizeof m);
        m.bits = h[0];
        m.remote = h[2];
        m.local = h[3];
        m.voucher = h[4];
        m.id = (int32_t)h[5];
        m.ndesc = (h[0] & (uint32_t)BITS_COMPLEX) ? h[6] : 0;
        uint32_t mr = do_send(&m, buf, send_size, opt | OPT_SEND_ANY, timeout);
        if (mr)
            return mr;
#endif
    }
    (void)c;
    if (opt & OPT_RCV)
        return do_receive(rcv_name, rcv_buf ? rcv_buf : buf, rcv_size, opt, timeout);
    return 0;
}

uint64_t mac_t_mach_msg(rl_ctx *c, const uint64_t a[8]) { return legacy(c, a, 0); }

uint64_t mac_t_mach_msg_overwrite(rl_ctx *c, const uint64_t a[8]) { return legacy(c, a, a[7]); }

/**
 * @brief _kernelrpc_mach_port_request_notification_trap (77): target, name, msgid, sync, notify, notifyPoly and the
 * address the previous send-once right's name goes to. As xnu's trap, a null or dead notify name answers
 * MACH_SEND_INVALID_DEST, and a notify right taken for a request that fails is destroyed (its port gets a send-once
 * notification).
 */
uint64_t mac_t_port_request_notification(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (!mac_ipc_is_self_task((uint32_t)a[0]))
        return SEND_INVALID_DEST;
    uint32_t poly = (uint32_t)a[5], name = (uint32_t)a[4];
    if (poly < 16 || poly > 21 || copyin_type(poly) != MSGT_PORT_SEND_ONCE || !VALID(name))
        return SEND_INVALID_DEST;
    mac_right notify, prev;
    int32_t kr = mac_ipc_copyin(name, poly, &notify);
    if (kr)
        return (uint32_t)kr;
    kr = mac_ipc_request_notification((uint32_t)a[1], (int32_t)a[2], (uint32_t)a[3], notify, &prev);
    if (kr) {
        mac_ipc_right_drop(notify);
        return (uint32_t)kr;
    }
    uint32_t pname = prev.port ? mac_ipc_copyout(prev) : 0;
    return mac_copyout(a[6], &pname, 4) ? 0 : KERN_MEMORY_ERROR;
}
