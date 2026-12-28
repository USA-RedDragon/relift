#include "ctrsvc.h"
#include "services.h"

#include <string.h>

static const uint32_t presets[][4] = {
    { 0x01660100u, 0x005800B6u, 0xE99101C5u, 0xE3A510EEu },
    { 0x01930100u, 0x002F0077u, 0xE6CD01DBu, 0xE2AF0A7Cu },
    { 0x0198012Au, 0x006400D0u, 0xE4220204u, 0xDD6510F2u },
    { 0x01CA012Au, 0x00360088u, 0xE0FC021Cu, 0xDBDF099Cu },
};

static const uint32_t invalid_enum = 0xE0E053EDu;

static int format_register(ctr_call *k)
{
    static const uint8_t count[] = { 5, 4, 4, 2 };
    unsigned reg = (k->r.id - 1u) / 2u;
    unsigned mask = 1u << reg;
    if (k->r.id & 1u) {
        if (k->cmd[1] >= count[reg])
            return ctr_unsupported(k, "undocumented selector 0x%08x", k->cmd[1]);
        ctr_p.y2r_formats[reg] = (uint8_t)k->cmd[1];
        ctr_p.y2r_format_written |= (uint8_t)mask;
        return ctr_reply(k, CTR_OK, 1);
    }
    if (!(ctr_p.y2r_format_written & mask))
        return ctr_unsupported(k, "format register has not been configured");
    k->cmd[2] = ctr_p.y2r_formats[reg];
    return ctr_reply(k, CTR_OK, 2);
}

static int set_coefficients(ctr_call *k)
{
    memcpy(ctr_p.y2r_coefficients, k->cmd + 1, sizeof ctr_p.y2r_coefficients);
    return ctr_reply(k, CTR_OK, 1);
}

static int coefficients_reply(ctr_call *k, const uint32_t *words)
{
    memcpy(k->cmd + 2, words, sizeof ctr_p.y2r_coefficients);
    return ctr_reply(k, CTR_OK, 5);
}

static int get_coefficients(ctr_call *k)
{
    return coefficients_reply(k, ctr_p.y2r_coefficients);
}

static int set_standard(ctr_call *k)
{
    uint32_t index = k->cmd[1];
    if (index > UINT8_MAX)
        return ctr_unsupported(k, "selector 0x%08x with nonzero upper bits", index);
    if (index >= sizeof presets / sizeof presets[0])
        return ctr_reply(k, invalid_enum, 1);
    memcpy(ctr_p.y2r_coefficients, presets[index], sizeof ctr_p.y2r_coefficients);
    return ctr_reply(k, CTR_OK, 1);
}

static int get_standard(ctr_call *k)
{
    uint32_t index = k->cmd[1];
    if (index >= sizeof presets / sizeof presets[0])
        return ctr_reply(k, invalid_enum, 1);
    return coefficients_reply(k, presets[index]);
}

/// coverage: 3ds/ipc y2r:u:0x0001 y2r:u:0x0002 y2r:u:0x0003 y2r:u:0x0004 y2r:u:0x0005 y2r:u:0x0006 y2r:u:0x0007 y2r:u:0x0008 y2r:u:0x001E y2r:u:0x001F y2r:u:0x0020 y2r:u:0x0021
static const ctr_cmd commands[] = {
    { 0x0001, "SetInputFormat", format_register },
    { 0x0002, "GetInputFormat", format_register },
    { 0x0003, "SetOutputFormat", format_register },
    { 0x0004, "GetOutputFormat", format_register },
    { 0x0005, "SetRotation", format_register },
    { 0x0006, "GetRotation", format_register },
    { 0x0007, "SetBlockAlignment", format_register },
    { 0x0008, "GetBlockAlignment", format_register },
    { 0x001E, "SetCoefficientParams", set_coefficients },
    { 0x001F, "GetCoefficientParams", get_coefficients },
    { 0x0020, "SetStandardCoefficient", set_standard },
    { 0x0021, "GetStandardCoefficientParams", get_standard },
};

static int y2r_handle(rl_ctx *c, ctr_session *s, uint32_t *cmd)
{
    switch (cmd[0]) {
    case 0x00010040u:
    case 0x00020000u:
    case 0x00030040u:
    case 0x00040000u:
    case 0x00050040u:
    case 0x00060000u:
    case 0x00070040u:
    case 0x00080000u:
    case 0x001E0100u:
    case 0x001F0000u:
    case 0x00200040u:
    case 0x00210040u:
        return ctr_dispatch(c, s, cmd, commands, sizeof commands / sizeof commands[0]);
    default:
        return ctr_ipc_unknown(c, s, cmd[0]);
    }
}

static const char *y2r_name(uint32_t id)
{
    return ctr_cmd_name(commands, sizeof commands / sizeof commands[0], id);
}

const ctr_service ctr_srv_y2r_u = { "y2r:u", y2r_handle, y2r_name };
