/**
 * @file mig_port.c
 * @brief The mach_port MIG subsystem (routines 3200 to 3242) sent to the task port, answered on the task's name space
 * (mach_space.c) as xnu-12377's mach_port.c and mach_debug.c answer them, in the reply layouts libSystem's stubs expect
 * (mach_port.defs, pack 4). Every answer was checked against the Mac (oracle migport.c, migport2.c, migport3.c,
 * migport4.c and spaceinfo.c on Mac14,3, macOS 26.4.1). The request checks are the generated server's: a wrong size or
 * a complex bit where none belongs is MIG_BAD_ARGUMENTS, a wrong descriptor MIG_TYPE_ERROR. Port descriptors in a
 * request are taken out of the space before the routine runs, as the kernel's message copyin does (a failure there
 * fails the send with MACH_SEND_INVALID_RIGHT); a failed routine destroys them with the request. Out-of-line arrays in
 * a reply are mapped fresh into the task; a reply too large to receive hands out neither its arrays nor its rights.
 */
#include "mac_priv.h"
#include "mach_ipc.h"
#include "mhost.h"

#include <stdlib.h>
#include <string.h>

enum {
    HDR = 24,
    BODY = 32,
    MIG_TYPE_ERROR = -300,
    MIG_BAD_ARGUMENTS = -304,
    MIG_BAD_ID = -303,
    KERN_NOT_SUPPORTED = 46,
    SEND_INVALID_RIGHT = 0x1000000a,
    SEND_INVALID_MEMORY = 0x1000000c,
    SEND_MSG_TOO_SMALL = 0x10000008,
    SEND_INVALID_TYPE = 0x1000000f,
    BITS_COMPLEX = (int32_t)0x80000000,
    DESC_PORT = 0,
    DESC_OOL = 1,
    MAX_RIGHTS = 4,
    INFO_MAX = 17,
    TRAILER_MAX = 68,
    OTYPE_THREAD = 1,
    OTYPE_TASK = 2,
    OTYPE_HOST = 3,
    OTYPE_SEMAPHORE = 23,
    OTYPE_CLOCK = 25,
    MPO_QLIMIT = 0x02,
    NAME_INFO = 28,
};

#define MAC_PORT_DEAD 0xffffffffu
#define VALID(n) ((n) != 0 && (n) != MAC_PORT_DEAD)

/** @brief NDR_record as the Mac's kernel writes it. */
static const uint8_t g_ndr[8] = { 0, 0, 0, 0, 1, 0, 0, 0 };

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
} req;

static uint32_t rd32(const req *q, uint32_t off)
{
    uint32_t v = 0;
    memcpy(&v, q->b + off, 4);
    return v;
}

static uint64_t rd64(const req *q, uint32_t off)
{
    uint64_t v = 0;
    memcpy(&v, q->b + off, 8);
    return v;
}

static void wr32(req *q, uint32_t off, uint32_t v) { memcpy(q->b + off, &v, 4); }

static void wr64(req *q, uint32_t off, uint64_t v) { memcpy(q->b + off, &v, 8); }

static void head(req *q, uint32_t size, bool complex)
{
    uint32_t h[6] = { complex ? 0x80001200u : 0x1200u, size, 0, q->local, 0, (uint32_t)(q->id + 100) };
    memcpy(q->b, h, sizeof h);
}

/** @brief A simple reply: NDR, the return code, then n words of out fields from at; returns its size. */
static uint32_t ret_words(req *q, int32_t kr, const uint32_t *w, uint32_t n)
{
    uint32_t size = 36 + (kr ? 0 : 4 * n);
    head(q, size, false);
    memcpy(q->b + HDR, g_ndr, 8);
    wr32(q, BODY, (uint32_t)kr);
    if (!kr && n)
        memcpy(q->b + 36, w, 4 * n);
    return size;
}

static uint32_t ret_only(req *q, int32_t kr) { return ret_words(q, kr, NULL, 0); }

