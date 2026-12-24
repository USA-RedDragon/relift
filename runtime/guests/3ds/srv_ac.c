/**
 * @file srv_ac.c
 * @brief ac:u, with ac:i on the same handler (3dbrew, AC Services): the
 * connection manager of a console that is offline. The default connection
 * configuration is all zero, the Wi-Fi status and connection status say not
 * connected, and a connection attempt stops the program with a report.
 */
#include "ctrsvc.h"
#include "services.h"

static int word(ctr_call *k, uint32_t v)
{
    k->cmd[2] = v;
    return ctr_reply(k, CTR_OK, 2);
}

static int create_default_config(ctr_call *k)
{
    static const uint8_t config[0x200];
    ctr_reply(k, CTR_OK, 1);
    if (!ctr_reply_static_out(k, 0, config, sizeof config))
        return ctr_unsupported(k, "a configuration with no receive buffer of 0x200 bytes");
    return 0;
}

static int set_config(ctr_call *k)
{
    uint32_t addr = 0, size = 0;
    if (!ctr_in_static(k, 0, &addr, &size) || size < 0x200)
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    uint8_t config[0x200];
    ctr_read(addr, config, sizeof config);
    ctr_reply(k, CTR_OK, 1);
    if (!ctr_reply_static_out(k, 0, config, sizeof config))
        return ctr_unsupported(k, "a configuration with no receive buffer of 0x200 bytes");
    return 0;
}

static int get_last_error_code(ctr_call *k) { return word(k, 0); }
static int get_status(ctr_call *k) { return word(k, 0); }
static int get_wifi_status(ctr_call *k) { return word(k, 0); }

/// coverage: 3ds/ipc ac:u:0x0001 ac:u:0x000A ac:u:0x000B ac:u:0x000C ac:u:0x000D ac:u:0x0022 ac:u:0x0025 ac:u:0x002D
static const ctr_cmd ac_cmds[] = {
    { 0x0001, "CreateDefaultConfig", create_default_config },
    { 0x0004, "ConnectAsync", NULL },
    { 0x000A, "GetLastErrorCode", get_last_error_code },
    { 0x000B, "GetLastDetailErrorCode", get_last_error_code },
    { 0x000C, "GetStatus", get_status },
    { 0x000D, "GetWifiStatus", get_wifi_status },
    { 0x0022, "SetAllowApType", set_config },
    { 0x0025, "SetNetworkArea", set_config },
    { 0x002D, "SetRequestEulaVersion", set_config },
};

CTR_SERVICE_TABLE(ac, ac_cmds)

const ctr_service ctr_srv_ac_u = { "ac:u", ac_handle, ac_name };
const ctr_service ctr_srv_ac_i = { "ac:i", ac_handle, ac_name };
