/**
 * @file srv_cfg.c
 * @brief cfg:u, with cfg:s and cfg:i on the same handler (3dbrew, Config
 * Services and Config Savegame): the configuration blocks a program reads
 * (language, user name, birthday, country, sound mode, the stereo camera
 * settings (all zero), parental controls (none), the EULA version), the region and
 * model of the console. The console is an original Nintendo 3DS of the
 * American region, English, with the user name "relift". A block outside
 * that set stops the program with a report naming it.
 */
#include "ctrsvc.h"
#include "services.h"

#include <string.h>

enum { REGION_USA = 1, MODEL_3DS = 0, LANGUAGE_ENGLISH = 1, COUNTRY_US = 49 };

/** @brief Fills block id into out (size bytes); false when the block is not one served here or size is wrong. */
static bool block(uint32_t id, uint8_t *out, uint32_t size)
{
    memset(out, 0, size);
    switch (id) {
    case 0x00050005u:
        return size == 0x20;
    case 0x00070001u:
        if (size != 1)
            return false;
        out[0] = 1;
        return true;
    case 0x000A0000u: {
        if (size != 0x1C)
            return false;
        static const char name[] = "relift";
        for (size_t i = 0; i < sizeof name - 1; i++)
            out[2 * i] = (uint8_t)name[i];
        return true;
    }
    case 0x000A0001u:
        if (size != 2)
            return false;
        out[0] = 1;
        out[1] = 1;
        return true;
    case 0x000A0002u:
        if (size != 1)
            return false;
        out[0] = LANGUAGE_ENGLISH;
        return true;
    case 0x000B0000u:
        if (size != 4)
            return false;
        out[2] = 2;
        out[3] = COUNTRY_US;
        return true;
    case 0x000C0000u:
        return size == 0xC0;
    case 0x000C0001u:
        return size == 0x14;
    case 0x000D0000u:
        if (size != 4)
            return false;
        out[0] = 0x7F;
        out[1] = 0x7F;
        return true;
    default:
        return false;
    }
}

static int get_block(ctr_call *k)
{
    uint32_t size = k->cmd[1], id = k->cmd[2], addr = 0, len = 0;
    if (!ctr_in_mapped(k, 0, &addr, &len) || len < size)
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    uint8_t data[0x100];
    if (size > sizeof data || !block(id, data, size))
        return ctr_unsupported(k, "config block 0x%08x of %u bytes", id, size);
    ctr_write(addr, data, size);
    ctr_reply(k, CTR_OK, 1);
    ctr_reply_mapped(k, 0);
    return 0;
}

static int word(ctr_call *k, uint32_t v)
{
    k->cmd[2] = v;
    return ctr_reply(k, CTR_OK, 2);
}

static int secure_info_get_region(ctr_call *k) { return word(k, REGION_USA); }
static int get_region_canada_usa(ctr_call *k) { return word(k, 1); }
static int get_system_model(ctr_call *k) { return word(k, MODEL_3DS); }
static int get_model_nintendo_2ds(ctr_call *k) { return word(k, 1); }
static int is_nfc_supported(ctr_call *k) { return word(k, 0); }

static int gen_hash_console_unique(ctr_call *k)
{
    uint32_t salt = k->cmd[1] & 0xFFFFFu;
    k->cmd[2] = 0x52454C49u ^ salt;
    k->cmd[3] = 0x46543344u;
    return ctr_reply(k, CTR_OK, 3);
}

/// coverage: 3ds/ipc cfg:u:0x0001 cfg:u:0x0002 cfg:u:0x0003 cfg:u:0x0004 cfg:u:0x0005 cfg:u:0x0006 cfg:u:0x000B
static const ctr_cmd cfg_cmds[] = {
    { 0x0001, "GetConfigInfoBlk2", get_block },
    { 0x0002, "SecureInfoGetRegion", secure_info_get_region },
    { 0x0003, "GenHashConsoleUnique", gen_hash_console_unique },
    { 0x0004, "GetRegionCanadaUSA", get_region_canada_usa },
    { 0x0005, "GetSystemModel", get_system_model },
    { 0x0006, "GetModelNintendo2DS", get_model_nintendo_2ds },
    { 0x0009, "GetCountryCodeString", NULL },
    { 0x000A, "GetCountryCodeID", NULL },
    { 0x000B, "IsNFCSupported", is_nfc_supported },
    { 0x0401, "GetConfigInfoBlk4", get_block },
    { 0x0801, "GetConfigInfoBlk8", get_block },
};

CTR_SERVICE_TABLE(cfg, cfg_cmds)

const ctr_service ctr_srv_cfg_u = { "cfg:u", cfg_handle, cfg_name };
const ctr_service ctr_srv_cfg_s = { "cfg:s", cfg_handle, cfg_name };
const ctr_service ctr_srv_cfg_i = { "cfg:i", cfg_handle, cfg_name };