static bool fits(const req *q, uint32_t size) { return q->rcv >= size + 8; }

static void drop_rights(req *q)
{
    for (uint32_t i = 0; i < q->nr; i++)
        mac_ipc_right_drop(q->r[i]);
    q->nr = 0;
}

/** @brief An error reply that also destroys whatever the request carried. */
static uint32_t fail(req *q, int32_t kr)
{
    drop_rights(q);
    return ret_only(q, kr);
}

static uint32_t take_port(req *q, uint32_t off, uint32_t *mr)
{
    mac_right r;
    uint32_t disp = q->b[off + 10];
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

static uint32_t take_ool(req *q, uint32_t off, uint32_t *mr)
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
 * @brief The kernel's copyin of a complex request's descriptors (a descriptor count at 24, then 12-byte port and
 * 16-byte out-of-line descriptors); 0, or the mach_msg error that fails the send (the rights taken so far go back).
 */
static uint32_t take_descriptors(req *q)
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
        uint32_t step = type == DESC_PORT ? take_port(q, off, &mr) : type == DESC_OOL ? take_ool(q, off, &mr) : 0;
        if (!step && !mr)
            mr = SEND_INVALID_TYPE;
        off += step;
    }
    if (mr)
        drop_rights(q);
    return mr;
}

static bool complex_ok(const req *q, uint32_t size)
{
    return (rd32(q, 0) & (uint32_t)BITS_COMPLEX) && q->ndesc == 1 && q->len == size;
}

static bool simple_ok(const req *q, uint32_t size) { return !(rd32(q, 0) & (uint32_t)BITS_COMPLEX) && q->len == size; }

/** @brief Maps n bytes of data fresh into the task as the kernel copies an out-of-line array out; 0 for none. */
static uint64_t map_out(const void *data, uint32_t n)
{
    if (!n)
        return 0;
    uint64_t at = mac_alloc(n, 3);
    if (at && !mac_copyout(at, data, n))
        at = 0;
    return at;
}

static void ool_desc(req *q, uint32_t off, uint64_t at, uint32_t size)
{
    wr64(q, off, at);
    q->b[off + 8] = 1;
    q->b[off + 9] = 1;
    q->b[off + 10] = 0;
    q->b[off + 11] = DESC_OOL;
    wr32(q, off + 12, at ? size : 0);
}

/// coverage: macos/mig 3200
static uint32_t names(req *q)
{
    uint32_t n = mac_ipc_names(NULL, NULL, 0);
    uint32_t *nm = calloc(n + 1, 4), *ty = calloc(n + 1, 4);
    if (nm && ty)
        n = mac_ipc_names(nm, ty, n);
    uint64_t a1 = 0, a2 = 0;
    if (nm && ty && fits(q, 76)) {
        a1 = map_out(nm, 4 * n);
        a2 = map_out(ty, 4 * n);
    }
    free(nm);
    free(ty);
    if (n && (!a1 || !a2) && fits(q, 76))
        return ret_only(q, MAC_KERN_RESOURCE_SHORTAGE);
    head(q, 76, true);
    wr32(q, HDR, 2);
    ool_desc(q, 28, a1, 4 * n);
    ool_desc(q, 44, a2, 4 * n);
    memcpy(q->b + 60, g_ndr, 8);
    wr32(q, 68, a1 ? n : 0);
    wr32(q, 72, a1 ? n : 0);
    return 76;
}

/// coverage: macos/mig 3211
static uint32_t set_status(req *q)
{
    uint32_t n = 0, ps = rd32(q, BODY);
    int32_t kr = mac_ipc_set_members(ps, NULL, 0, &n);
    if (kr)
        return ret_only(q, kr);
    uint32_t *m = calloc(n + 1, 4);
    if (!m || mac_ipc_set_members(ps, m, n, &n)) {
        free(m);
        return ret_only(q, MAC_KERN_RESOURCE_SHORTAGE);
    }
    uint64_t at = fits(q, 56) ? map_out(m, 4 * n) : 0;
    free(m);
    head(q, 56, true);
    wr32(q, HDR, 1);
    ool_desc(q, 28, at, 4 * n);
    memcpy(q->b + 44, g_ndr, 8);
    wr32(q, 52, at ? n : 0);
    return 56;
}

