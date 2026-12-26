/**
 * @file hal.c
 * @brief The Hal and Av exports: the return to firmware (the end of the
 * process), the SMBus with a minimal model of its devices, and the AV pack
 * and saved-data calls.
 *
 * The SMBus model: the SMC (address 0x10) answers its version string
 * ("P01" one character per read of command 0x01), the tray state (closed, no
 * disc: 0x10 at 0x03), the AV pack (0x04: standard composite, AV_PACK_STANDARD),
 * the scratch register (0x1B) and the CPU and board temperatures (0x09,
 * 0x0A: 40 and 35 C); writes to the SMC store the byte. The ADM1032 (0x4C)
 * reads the same two temperatures at commands 0x01 and 0x00. The EEPROM
 * (0x54) is 256 zero bytes with the user-settable fields of a retail
 * console left blank (the factory and encrypted sections zero), byte and
 * word reads and writes at its offsets. The video encoder (0x45) accepts
 * writes and reads 0. Any other address answers STATUS_UNSUCCESSFUL, as a
 * missing device does.
 */
#include "xbox_int.h"

#define A(i) xb_arg(k, (i))
#define MEM (k->mem)

enum {
    SMC = 0x10,
    TEMP = 0x4C,
    EEPROM = 0x54,
    VIDEO_ENCODER = 0x45,
    SMC_VER = 0x01,
    SMC_TRAYSTATE = 0x03,
    SMC_AVPACK = 0x04,
    SMC_CPUTEMP = 0x09,
    SMC_BOARDTEMP = 0x0A,
    SMC_SCRATCH = 0x1B
};

static const char smc_version[] = "P01";

static void smc_reset(rl_xbox *m)
{
    if (m->smc[SMC_AVPACK] || m->smc[SMC_TRAYSTATE])
        return;
    m->smc[SMC_TRAYSTATE] = 0x10;
    m->smc[SMC_AVPACK] = 0x01;
    m->smc[SMC_CPUTEMP] = 40;
    m->smc[SMC_BOARDTEMP] = 35;
}

int xb_smbus_byte(rl_xbox *m, uint8_t addr, uint8_t cmd, bool write, uint32_t *v)
{
    smc_reset(m);
    switch (addr) {
    case SMC:
        if (write) {
            if (cmd == SMC_VER)
                m->smc_ver = 0;
            else
                m->smc[cmd] = (uint8_t)*v;
            return 0;
        }
        if (cmd == SMC_VER) {
            *v = (uint8_t)smc_version[m->smc_ver % 3u];
            m->smc_ver++;
        } else
            *v = m->smc[cmd];
        return 0;
    case TEMP:
        if (!write)
            *v = cmd == 0x01 ? m->smc[SMC_CPUTEMP] : cmd == 0x00 ? m->smc[SMC_BOARDTEMP] : 0;
        return 0;
    case EEPROM:
        if (write)
            m->eeprom[cmd] = (uint8_t)*v;
        else
            *v = m->eeprom[cmd];
        return 0;
    case VIDEO_ENCODER:
        if (!write)
            *v = 0;
        return 0;
    default:
        return -1;
    }
}

