/**
 * @file mig_priv.c
 * @brief The host_priv (400 to 425), host_security (600, 601) and task_access (27000 to 27002) routines as the Mac
 * answers an ordinary process (oracle priv1.c, misc2.c, kext1.c and kext2.c on Mac14,3, macOS 26.4.1, arm64 and x86_64
 * under Rosetta). A process cannot get the host_priv port (host_get_host_priv_port needs root), and the kernel's
 * routines convert whatever port a request comes to, so each answers the same on the host, task, thread or processor
 * set port: once its request has the size and descriptors its MIG server checks, a routine that needs host_priv fails
 * its conversion (KERN_INVALID_HOST, or KERN_INVALID_ARGUMENT where the routine checks its own arguments first, and
 * KERN_NOT_SUPPORTED for thread_wire). vm_allocate_cpm, host_get_clock_control and the kmod routines are gone from the
 * kernel (MIG_BAD_ID), as are host_security and task_access: taskgated serves those on its own port.
 *
 * kext_request takes any port and parses its XML request, as OSKext does for an unprivileged caller: an empty request
 * is KERN_FAILURE; otherwise the reply carries a log array, with the Mac's messages for a request that is not
 * nul-terminated, does not parse, is no dictionary or names no predicate (log level from user_log_flags), and a request
 * with a predicate gets mig_kext.c's answer and response.
 */
#include "mig_kexts.h"
#include "mig_req.h"

#include <stdio.h>
#include <stdlib.h>

enum {
    KERN_INVALID_ARGUMENT = 4,
    KERN_FAILURE = 5,
    KERN_INVALID_HOST = 22,
    KERN_NOT_SUPPORTED = 46,
    KEXT_INVALID_ARGUMENT = (int32_t)0xdc008005,
    KEXT_BAD_DATA = (int32_t)0xdc008007,
    KEXT_SERIALIZATION = (int32_t)0xdc008008,
    KEXT_REQUEST_MAX = 1 << 20,
    LOG_MAX = 512,
};

/** @brief One host_priv routine: its request size, whether it is complex (one descriptor of type desc), and what a
 * process gets; size 0 for a routine the kernel does not have. */
typedef struct priv_rt {
    uint16_t size;
    bool complex;
    uint8_t desc;
    int32_t ret;
} priv_rt;

static const priv_rt g_rt[26] = {
    [0] = { 24, false, 0, KERN_INVALID_HOST },
    [1] = { 36, false, 0, KERN_INVALID_HOST },
    [2] = { 40, false, 0, KERN_INVALID_HOST },
    [3] = { 52, true, DESC_PORT, KERN_INVALID_HOST },
    [4] = { 68, true, DESC_PORT, KERN_INVALID_HOST },
    [5] = { 52, true, DESC_PORT, KERN_NOT_SUPPORTED },
    [7] = { 24, false, 0, KERN_INVALID_ARGUMENT },
    [12] = { 40, false, 0, KERN_INVALID_ARGUMENT },
    [13] = { 52, true, DESC_PORT, KERN_INVALID_ARGUMENT },
    [14] = { 60, true, DESC_PORT, KERN_INVALID_ARGUMENT },
    [15] = { 36, false, 0, KERN_INVALID_ARGUMENT },
    [16] = { 60, true, DESC_PORT, KERN_INVALID_ARGUMENT },
    [18] = { 68, true, DESC_PORT, KERN_INVALID_HOST },
    [19] = { 24, false, 0, KERN_INVALID_ARGUMENT },
    [20] = { 40, true, DESC_PORT, KERN_INVALID_ARGUMENT },
    [23] = { 40, true, DESC_PORT, KERN_INVALID_ARGUMENT },
    [24] = { 24, false, 0, KERN_INVALID_ARGUMENT },
    [25] = { 60, true, DESC_OOL, 0 },
};

/** @brief The log array OSKext hands back for msg (none for NULL) at the log level of flags, nul-terminated, into
 * out; its size. */
static uint32_t kext_log(char *out, size_t room, uint32_t flags, const char *msg)
{
    int n;
    if (!flags)
        n = snprintf(out, room, "<array ID=\"0\"></array>");
    else if (!msg || !(flags & 0xf))
        n = snprintf(out, room, "<array ID=\"0\"><array ID=\"1\"></array><array ID=\"2\"></array></array>");
    else if ((flags & 0xf) == 0xf)
        n = snprintf(out, room,
                     "<array ID=\"0\"><array ID=\"1\"><integer size=\"32\" ID=\"2\">0x1f</integer><integer size=\"32\" "
                     "ID=\"3\">0x49</integer></array><array ID=\"4\"><string ID=\"5\">User-space log flags changed from "
                     "0x0 to 0x%x.</string><string ID=\"6\">%s</string></array></array>",
                     (unsigned)flags, msg);
    else
        n = snprintf(out, room,
                     "<array ID=\"0\"><array ID=\"1\"><integer size=\"32\" ID=\"2\">0x49</integer></array><array "
                     "ID=\"3\"><string ID=\"4\">%s</string></array></array>",
                     msg);
    return n < 0 ? 0 : (uint32_t)n + 1 > room ? (uint32_t)room : (uint32_t)n + 1;
}