/**
 * @brief mach_port_space_info (3223): the table as mach_debug.c fills it, index 0 named 0xff, then every entry with
 * its name, type and user references, free entries with their free-list link; out of line, 28 bytes a row. The
 * genno mask is 0xff and the table size the space's own (relift sizes its table in powers of two from 64, the Mac in
 * pages); the splay tree is empty.
 */
/// coverage: macos/mig 3223
static uint32_t space_info(req *q)
{
    uint32_t n = mac_ipc_space_table(NULL, 0);
    mac_ipc_name_info *t = calloc(n + 1, sizeof *t);
    if (t)
        n = mac_ipc_space_table(t, n);
    uint64_t at = t && fits(q, 100) ? map_out(t, NAME_INFO * n) : 0;
    free(t);
    head(q, 100, true);
    wr32(q, HDR, 2);
    ool_desc(q, 28, at, NAME_INFO * n);
    ool_desc(q, 44, 0, 0);
    memcpy(q->b + 60, g_ndr, 8);
    uint32_t info[8] = { 0xff, n, 0, 0, 0, 0, at ? n : 0, 0 };
    memcpy(q->b + 68, info, sizeof info);
    return 100;
}

/// coverage: macos/mig 3235
static uint32_t space_basic(req *q)
{
    uint32_t size = 0, inuse = 0;
    mac_ipc_space_basic(&size, &inuse);
    uint32_t w[6] = { 0xff, size, 0, inuse, 0, 0 };
    return ret_words(q, 0, w, 6);
}

/// coverage: macos/mig 3201
static uint32_t port_type(req *q)
{
    uint32_t t = 0;
    int32_t kr = mac_ipc_type(rd32(q, BODY), &t);
    return ret_words(q, kr, &t, 1);
}

/**
 * @brief mach_port_allocate_full's checks, which allocate, allocate_name and allocate_qos share: a requested name must
 * be valid, a preallocated message is refused past the largest size or for anything but a receive right and then
 * dropped, a dead name always gets a fresh name.
 */
static int32_t alloc_full(uint32_t right, uint32_t qos[2], uint32_t *name)
{
    bool named = qos[0] & 1;
    if (named && !VALID(*name))
        return MAC_KERN_INVALID_VALUE;
    if (qos[0] & 2) {
        if (qos[1] > 0xffffffffu - TRAILER_MAX)
            return MAC_KERN_RESOURCE_SHORTAGE;
        if (right != MAC_RIGHT_RECEIVE)
            return MAC_KERN_INVALID_VALUE;
        qos[0] &= ~2u;
    }
    if (right == MAC_RIGHT_DEAD_NAME || !named)
        return mac_ipc_allocate(right, name);
    return mac_ipc_allocate_name(right, *name);
}

/// coverage: macos/mig 3203
static uint32_t allocate_name(req *q)
{
    uint32_t name = rd32(q, 36), qos[2] = { 1, 0 };
    if (!VALID(name))
        return ret_only(q, MAC_KERN_INVALID_VALUE);
    return ret_only(q, alloc_full(rd32(q, BODY), qos, &name));
}

/// coverage: macos/mig 3204
static uint32_t allocate(req *q)
{
    uint32_t name = 0, qos[2] = { 0, 0 };
    int32_t kr = alloc_full(rd32(q, BODY), qos, &name);
    return ret_words(q, kr, &name, 1);
}

