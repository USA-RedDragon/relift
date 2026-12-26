/**
 * @file mig_req.h
 * @brief A MIG request to a kernel port as the generated servers check and answer it (mig_port.c, mig_task.c,
 * mig_thread.c): the request bytes, the reply port and receive room, the rights and out-of-line memory its descriptors
 * carried, and the reply builders (header 24 bytes, NDR 8, pack 4).
 */
#ifndef RL_MACOS_MIG_REQ_H
#define RL_MACOS_MIG_REQ_H

#include "mac_priv.h"
#include "mach_ipc.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum {
    HDR = 24,
    BODY = 32,
    MIG_TYPE_ERROR = -300,
    MIG_BAD_ARGUMENTS = -304,
    MIG_BAD_ID = -303,
    SEND_INVALID_RIGHT = 0x1000000a,
    SEND_INVALID_MEMORY = 0x1000000c,
    SEND_MSG_TOO_SMALL = 0x10000008,
    SEND_INVALID_TYPE = 0x1000000f,
    BITS_COMPLEX = (int32_t)0x80000000,
    DESC_PORT = 0,
    DESC_OOL = 1,
    DESC_OOL_PORTS = 2,
    MAX_RIGHTS = 4,
};

/** @brief NDR_record as the Mac's kernel writes it. */
static const uint8_t g_ndr[8] = { 0, 0, 0, 0, 1, 0, 0, 0 };

/** @brief Writes the NDR record at p. */
static inline void put_ndr(uint8_t *p) { memcpy(p, g_ndr, sizeof g_ndr); }

/** @brief One request being answered: its bytes, the reply port, the receive room and the rights it carried. */
typedef struct req {
    uint8_t *b;
    uint32_t len;
    uint32_t local;
    int32_t id;
    uint32_t rcv;
    uint32_t ndesc;
    mac_right r[MAX_RIGHTS];
    uint32_t nr;
    uint64_t ool_at[MAX_RIGHTS];
    uint32_t ool_size[MAX_RIGHTS];
    uint32_t nool;
    bool null_ok;
} req;

static inline uint32_t rd32(const req *q, uint32_t off)
{
    uint32_t v = 0;
    memcpy(&v, q->b + off, 4);
    return v;
}

static inline uint64_t rd64(const req *q, uint32_t off)
{
    uint64_t v = 0;
    memcpy(&v, q->b + off, 8);
    return v;
}

static inline void wr32(req *q, uint32_t off, uint32_t v) { memcpy(q->b + off, &v, 4); }

static inline void wr64(req *q, uint32_t off, uint64_t v) { memcpy(q->b + off, &v, 8); }

static inline void head(req *q, uint32_t size, bool complex)
{
    uint32_t h[6] = { complex ? 0x80001200u : 0x1200u, size, 0, q->local, 0, (uint32_t)(q->id + 100) };
    memcpy(q->b, h, sizeof h);
}

/** @brief A simple reply: NDR, the return code, then n words of out fields from at; returns its size. */
static inline uint32_t ret_words(req *q, int32_t kr, const uint32_t *w, uint32_t n)
{
    uint32_t size = 36 + (kr ? 0 : 4 * n);
    head(q, size, false);
    memcpy(q->b + HDR, g_ndr, 8);
    wr32(q, BODY, (uint32_t)kr);
    if (!kr && n)
        memcpy(q->b + 36, w, 4 * n);
    return size;
}

static inline uint32_t ret_only(req *q, int32_t kr) { return ret_words(q, kr, NULL, 0); }

static inline bool fits(const req *q, uint32_t size) { return q->rcv >= size + 8; }

static inline void drop_rights(req *q)
{
    for (uint32_t i = 0; i < q->nr; i++)
        mac_ipc_right_drop(q->r[i]);
    q->nr = 0;
}

/** @brief An error reply that also destroys whatever the request carried. */
static inline uint32_t fail(req *q, int32_t kr)
{
    drop_rights(q);
    return ret_only(q, kr);
}

static inline uint32_t take_port(req *q, uint32_t off, uint32_t *mr)
{
    mac_right r = { 0, 0 };
    uint32_t disp = q->b[off + 10];
    if (q->null_ok && rd32(q, off) == 0) {
        if (q->nr < MAX_RIGHTS)
            q->r[q->nr++] = r;
        return 12;
    }
    if (mac_ipc_copyin(rd32(q, off), disp, &r)) {
        *mr = SEND_INVALID_RIGHT;
        return 0;
    }
    q->b[off + 10] = (uint8_t)r.type;
    if (q->nr < MAX_RIGHTS)
        q->r[q->nr++] = r;
    else
        mac_ipc_right_drop(r);
    return 12;
}

static inline uint32_t take_ool(req *q, uint32_t off, uint32_t *mr)
{
    uint64_t at = rd64(q, off);
    uint32_t size = rd32(q, off + 12);
    if (size && !mac_user_span(at, size, RL_VM_R)) {
        *mr = SEND_INVALID_MEMORY;
        return 0;
    }
    if (q->nool < MAX_RIGHTS) {
        q->ool_at[q->nool] = at;
        q->ool_size[q->nool++] = size;
    }
    return 16;
}

/**
 * @brief An out-of-line port array in a request (16 bytes: address, flags with the disposition, count): its rights are
 * taken as the kernel takes them, then destroyed, since no routine the layer answers keeps a port array (each of the
 * routines that take one fails, and the request is destroyed with them).
 */
