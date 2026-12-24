/**
 * @file srv_ndm.c
 * @brief ndm:u (3dbrew, NDM Services): the network daemon manager. The
 * console runs no network daemons and stays offline, so entering and
 * leaving the exclusive state, locking the state and suspending or resuming
 * the daemons and the scheduler succeed and change nothing a program reads.
 */
#include "ctrsvc.h"
#include "services.h"

static int ok(ctr_call *k) { return ctr_reply(k, CTR_OK, 1); }

static int word(ctr_call *k, uint32_t v)
{
    k->cmd[2] = v;
    return ctr_reply(k, CTR_OK, 2);
}

static int query_exclusive_mode(ctr_call *k) { return word(k, 0); }
static int get_current_state(ctr_call *k) { return word(k, 0); }
static int query_status(ctr_call *k) { return word(k, 0); }
static int get_default_daemons(ctr_call *k) { return word(k, 0); }

/// coverage:region 3ds/ipc kind=entries prefix=ndm:u:
static const ctr_cmd ndm_cmds[] = {
    { 0x0001, "EnterExclusiveState", ok },
    { 0x0002, "LeaveExclusiveState", ok },
    { 0x0003, "QueryExclusiveMode", query_exclusive_mode },
    { 0x0004, "LockState", ok },
    { 0x0005, "UnlockState", ok },
    { 0x0006, "SuspendDaemons", ok },
    { 0x0007, "ResumeDaemons", ok },
    { 0x0008, "SuspendScheduler", ok },
    { 0x0009, "ResumeScheduler", ok },
    { 0x000A, "GetCurrentState", get_current_state },
    { 0x000D, "QueryStatus", query_status },
    { 0x0010, "OverrideDefaultDaemons", ok },
    { 0x0011, "ResetDefaultDaemons", ok },
    { 0x0013, "GetDefaultDaemons", get_default_daemons },
    { 0x0015, "ClearMacFilter", ok },
};
/// coverage:end

CTR_SERVICE_TABLE(ndm, ndm_cmds)

const ctr_service ctr_srv_ndm_u = { "ndm:u", ndm_handle, ndm_name };