static uint32_t qos_reply(req *q, int32_t kr, const uint32_t qos[2], uint32_t name)
{
    uint32_t w[3] = { qos[0], qos[1], name };
    return ret_words(q, kr, w, 3);
}

/// coverage: macos/mig 3219
static uint32_t allocate_qos(req *q)
{
    uint32_t qos[2] = { rd32(q, 36), rd32(q, 40) }, name = 0;
    if (qos[0] & 1)
        return ret_only(q, MAC_KERN_INVALID_ARGUMENT);
    int32_t kr = alloc_full(rd32(q, BODY), qos, &name);
    return qos_reply(q, kr, qos, name);
}

/** @brief mach_port_allocate_full (3220): the prototype port descriptor at 28 must arrive as a send right, and must
 * be null; the right, qos and name follow the NDR record at 48. */
/// coverage: macos/mig 3220
static uint32_t allocate_full(req *q)
{
    if (!complex_ok(q, 64))
        return fail(q, MIG_BAD_ARGUMENTS);
    if (q->b[39] != DESC_PORT || q->b[38] != MAC_MSGT_MOVE_SEND)
        return fail(q, MIG_TYPE_ERROR);
    if (rd32(q, 28) != 0)
        return fail(q, MAC_KERN_INVALID_VALUE);
    uint32_t qos[2] = { rd32(q, 52), rd32(q, 56) }, name = rd32(q, 60);
    int32_t kr = alloc_full(rd32(q, 48), qos, &name);
    return qos_reply(q, kr, qos, name);
}

/// coverage: macos/mig 3205
static uint32_t destroy(req *q) { return ret_only(q, mac_ipc_destroy(rd32(q, BODY))); }

/// coverage: macos/mig 3206
static uint32_t deallocate(req *q) { return ret_only(q, mac_ipc_deallocate(rd32(q, BODY))); }

/// coverage: macos/mig 3207
static uint32_t get_refs(req *q)
{
    uint32_t u = 0;
    int32_t kr = mac_ipc_get_refs(rd32(q, BODY), rd32(q, 36), &u);
    return ret_words(q, kr, &u, 1);
}

/// coverage: macos/mig 3208
static uint32_t mod_refs(req *q) { return ret_only(q, mac_ipc_mod_refs(rd32(q, BODY), rd32(q, 36), (int32_t)rd32(q, 40))); }

/** @brief The trailer size a peek asks for: format 0 with no, seqno, sender or audit elements; 0 for more. */
static uint32_t trailer_size(uint32_t type)
{
    static const uint32_t size[4] = { 8, 12, 20, 52 };
    uint32_t e = type >> 24 & 0xf;
    return e < 4 ? size[e] : 0;
}

static void sender_trailer(uint32_t t[13], uint32_t seqno, bool kernel)
{
    memset(t, 0, 13 * 4);
    t[1] = 8;
    t[2] = seqno;
    mh_identity ids;
    if (kernel || mh_ids(&ids) != 0) {
        t[4] = 1;
        return;
    }
    uint32_t s[10] = { ids.euid, ids.egid, ids.ruid, ids.euid, ids.egid, ids.ruid, ids.rgid, ids.pid, ids.sid, 1 };
    memcpy(t + 3, s, sizeof s);
}

/**
 * @brief mach_port_peek (3209): the message with the given sequence number (0: the first) on a receive right, its
 * seqno, size as the kernel holds it (8 more than sent: the kernel header's wider port fields) and id, and the trailer
 * asked for. The trailer's own size field reads 8 whatever is asked, as on the Mac; the sender and audit tokens are
 * the kernel's for a notification and the task's own for a message it sent itself.
 */