static inline uint32_t take_ool_ports(req *q, uint32_t off, uint32_t *mr)
{
    uint64_t at = rd64(q, off);
    uint32_t n = rd32(q, off + 12), disp = q->b[off + 10];
    for (uint32_t i = 0; i < n; i++) {
        uint32_t name = 0;
        mac_right r;
        if (!mac_copyin(&name, at + 4ull * i, 4)) {
            *mr = SEND_INVALID_MEMORY;
            return 0;
        }
        if (name && name != 0xffffffffu) {
            if (mac_ipc_copyin(name, disp, &r)) {
                *mr = SEND_INVALID_RIGHT;
                return 0;
            }
            mac_ipc_right_drop(r);
        }
    }
    return 16;
}

/**
 * @brief The kernel's copyin of a complex request's descriptors (a descriptor count at 24, then 12-byte port and
 * 16-byte out-of-line descriptors); 0, or the mach_msg error that fails the send (the rights taken so far go back).
 */
static inline uint32_t take_descriptors(req *q)
{
    if (!(rd32(q, 0) & (uint32_t)BITS_COMPLEX))
        return 0;
    if (q->len < 28)
        return SEND_MSG_TOO_SMALL;
    q->ndesc = rd32(q, HDR);
    uint32_t off = 28, mr = 0;
    for (uint32_t i = 0; i < q->ndesc && !mr; i++) {
        if (off + 12 > q->len) {
            mr = SEND_MSG_TOO_SMALL;
            break;
        }
        uint8_t type = q->b[off + 11];
        uint32_t step = type == DESC_PORT  ? take_port(q, off, &mr)
                        : type == DESC_OOL ? take_ool(q, off, &mr)
                        : type == DESC_OOL_PORTS && q->null_ok ? take_ool_ports(q, off, &mr)
                                                               : 0;
        if (!step && !mr)
            mr = SEND_INVALID_TYPE;
        off += step;
    }
    if (mr)
        drop_rights(q);
    return mr;
}

static inline bool complex_ok(const req *q, uint32_t size)
{
    return (rd32(q, 0) & (uint32_t)BITS_COMPLEX) && q->ndesc == 1 && q->len == size;
}

static inline bool simple_ok(const req *q, uint32_t size) { return !(rd32(q, 0) & (uint32_t)BITS_COMPLEX) && q->len == size; }

/** @brief Maps n bytes of data fresh into the task as the kernel copies an out-of-line array out; 0 for none. */
static inline uint64_t map_out(const void *data, uint32_t n)
{
    if (!n)
        return 0;
    uint64_t at = mac_alloc(n, 3);
    if (at && !mac_copyout(at, data, n))
        at = 0;
    return at;
}

static inline void ool_desc(req *q, uint32_t off, uint64_t at, uint32_t size)
{
    wr64(q, off, at);
    q->b[off + 8] = 1;
    q->b[off + 9] = 1;
    q->b[off + 10] = 0;
    q->b[off + 11] = DESC_OOL;
    wr32(q, off + 12, at ? size : 0);
}

/** @brief Starts answering request buf of len bytes (reply port local, receive room rcv): the descriptors' rights are
 * taken as the kernel's copyin takes them; a nonzero return is the mach_msg error that fails the send. */
static inline uint32_t req_begin(req *q, uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv)
{
    memset(q, 0, sizeof *q);
    q->b = buf;
    q->len = len;
    q->local = local;
    q->id = id;
    q->rcv = rcv;
    q->null_ok = true;
    return take_descriptors(q);
}

/** @brief A reply moving one send right (r, copied out into the space when the reply fits) in a port descriptor. */
static inline uint32_t port_reply(req *q, mac_right r)
{
    uint32_t name = 0;
    if (fits(q, 40))
        name = mac_ipc_copyout(r);
    else
        mac_ipc_right_drop(r);
    head(q, 40, true);
    uint32_t w[4] = { 1, name, 0, (uint32_t)MAC_MSGT_MOVE_SEND << 16 };
    memcpy(q->b + HDR, w, sizeof w);
    return 40;
}

enum {
    EXC_TYPES = 14,
    EXC_MASK_VALID = 0x3ffe,
};

/** @brief A task's or thread's exception actions (exc_actions): per exception type the send right, behavior and
 * flavor; used is false for a thread that never had them set (its get answers no entries). */
typedef struct mac_exc {
    bool used;
    mac_right port[EXC_TYPES];
    int32_t behavior[EXC_TYPES];
    int32_t flavor[EXC_TYPES];
} mac_exc;

/** @brief Answers set (3413, 3613) or swap (3415, 3615) exception ports on x. */
uint32_t mac_exc_set(req *q, mac_exc *x, bool swap);
/** @brief Answers get exception ports (3414, 3614) or its info form (3460, 3630) on x. */
uint32_t mac_exc_get(req *q, mac_exc *x, bool info);
/** @brief Drops every right x holds and empties it. */
void mac_exc_clear(mac_exc *x);

/** @brief Whether flavor is a thread state flavor exception ports accept (VALID_THREAD_STATE_FLAVOR). */
bool mac_state_flavor_valid(int32_t flavor);

/** @brief The task's suspend count (task_suspend); a suspended thread waits while it or its own count is nonzero. */
uint32_t mac_task_suspended(void);

/** @brief Wakes threads parked at their safe points to look at their counts again. */
void mac_thread_wake(void);

/** @brief Kicks every other thread that runs guest code and waits until each is inside a trap or parked (task_suspend's
 * wait for the task's threads to stop). */
void mac_thread_stop_others(void);

/** @brief Counts work the threads' safe points must look at (a suspension, a hold, an exit or a new pc); a safe point
 * takes the table's lock only while there is some. */
void mac_thread_pending(int delta);

/** @brief The send rights to every thread of the task (task_threads), at most max of them; the total. */
uint32_t mac_thread_ports(mac_right *out, uint32_t max);

/** @brief A new thread that has not run (thread_create): a send right to its port, port 0 when there is no room. */
mac_right mac_thread_create(void);

#endif
