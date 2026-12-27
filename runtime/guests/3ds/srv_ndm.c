/**
 * @file srv_ndm.c
 * @brief Offline network daemon manager. Command numbers, masks and exclusive modes:
 * https://3dbrew.org/wiki/NDM_Services. Request and reply words for Enter/Leave/GetExclusiveState,
 * Set/GetScanInterval, GetRetryInterval, ResetDaemons and GetDefaultDaemons:
 * https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/source/services/ndm.c
 * Relift runs no background daemons. No default scan or retry timing is assumed.
 */
#include "ctrsvc.h"
#include "services.h"

typedef struct ndm_state {
    uint64_t boot;
    uint32_t exclusive, scan, retry, defaults;
    bool has_scan, has_retry;
} ndm_state;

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
    if (k->cmd[0] == 0x00010042u && k->r.has_pid && k->cmd[1] == 2 && !N.exclusive)
        N.exclusive = 2;
    else if (k->cmd[0] == 0x00020002u && k->r.has_pid && N.exclusive == 2)
        N.exclusive = 0;
    else
        return ctr_unsupported(k, "exclusive transition outside the libctru local communications sequence");
    return ctr_reply(k, CTR_OK, 1);
}

static int interval(ctr_call *k)
{
    bool scan = k->r.id < 0x12;
    uint32_t *value = scan ? &N.scan : &N.retry;
    bool *set = scan ? &N.has_scan : &N.has_retry;
    if (!(k->r.id & 1) && k->r.normal == 1 && !k->r.translate) {
        *value = k->cmd[1];
        *set = true;
        return ctr_reply(k, CTR_OK, 1);
    }
    if ((k->r.id & 1) && !k->r.normal && !k->r.translate && *set)
        return word(k, *value);
    return ctr_unsupported(k, "unknown initial interval or unsupported packet");
}

static int defaults(ctr_call *k)
{
    if (k->cmd[0] == 0x00160000u)
        return word(k, N.defaults);
    if (k->cmd[0] == 0x00140040u && !(k->cmd[1] & ~15u))
        N.defaults = k->cmd[1];
    else if (k->cmd[0] == 0x00150000u)
        N.defaults = 0;
    else
        return ctr_unsupported(k, "unknown daemon mask or unsupported packet");
    return ctr_reply(k, CTR_OK, 1);
}

static int current(ctr_call *k) { return word(k, 0); }

/// coverage: 3ds/ipc ndm:u:0x0001 ndm:u:0x0002 ndm:u:0x0003 ndm:u:0x000A ndm:u:0x0010 ndm:u:0x0011 ndm:u:0x0012 ndm:u:0x0013 ndm:u:0x0014 ndm:u:0x0015 ndm:u:0x0016
static const ctr_cmd ndm_cmds[] = {
    { 0x0001, "EnterExclusiveState", exclusive },
    { 0x0002, "LeaveExclusiveState", exclusive },
    { 0x0003, "QueryExclusiveMode", exclusive },
    { 0x0004, "LockState", NULL },
    { 0x0005, "UnlockState", NULL },
    { 0x0006, "SuspendDaemons", NULL },
    { 0x0007, "ResumeDaemons", NULL },
    { 0x0008, "SuspendScheduler", NULL },
    { 0x0009, "ResumeScheduler", NULL },
    { 0x000A, "GetCurrentState", current },
    { 0x000B, "GetTargetState", NULL },
    { 0x000C, "Stubbed", NULL },
    { 0x000D, "QueryStatus", NULL },
    { 0x000E, "GetDaemonDisableCount", NULL },
    { 0x000F, "GetSchedulerDisableCount", NULL },
    { 0x0010, "SetScanInterval", interval },
    { 0x0011, "GetScanInterval", interval },
    { 0x0012, "SetRetryInterval", interval },
    { 0x0013, "GetRetryInterval", interval },
    { 0x0014, "OverrideDefaultDaemons", defaults },
    { 0x0015, "ResetDefaultDaemons", defaults },
    { 0x0016, "GetDefaultDaemons", defaults },
    { 0x0017, "ClearHalfAwakeMacFilter", NULL },
};

static int ndm_handle(rl_ctx *c, ctr_session *s, uint32_t *cmd)
{
    if (N.boot != ctr_p.boot_ns)
        N = (ndm_state){ .boot = ctr_p.boot_ns };
    return ctr_dispatch(c, s, cmd, ndm_cmds, sizeof ndm_cmds / sizeof ndm_cmds[0]);
}

static const char *ndm_name(uint32_t id) { return ctr_cmd_name(ndm_cmds, sizeof ndm_cmds / sizeof ndm_cmds[0], id); }

const ctr_service ctr_srv_ndm_u = { "ndm:u", ndm_handle, ndm_name };