/// coverage: macos/mig 3209
static uint32_t peek(req *q)
{
    uint32_t name = rd32(q, BODY), type = rd32(q, 36), seqno = rd32(q, 40), cnt = rd32(q, 44);
    if (cnt > TRAILER_MAX)
        cnt = TRAILER_MAX;
    if (!VALID(name))
        return ret_only(q, MAC_KERN_INVALID_RIGHT);
    uint32_t ts = trailer_size(type);
    if (!ts || ts > cnt)
        return ret_only(q, MAC_KERN_INVALID_VALUE);
    mac_ipc_peeked m;
    int32_t kr = mac_ipc_peek(name, &seqno, &m);
    if (kr)
        return ret_only(q, kr);
    uint32_t t[13], w[4] = { seqno, m.size + 8, (uint32_t)m.id, ts };
    sender_trailer(t, seqno, m.kernel);
    ret_words(q, 0, w, 4);
    memcpy(q->b + 52, t, ts);
    head(q, 52 + ts, false);
    return 52 + ts;
}

/// coverage: macos/mig 3210
static uint32_t set_mscount(req *q) { return ret_only(q, mac_ipc_set_mscount(rd32(q, BODY), rd32(q, 36))); }

/// coverage: macos/mig 3216
static uint32_t set_seqno(req *q) { return ret_only(q, mac_ipc_set_seqno(rd32(q, BODY), rd32(q, 36))); }

/// coverage: macos/mig 3212
static uint32_t move_member(req *q) { return ret_only(q, mac_ipc_move_member(rd32(q, BODY), rd32(q, 36))); }

/// coverage: macos/mig 3226
static uint32_t insert_member(req *q) { return ret_only(q, mac_ipc_insert_member(rd32(q, BODY), rd32(q, 36))); }

/// coverage: macos/mig 3227
static uint32_t extract_member(req *q) { return ret_only(q, mac_ipc_extract_member(rd32(q, BODY), rd32(q, 36))); }

/** @brief mach_port_insert_right (3214): the right the port descriptor at 28 brought goes under the name at 48. */
/// coverage: macos/mig 3214
static uint32_t insert_right(req *q)
{
    if (!complex_ok(q, 52))
        return fail(q, MIG_BAD_ARGUMENTS);
    if (q->b[39] != DESC_PORT)
        return fail(q, MIG_TYPE_ERROR);
    uint32_t name = rd32(q, 48);
    mac_right r = q->r[0];
    if (!VALID(name))
        return fail(q, MAC_KERN_INVALID_VALUE);
    if (!VALID(r.port))
        return fail(q, MAC_KERN_INVALID_CAPABILITY);
    q->nr = 0;
    return ret_only(q, mac_ipc_copyout_name(r, name));
}

/**
 * @brief mach_port_extract_right (3215): the right is taken from the space as a send would take it and handed back in
 * a port descriptor (a complex reply, no return code), so it lands under the name it merges with or a fresh one. A
 * reply too large to receive destroys the right, as on the Mac.
 */
/// coverage: macos/mig 3215
static uint32_t extract_right(req *q)
{
    uint32_t name = rd32(q, BODY), msgt = rd32(q, 36);
    if (msgt < MAC_MSGT_MOVE_RECEIVE || msgt > MAC_MSGT_MAKE_SEND_ONCE)
        return ret_only(q, MAC_KERN_INVALID_VALUE);
    if (!VALID(name))
        return ret_only(q, MAC_KERN_INVALID_RIGHT);
    mac_right r;
    int32_t kr = mac_ipc_copyin(name, msgt, &r);
    if (kr)
        return ret_only(q, kr);
    uint32_t out = 0;
    if (fits(q, 40))
        out = mac_ipc_copyout(r);
    else
        mac_ipc_right_drop(r);
    head(q, 40, true);
    uint32_t w[4] = { 1, out, 0, r.type << 16 };
    memcpy(q->b + HDR, w, sizeof w);
    return 40;
}

