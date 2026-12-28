/**
 * @file srv_ptm.c
 * @brief ptm:u and ptm:sysm (3dbrew, PTM Services): the power state an
 * application reads (the adapter plugged in, the battery full and not
 * charging, the shell open, no steps walked) and the system calls libctru
 * makes at start (the New 3DS CPU setting, which the original 3DS ignores).
 */
#include "ctrsvc.h"
#include "services.h"

#include <string.h>

static int word(ctr_call *k, uint32_t v)
{
    k->cmd[2] = v;
    return ctr_reply(k, CTR_OK, 2);
}


static int get_adapter_state(ctr_call *k) { return word(k, 1); }
static int get_shell_state(ctr_call *k) { return word(k, 1); }
static int get_battery_level(ctr_call *k) { return word(k, 5); }
static int get_battery_charge_state(ctr_call *k) { return word(k, 0); }
static int get_pedometer_state(ctr_call *k) { return word(k, 0); }
static int get_total_step_count(ctr_call *k) { return word(k, 0); }
static int check_new_3ds(ctr_call *k) { return word(k, ctr_p.profile->model == RL_3DS_MODEL_NEW); }

static int configure_new_3ds_cpu(ctr_call *k)
{
    if (ctr_p.profile->model == RL_3DS_MODEL_NEW)
        ctr_p.new_cpu_config = k->cmd[1] & 3u;
    return ctr_reply(k, CTR_OK, 1);
}

static int get_step_history(ctr_call *k)
{
    uint32_t hours = k->cmd[1], addr = 0, len = 0;
    if (!ctr_in_mapped(k, 0, &addr, &len) || len < hours * 2u)
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    static const uint8_t zero[0x100];
    for (uint32_t at = 0; at < hours * 2u; at += sizeof zero) {
        uint32_t n = hours * 2u - at < sizeof zero ? hours * 2u - at : (uint32_t)sizeof zero;
        ctr_write(addr + at, zero, n);
    }
    ctr_reply(k, CTR_OK, 1);
    ctr_reply_mapped(k, 0);
    return 0;
}

/// coverage:region 3ds/ipc kind=entries prefix=ptm:u:
static const ctr_cmd ptmu_cmds[] = {
    { 0x0005, "GetAdapterState", get_adapter_state },
    { 0x0006, "GetShellState", get_shell_state },
    { 0x0007, "GetBatteryLevel", get_battery_level },
    { 0x0008, "GetBatteryChargeState", get_battery_charge_state },
    { 0x0009, "GetPedometerState", get_pedometer_state },
    { 0x000B, "GetStepHistory", get_step_history },
    { 0x000C, "GetTotalStepCount", get_total_step_count },
};
/// coverage:end

static const ctr_cmd sysm_cmds[] = {
    { 0x0005, "GetAdapterState", get_adapter_state },
    { 0x0006, "GetShellState", get_shell_state },
    { 0x0007, "GetBatteryLevel", get_battery_level },
    { 0x0008, "GetBatteryChargeState", get_battery_charge_state },
    { 0x040A, "CheckNew3DS", check_new_3ds },
    { 0x0818, "ConfigureNew3DSCPU", configure_new_3ds_cpu },
};

CTR_SERVICE_TABLE(ptmu, ptmu_cmds)
CTR_SERVICE_TABLE(sysm, sysm_cmds)

const ctr_service ctr_srv_ptm_u = { "ptm:u", ptmu_handle, ptmu_name };
const ctr_service ctr_srv_ptm_sysm = { "ptm:sysm", sysm_handle, sysm_name };
