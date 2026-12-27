/**
 * @file srv_ndm.c
 * @brief Offline network daemon manager. Command numbers, masks and exclusive modes:
 * https://3dbrew.org/wiki/NDM_Services. Request and reply words for Enter/Leave/GetExclusiveState,
 * Set/GetScanInterval, GetRetryInterval, ResetDaemons and GetDefaultDaemons:
 * https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/source/services/ndm.c
 * The individual NDMU pages linked from NDM_Services specify the reply layouts for
 * LockState, UnlockState, SuspendDaemons, ResumeDaemons, SuspendScheduler, ResumeScheduler,
 * GetCurrentState, GetTargetState, QueryStatus, GetDaemonDisableCount, GetSchedulerDisableCount
 * and ClearHalfAwakeMacFilter. Counts are per process and total, equal on this single-process
 * guest. Relift completes suspension immediately and treats an unmatched resume as a no-op.
 * https://3dbrew.org/wiki/NDMU:GetScanInterval and https://3dbrew.org/wiki/NDMU:GetRetryInterval
 * specify 30 and 10. https://3dbrew.org/wiki/NDMU:GetDefaultDaemons specifies CEC | FRIENDS.
 * The default mask is configuration, not a list of running background tasks.
 */
#include "ctrsvc.h"
#include "services.h"

typedef struct ndm_state {
    uint64_t boot;
    uint32_t exclusive, scan, retry, defaults;
    uint32_t owner, disabled[4], scheduler, suspended;
} ndm_state;

enum { DEFAULT_DAEMONS = (1 << 0) | (1 << 3) };

static ndm_state N;

static int word(ctr_call *k, uint32_t v)
{
    k->cmd[2] = v;
    return ctr_reply(k, CTR_OK, 2);
}

static int exclusive(ctr_call *k)
{
    if (k->cmd[0] == 0x00030000u)
        return word(k, N.exclusive);
    if (!k->r.has_pid || (N.owner && N.owner != ctr_p.pid))
        return ctr_unsupported(k, "missing PID or state owned by another process");
    if (k->cmd[0] == 0x00010042u && k->cmd[1] <= 4)
        N.exclusive = k->cmd[1];
    else if (k->cmd[0] == 0x00020002u)
        N.exclusive = 0;
    else if (k->cmd[0] == 0x00040002u)
        N.owner = ctr_p.pid;
    else if (k->cmd[0] == 0x00050002u)
        N.owner = 0;
    else
        return ctr_unsupported(k, "unknown exclusive mode or malformed state request");
    return ctr_reply(k, CTR_OK, 1);
}

static int counts(ctr_call *k, uint32_t count)
{
    k->cmd[2] = count;
    k->cmd[3] = count;
    return ctr_reply(k, CTR_OK, 3);
}

static int daemons(ctr_call *k)
{
    if (k->r.normal != 1 || k->r.translate)
        return ctr_unsupported(k, "expected one daemon index or mask");
    uint32_t arg = k->cmd[1];
    if (k->r.id == 0xD || k->r.id == 0xE) {
        if (arg >= 4)
            return ctr_unsupported(k, "unknown daemon %u", arg);
        if (k->r.id == 0xD)
            return word(k, N.suspended & (1u << arg) ? 3 : 1);
        return counts(k, N.disabled[arg]);
    }
    if (arg & ~15u)
        return ctr_unsupported(k, "unknown daemon mask 0x%x", arg);
    for (unsigned i = 0; i < 4; i++) {
        uint32_t bit = 1u << i;
        if (!(arg & bit))
            continue;
        if (k->r.id == 6) {
            if (N.disabled[i] != UINT32_MAX)
                N.disabled[i]++;
            N.suspended |= bit;
        } else if (N.disabled[i] && !--N.disabled[i]) {
            N.suspended &= ~bit;
        }
    }
    return ctr_reply(k, CTR_OK, 1);
}

static int scheduler(ctr_call *k)
{
    if (k->cmd[0] == 0x000F0000u)
        return counts(k, N.scheduler);
    if (k->cmd[0] == 0x00080040u && k->cmd[1] <= 1) {
        if (N.scheduler != UINT32_MAX)
            N.scheduler++;
    } else if (k->cmd[0] == 0x00090000u) {
        if (N.scheduler)
            N.scheduler--;
    } else {
        return ctr_unsupported(k, "unknown scheduler flag or malformed request");
    }
    return ctr_reply(k, CTR_OK, 1);
}