/// coverage: macos/mig 3217
static uint32_t get_attributes(req *q)
{
    uint32_t info[INFO_MAX] = { 0 }, cnt = rd32(q, 40);
    if (cnt > INFO_MAX)
        cnt = INFO_MAX;
    int32_t kr = mac_ipc_get_attributes(rd32(q, BODY), (int32_t)rd32(q, 36), info, &cnt);
    uint32_t w[1 + INFO_MAX] = { cnt };
    memcpy(w + 1, info, 4 * cnt);
    return ret_words(q, kr, w, 1 + cnt);
}

static bool info_ok(const req *q)
{
    if ((rd32(q, 0) & (uint32_t)BITS_COMPLEX) || q->len < 44 || q->len > 44 + 4 * INFO_MAX)
        return false;
    uint32_t cnt = rd32(q, 40);
    return cnt <= INFO_MAX && q->len == 44 + 4 * cnt;
}

/// coverage: macos/mig 3218
static uint32_t set_attributes(req *q)
{
    if (!info_ok(q))
        return ret_only(q, MIG_BAD_ARGUMENTS);
    uint32_t info[INFO_MAX] = { 0 }, cnt = rd32(q, 40);
    memcpy(info, q->b + 44, 4 * cnt);
    return ret_only(q, mac_ipc_set_attributes(rd32(q, BODY), (int32_t)rd32(q, 36), info, cnt));
}

/// coverage: macos/mig 3242
static uint32_t assert_attributes(req *q)
{
    if (!info_ok(q))
        return ret_only(q, MIG_BAD_ARGUMENTS);
    uint32_t info[INFO_MAX] = { 0 }, cnt = rd32(q, 40);
    memcpy(info, q->b + 44, 4 * cnt);
    return ret_only(q, mac_ipc_assert_attributes(rd32(q, BODY), (int32_t)rd32(q, 36), info, cnt));
}

/// coverage: macos/mig 3221
static uint32_t set_port_space(req *q) { return ret_only(q, MAC_KERN_SUCCESS); }

/// coverage: macos/mig 3222
static uint32_t get_srights(req *q)
{
    uint32_t n = 0;
    int32_t kr = mac_ipc_get_srights(rd32(q, BODY), &n);
    return ret_words(q, kr, &n, 1);
}

/** @brief mach_port_dnrequest_info (3224): the dead-name request table of a receive right, total and used; the space
 * keeps no dead-name requests yet (mach_port_request_notification is not answered), so both are 0 as for any port
 * that never had one. */
/// coverage: macos/mig 3224
static uint32_t dnrequest_info(req *q)
{
    uint32_t w[2] = { 0, 0 };
    return ret_words(q, mac_ipc_receive_kr(rd32(q, BODY)), w, 2);
}

/// coverage: macos/mig 3228
static uint32_t get_context(req *q)
{
    uint64_t c = 0;
    int32_t kr = mac_ipc_get_context(rd32(q, BODY), &c);
    uint32_t w[2] = { (uint32_t)c, (uint32_t)(c >> 32) };
    return ret_words(q, kr, w, 2);
}

/// coverage: macos/mig 3229
static uint32_t set_context(req *q) { return ret_only(q, mac_ipc_set_context(rd32(q, BODY), rd64(q, 36))); }

static uint32_t otype(mac_ko ko)
{
    switch (ko) {
    case MAC_KO_TASK: return OTYPE_TASK;
    case MAC_KO_THREAD: return OTYPE_THREAD;
    case MAC_KO_HOST: return OTYPE_HOST;
    case MAC_KO_CLOCK: return OTYPE_CLOCK;
    case MAC_KO_SEMAPHORE: return OTYPE_SEMAPHORE;
    default: return 0xffffffffu;
    }
}

/** @brief mach_port_kobject (3230) and mach_port_kobject_description (3239): the kernel object type of a send or
 * receive right (IPC_OTYPE_UNKNOWN for a port a task receives on, and for the bootstrap port, launchd's on the Mac);
 * the address is 0 as a release kernel gives it, the description empty for every kind relift serves. */