static int smbus(xb_call *k, bool write)
{
    uint8_t addr = (uint8_t)(A(0) >> 1), cmd = (uint8_t)A(1);
    bool word = (uint8_t)A(2) != 0;
    uint32_t v = write ? A(3) : 0, hi = write ? (v >> 8) & 0xFFu : 0, lo = v & 0xFFu;
    if (xb_smbus_byte(k->m, addr, cmd, write, &lo) != 0 ||
        (word && xb_smbus_byte(k->m, addr, (uint8_t)(cmd + 1u), write, &hi) != 0)) {
        xb_ret(k, XB_STATUS_UNSUCCESSFUL);
        return RL_OK;
    }
    if (!write && A(3))
        rl_st32(MEM, A(3), word ? (lo & 0xFFu) | (hi & 0xFFu) << 8 : lo & 0xFFu);
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

static int read_smbus(xb_call *k) { return smbus(k, false); }
static int write_smbus(xb_call *k) { return smbus(k, true); }

static int tray_state(xb_call *k)
{
    smc_reset(k->m);
    if (A(0))
        rl_st32(MEM, A(0), k->m->smc[SMC_TRAYSTATE]);
    if (A(1))
        rl_st32(MEM, A(1), 0);
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

static int scratch(xb_call *k)
{
    k->m->smc[SMC_SCRATCH] = (uint8_t)A(0);
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

static int return_to_firmware(xb_call *k)
{
    uint32_t routine = A(0);
    if (routine == 0 || routine == 1 || routine == 2 || routine == 4)
        return rl_pend_exit_process(k->c, 0);
    return xb_stop(k, "HalReturnToFirmware routine %u", routine);
}

static int pending(xb_call *k)
{
    xb_ret(k, 0);
    return RL_OK;
}

static int shutdown(xb_call *k) { return rl_pend_exit_process(k->c, 0); }

static int nothing(xb_call *k)
{
    (void)k;
    return RL_OK;
}

static int av_get_saved(xb_call *k)
{
    xb_ret(k, k->m->av_saved);
    return RL_OK;
}

static int av_set_saved(xb_call *k)
{
    k->m->av_saved = A(0);
    return RL_OK;
}

enum { AV_QUERY_AV_CAPABILITIES = 6, AV_OPTION_FLICKER_FILTER = 11, AV_OPTION_QUERY_MODE = 12 };

static int av_send_option(xb_call *k)
{
    uint32_t option = A(1), result = A(3), v = 0;
    smc_reset(k->m);
    if (option == AV_QUERY_AV_CAPABILITIES)
        v = 0x00400000u | 1u;
    else if (option == AV_OPTION_QUERY_MODE)
        v = k->m->av_mode;
    if (result)
        rl_st32(MEM, result, v);
    return RL_OK;
}

static int av_set_mode(xb_call *k)
{
    k->m->av_mode = A(2);
    xb_ret(k, 0);
    return RL_OK;
}

static int nv_setting(xb_call *k)
{
    uint32_t index = A(0), type = A(1), value = A(2), len = A(3), out_len = A(4);
    uint32_t v = 0, n = 4;
    if (index == 0xFFFF) {
        uint8_t *e = k->m->eeprom;
        if (!e[0x58] && !e[0x59] && !e[0x5A] && !e[0x5B]) {
            e[0x59] = 0x01;
            e[0x5A] = 0x40;
        }
        if (type)
            rl_st32(MEM, type, 3);
        if (out_len)
            rl_st32(MEM, out_len, 256);
        if (len < 256) {
            xb_ret(k, XB_STATUS_BUFFER_TOO_SMALL);
            return RL_OK;
        }
        for (uint32_t i = 0; i < 256; i++)
            rl_st8(MEM, value + i, e[i]);
        xb_ret(k, XB_STATUS_SUCCESS);
        return RL_OK;
    }
    if (index == 0x103)
        v = 0x00400100u;
    else if (index == 0x104)
        v = 0;
    else if (index != 0x101 && index != 0x102 && index != 0x105 && index != 0x106 && index != 0x107 && index != 0x108 &&
             index != 0x109 && index != 0x10A && index != 0x10B)
        return xb_stop(k, "ExQueryNonVolatileSetting of setting 0x%x, which the EEPROM model does not hold", index);
    if (type)
        rl_st32(MEM, type, 4);
    if (out_len)
        rl_st32(MEM, out_len, n);
    if (len < n) {
        xb_ret(k, XB_STATUS_BUFFER_TOO_SMALL);
        return RL_OK;
    }
    rl_st32(MEM, value, v);
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

const xb_impl_row xb_hal_impls[] = {
    {1, av_get_saved},
    {2, av_send_option},
    {3, av_set_mode},
    {4, av_set_saved},
    {9, tray_state},
    {24, nv_setting},
    {45, read_smbus},
    {46, xb_pci_space},
    {47, nothing},
    {49, return_to_firmware},
    {50, write_smbus},
    {358, pending},
    {360, shutdown},
    {365, nothing},
    {366, scratch},
    {0, NULL},
};