static int interval(ctr_call *k)
{
    bool scan = k->r.id < 0x12;
    uint32_t *value = scan ? &N.scan : &N.retry;
    if (!(k->r.id & 1) && k->r.normal == 1 && !k->r.translate) {
        *value = k->cmd[1];
        return ctr_reply(k, CTR_OK, 1);
    }
    if ((k->r.id & 1) && !k->r.normal && !k->r.translate)
        return word(k, *value);
    return ctr_unsupported(k, "unsupported interval packet");
}

static int defaults(ctr_call *k)
{
    if (k->cmd[0] == 0x00160000u)
        return word(k, N.defaults);
    if (k->cmd[0] == 0x00140040u && !(k->cmd[1] & ~15u))
        N.defaults = k->cmd[1];
    else if (k->cmd[0] == 0x00150000u)
        N.defaults = DEFAULT_DAEMONS;
    else
        return ctr_unsupported(k, "unknown daemon mask or unsupported packet");
    return ctr_reply(k, CTR_OK, 1);
}

static int offline(ctr_call *k)
{
    if (k->r.normal || k->r.translate)
        return ctr_unsupported(k, "expected no arguments");
    if (k->r.id == 0x17)
        return ctr_reply(k, CTR_OK, 1);
    return word(k, 0);
}

/// coverage: 3ds/ipc ndm:u:0x0001 ndm:u:0x0002 ndm:u:0x0003 ndm:u:0x0004 ndm:u:0x0005 ndm:u:0x0006 ndm:u:0x0007 ndm:u:0x0008 ndm:u:0x0009 ndm:u:0x000A ndm:u:0x000B ndm:u:0x000D ndm:u:0x000E ndm:u:0x000F ndm:u:0x0010 ndm:u:0x0011 ndm:u:0x0012 ndm:u:0x0013 ndm:u:0x0014 ndm:u:0x0015 ndm:u:0x0016 ndm:u:0x0017
static const ctr_cmd ndm_cmds[] = {
    { 0x0001, "EnterExclusiveState", exclusive },
    { 0x0002, "LeaveExclusiveState", exclusive },
    { 0x0003, "QueryExclusiveMode", exclusive },
    { 0x0004, "LockState", exclusive },
    { 0x0005, "UnlockState", exclusive },
    { 0x0006, "SuspendDaemons", daemons },
    { 0x0007, "ResumeDaemons", daemons },
    { 0x0008, "SuspendScheduler", scheduler },
    { 0x0009, "ResumeScheduler", scheduler },
    { 0x000A, "GetCurrentState", offline },
    { 0x000B, "GetTargetState", offline },
    { 0x000C, "Stubbed", NULL },
    { 0x000D, "QueryStatus", daemons },
    { 0x000E, "GetDaemonDisableCount", daemons },
    { 0x000F, "GetSchedulerDisableCount", scheduler },
    { 0x0010, "SetScanInterval", interval },
    { 0x0011, "GetScanInterval", interval },
    { 0x0012, "SetRetryInterval", interval },
    { 0x0013, "GetRetryInterval", interval },
    { 0x0014, "OverrideDefaultDaemons", defaults },
    { 0x0015, "ResetDefaultDaemons", defaults },
    { 0x0016, "GetDefaultDaemons", defaults },
    { 0x0017, "ClearHalfAwakeMacFilter", offline },
};

static int ndm_handle(rl_ctx *c, ctr_session *s, uint32_t *cmd)
{
    if (N.boot != ctr_p.boot_ns)
        N = (ndm_state){ .boot = ctr_p.boot_ns, .scan = 30, .retry = 10, .defaults = DEFAULT_DAEMONS };
    return ctr_dispatch(c, s, cmd, ndm_cmds, sizeof ndm_cmds / sizeof ndm_cmds[0]);
}

static const char *ndm_name(uint32_t id) { return ctr_cmd_name(ndm_cmds, sizeof ndm_cmds / sizeof ndm_cmds[0], id); }

const ctr_service ctr_srv_ndm_u = { "ndm:u", ndm_handle, ndm_name };