/// coverage: macos/mig 3230 3239
static uint32_t kobject(req *q)
{
    mac_ko ko = MAC_KO_NONE;
    int32_t kr = mac_ipc_kobject_kind(rd32(q, BODY), &ko);
    uint32_t w[6] = { otype(ko), 0, 0, 0, 1, 0 };
    return ret_words(q, kr, w, q->id == 3230 ? 3 : 6);
}

/**
 * @brief mach_port_construct (3231). The options come in an out-of-line descriptor that must be 24 bytes. The Mac's
 * kernel hands the routine its copy object where the options should be, so every option the caller sets is ignored:
 * the routine reads the copy's type (2, a kernel buffer) as the flags, MPO_QLIMIT, and its padding as a queue limit
 * of 0 (oracle migport3.c: guard, strict, insert-send, service and unused bits alike give a plain receive right with
 * a queue limit of 0 and the context as its context). relift gives the same.
 */
/// coverage: macos/mig 3231
static uint32_t construct(req *q)
{
    if (!complex_ok(q, 60))
        return fail(q, MIG_BAD_ARGUMENTS);
    if (q->b[39] != DESC_OOL || rd32(q, 40) != 24)
        return fail(q, MIG_TYPE_ERROR);
    uint8_t opt[24] = { MPO_QLIMIT };
    uint32_t name = 0;
    int32_t kr = mac_ipc_construct(opt, rd64(q, 52), &name);
    return ret_words(q, kr, &name, 1);
}

/// coverage: macos/mig 3232
static uint32_t destruct(req *q) { return ret_only(q, mac_ipc_destruct(rd32(q, BODY), (int32_t)rd32(q, 36), rd64(q, 40))); }

/// coverage: macos/mig 3233
static uint32_t guard(req *q) { return ret_only(q, mac_ipc_guard(rd32(q, BODY), rd64(q, 36), rd32(q, 44) ? 1 : 0)); }

/// coverage: macos/mig 3234
static uint32_t unguard(req *q) { return ret_only(q, mac_ipc_unguard(rd32(q, BODY), rd64(q, 36))); }

/// coverage: macos/mig 3237
static uint32_t guard_flags(req *q) { return ret_only(q, mac_ipc_guard(rd32(q, BODY), rd64(q, 36), rd64(q, 44))); }

/// coverage: macos/mig 3238
static uint32_t swap_guard(req *q) { return ret_only(q, mac_ipc_swap_guard(rd32(q, BODY), rd64(q, 36), rd64(q, 44))); }

/** @brief mach_port_special_reply_port_reset_link (3236) exists only on development kernels: KERN_NOT_SUPPORTED. */
/// coverage: macos/mig 3236
static uint32_t reset_link(req *q) { return ret_only(q, KERN_NOT_SUPPORTED); }

/** @brief mach_port_is_connection_for_service (3240): no port of the space is a service port (construct refuses to
 * make one, as for any process without the entitlement), so a live receive right is KERN_INVALID_CAPABILITY. */
/// coverage: macos/mig 3240
static uint32_t is_connection(req *q)
{
    uint32_t conn = rd32(q, BODY), svc = rd32(q, 36);
    if (!VALID(conn) || !VALID(svc))
        return ret_only(q, MAC_KERN_INVALID_NAME);
    int32_t kr = mac_ipc_receive_kr(svc);
    return ret_only(q, kr ? kr : MAC_KERN_INVALID_CAPABILITY);
}

/// coverage: macos/mig 3241
static uint32_t service_info(req *q)
{
    uint32_t name = rd32(q, BODY);
    if (!VALID(name))
        return ret_only(q, MAC_KERN_INVALID_RIGHT);
    int32_t kr = mac_ipc_receive_kr(name);
    return ret_only(q, kr ? kr : MAC_KERN_INVALID_CAPABILITY);
}

/** @brief mach_port_rename (3202) and mach_port_kernel_object (3225) are gone from the Mac's kernel: MIG_BAD_ID. */
/// coverage: macos/mig 3202 3225
static uint32_t gone(req *q) { return fail(q, MIG_BAD_ID); }