/** @brief The answer and log message OSKext gives the request text s of n bytes (nul-terminated or not). */
static int32_t kext_parse(const char *s, uint32_t n, const char **msg)
{
    if (s[n - 1]) {
        *msg = "Invalid request from user space (not nul-terminated).";
        return KEXT_BAD_DATA;
    }
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
        s++;
    if (!*s) {
        *msg = "Error unserializing request from user space: OSUnserializeXML: unexpected end of buffer near line 1\n.";
        return KEXT_SERIALIZATION;
    }
    if (strncmp(s, "<dict", 5) != 0) {
        bool element = s[0] == '<' && s[1] && strchr("adiksrt", s[1]) && strstr(s, "</");
        *msg = element ? "Error unserializing request from user space: not a dictionary."
                       : "Error unserializing request from user space: OSUnserializeXML: syntax error near line 1\n.";
        return KEXT_SERIALIZATION;
    }
    if (!strstr(s, "</dict>") && !strstr(s, "/>")) {
        *msg = "Error unserializing request from user space: OSUnserializeXML: syntax error near line 1\n.";
        return KEXT_SERIALIZATION;
    }
    *msg = strstr(s, "<key>Kext Request Predicate</key>") ? NULL
                                                           : "Recieved kext request from user space with no predicate.";
    return KEXT_INVALID_ARGUMENT;
}

/**
 * @brief kext_request (425): the request in an out-of-line descriptor whose size must match the count (MIG_TYPE_ERROR),
 * user_log_flags at 52. The reply has an empty response, the log array and OSKext's result.
 */
/// coverage: macos/mig 425
static uint32_t kext_request(req *q)
{
    uint32_t n = q->nool ? q->ool_size[0] : 0;
    if (rd32(q, 56) != n)
        return fail(q, MIG_TYPE_ERROR);
    if (!n)
        return ret_only(q, KERN_FAILURE);
    if (n > KEXT_REQUEST_MAX)
        return ret_only(q, KERN_FAILURE);
    char *s = malloc(n);
    if (!s || !mac_copyin(s, q->ool_at[0], n)) {
        free(s);
        return ret_only(q, KERN_FAILURE);
    }
    const char *msg = NULL;
    char *resp = NULL;
    uint32_t rn = 0;
    int32_t op = kext_parse(s, n, &msg);
    if (op == KEXT_INVALID_ARGUMENT && !msg)
        op = mac_kext_answer(s, &resp, &rn, &msg);
    char log[LOG_MAX];
    uint32_t ln = kext_log(log, sizeof log, rd32(q, 52), msg);
    free(s);
    bool room = fits(q, 80);
    uint64_t rat = room ? map_out(resp, rn) : 0;
    free(resp);
    uint64_t at = room ? map_out(log, ln) : 0;
    head(q, 80, true);
    wr32(q, HDR, 2);
    ool_desc(q, 28, rat, rat ? rn : 0);
    ool_desc(q, 44, at, ln);
    put_ndr(q->b + 60);
    wr32(q, 68, rat ? rn : 0);
    wr32(q, 72, at ? ln : 0);
    wr32(q, 76, (uint32_t)op);
    return 80;
}

/// coverage: macos/mig 400 401 402 403 404 405 407 412 413 414 415 416 418 419 420 423 424
static uint32_t refused(req *q, const priv_rt *r) { return fail(q, r->ret); }

uint32_t mac_mig_priv(uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, uint32_t *mr)
{
    req q;
    if ((*mr = req_begin(&q, buf, len, local, id, rcv)) != 0)
        return 0;
    if (id == 600 || id == 601 || (id >= 27000 && id <= 27002))
        return fail(&q, MIG_BAD_ID);
    const priv_rt *r = id >= 400 && id <= 425 ? &g_rt[id - 400] : NULL;
    if (!r || !r->size)
        return fail(&q, MIG_BAD_ID);
    if (r->complex ? !complex_ok(&q, r->size) : !simple_ok(&q, r->size))
        return fail(&q, MIG_BAD_ARGUMENTS);
    if (r->complex && q.b[39] != r->desc)
        return fail(&q, MIG_TYPE_ERROR);
    return id == 425 ? kext_request(&q) : refused(&q, r);
}