/**
 * @brief mach_port_request_notification (3213): the notify send-once right in the port descriptor at 28, the name at
 * 48, the notification id at 52 and the sync value at 56. The reply moves the send-once right the request replaced
 * back in a port descriptor (name 0 when there was none), as the Mac's does; a failed request answers its return code
 * and destroys the notify right.
 */
/// coverage: macos/mig 3213
static uint32_t request_notification(req *q)
{
    if (!complex_ok(q, 60))
        return fail(q, MIG_BAD_ARGUMENTS);
    if (q->b[39] != DESC_PORT || q->b[38] != MAC_MSGT_MOVE_SEND_ONCE)
        return fail(q, MIG_TYPE_ERROR);
    mac_right prev, notify = q->r[0];
    int32_t kr = mac_ipc_request_notification(rd32(q, 48), (int32_t)rd32(q, 52), rd32(q, 56), notify, &prev);
    if (kr)
        return fail(q, kr);
    q->nr = 0;
    uint32_t out = 0;
    if (fits(q, 40))
        out = mac_ipc_copyout(prev);
    else
        mac_ipc_right_drop(prev);
    head(q, 40, true);
    uint32_t w[4] = { 1, out, 0, (uint32_t)MAC_MSGT_MOVE_SEND_ONCE << 16 };
    memcpy(q->b + HDR, w, sizeof w);
    return 40;
}

typedef uint32_t handler(req *q);

/** @brief A routine: its handler and the exact request size its server checks (0: the handler checks). */
typedef struct route {
    handler *fn;
    uint16_t size;
} route;

static const route g_routes[43] = {
    [0] = { names, 24 },          [1] = { port_type, 36 },       [2] = { gone, 0 },
    [3] = { allocate_name, 40 },  [4] = { allocate, 36 },        [5] = { destroy, 36 },
    [6] = { deallocate, 36 },     [7] = { get_refs, 40 },        [8] = { mod_refs, 44 },
    [9] = { peek, 48 },           [10] = { set_mscount, 40 },    [11] = { set_status, 36 },
    [12] = { move_member, 40 },   [13] = { request_notification, 0 }, [14] = { insert_right, 0 },
    [15] = { extract_right, 40 }, [16] = { set_seqno, 40 },      [17] = { get_attributes, 44 },
    [18] = { set_attributes, 0 }, [19] = { allocate_qos, 44 },   [20] = { allocate_full, 0 },
    [21] = { set_port_space, 36 }, [22] = { get_srights, 36 },   [23] = { space_info, 24 },
    [24] = { dnrequest_info, 36 }, [25] = { gone, 0 },           [26] = { insert_member, 40 },
    [27] = { extract_member, 40 }, [28] = { get_context, 36 },   [29] = { set_context, 44 },
    [30] = { kobject, 36 },       [31] = { construct, 0 },       [32] = { destruct, 48 },
    [33] = { guard, 48 },         [34] = { unguard, 44 },        [35] = { space_basic, 24 },
    [36] = { reset_link, 36 },    [37] = { guard_flags, 52 },    [38] = { swap_guard, 52 },
    [39] = { kobject, 36 },       [40] = { is_connection, 40 },  [41] = { service_info, 36 },
    [42] = { assert_attributes, 0 },
};

uint32_t mac_mig_port(uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, uint32_t *mr)
{
    req q;
    memset(&q, 0, sizeof q);
    q.b = buf;
    q.len = len;
    q.local = local;
    q.id = id;
    q.rcv = rcv;
    *mr = take_descriptors(&q);
    if (*mr)
        return 0;
    const route *r = &g_routes[id - 3200];
    if (r->size && !simple_ok(&q, r->size))
        return fail(&q, MIG_BAD_ARGUMENTS);
    return r->fn(&q);
}
