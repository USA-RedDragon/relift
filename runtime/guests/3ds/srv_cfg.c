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
#include "srv_hid.h"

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
    if (!ctr_in_mapped(k, 0, &addr, &len) || len < size || !(k->r.mapped[0].perm & CTR_PERM_W))
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    uint8_t data[0x100];
    if (id == 0x40000) {
        bool system = k->r.id == 0x401 && k->s->service == &ctr_srv_cfg_s;
        bool internal = (k->r.id == 0x401 || k->r.id == 0x801) && k->s->service == &ctr_srv_cfg_i;
        if ((!system && !internal) || size != 16 || !ctr_hid_touch_calibration(data))
            return ctr_unsupported(k, "touch calibration block unavailable");
    } else if (size > sizeof data || !block(id, data, size))
        return ctr_unsupported(k, "config block 0x%08x of %u bytes", id, size);
    if (!ctr_write(addr, data, size))
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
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

/** @brief https://3dbrew.org/wiki/Country_Code_List associates sparse indices with two ASCII bytes. */
static const char countries[0xBB][3] = {
    [1] = "JP", [8] = "AI", [9] = "AG", [10] = "AR", [11] = "AW", [12] = "BS",
    [13] = "BB", [14] = "BZ", [15] = "BO", [16] = "BR", [17] = "VG", [18] = "CA",
    [19] = "KY", [20] = "CL", [21] = "CO", [22] = "CR", [23] = "DM", [24] = "DO",
    [25] = "EC", [26] = "SV", [27] = "GF", [28] = "GD", [29] = "GP", [30] = "GT",
    [31] = "GY", [32] = "HT", [33] = "HN", [34] = "JM", [35] = "MQ", [36] = "MX",
    [37] = "MS", [38] = "AN", [39] = "NI", [40] = "PA", [41] = "PY", [42] = "PE",
    [43] = "KN", [44] = "LC", [45] = "VC", [46] = "SR", [47] = "TT", [48] = "TC",
    [49] = "US", [50] = "UY", [51] = "VI", [52] = "VE", [64] = "AL", [65] = "AU",
    [66] = "AT", [67] = "BE", [68] = "BA", [69] = "BW", [70] = "BG", [71] = "HR",
    [72] = "CY", [73] = "CZ", [74] = "DK", [75] = "EE", [76] = "FI", [77] = "FR",
    [78] = "DE", [79] = "GR", [80] = "HU", [81] = "IS", [82] = "IE", [83] = "IT",
    [84] = "LV", [85] = "LS", [86] = "LI", [87] = "LT", [88] = "LU", [89] = "MK",
    [90] = "MT", [91] = "ME", [92] = "MZ", [93] = "NA", [94] = "NL", [95] = "NZ",
    [96] = "NO", [97] = "PL", [98] = "PT", [99] = "RO", [100] = "RU", [101] = "RS",
    [102] = "SK", [103] = "SI", [104] = "ZA", [105] = "ES", [106] = "SZ", [107] = "SE",
    [108] = "CH", [109] = "TR", [110] = "GB", [111] = "ZM", [112] = "ZW", [113] = "AZ",
    [114] = "MR", [115] = "ML", [116] = "NE", [117] = "TD", [118] = "SD", [119] = "ER",
    [120] = "DJ", [121] = "SO", [122] = "AD", [123] = "GI", [124] = "GG", [125] = "IM",
    [126] = "JE", [127] = "MC", [128] = "TW", [136] = "KR", [144] = "HK", [145] = "MO",
    [152] = "ID", [153] = "SG", [154] = "TH", [155] = "PH", [156] = "MY", [160] = "CN",
    [168] = "AE", [169] = "IN", [170] = "EG", [171] = "OM", [172] = "QA", [173] = "KW",
    [174] = "SA", [175] = "SY", [176] = "BH", [177] = "JO", [184] = "SM", [185] = "VA",
    [186] = "BM",
};

static uint16_t country_code(unsigned id)
{
    return (uint16_t)(countries[id][0] | countries[id][1] << 8);
}

static int translate_country_info(ctr_call *k)
{
    uint32_t info = k->cmd[1];
    uint8_t direction = (uint8_t)k->cmd[2];
    if (info >= 0x6E030000u && info <= 0x6E070000u && !(info & 0xFFFFu)) {
        if (direction == 1)
            info = info == 0x6E070000u ? 0x6E030000u : info + 0x10000u;
        else if (direction == 0)
            info = info == 0x6E030000u ? 0x6E070000u : info - 0x10000u;
    }
    return word(k, info);
}

/** @brief https://3dbrew.org/wiki/Cfg:GetCountryCodeString and https://3dbrew.org/wiki/Cfg:GetCountryCodeID */
static int country(ctr_call *k)
{
    const uint32_t not_found = 0xD90103FAu;
    uint16_t value = (uint16_t)k->cmd[1];
    if (k->r.id == 0x0009u) {
        if (value >= 0xBB || !countries[value][0])
            return ctr_reply(k, not_found, 2);
        return word(k, country_code(value));
    }
    if (value) {
        for (unsigned id = 1; id < 0xBB; id++) {
            if (country_code(id) == value)
                return word(k, id);
        }
    }
    k->cmd[2] = 0xFF;
    return ctr_reply(k, not_found, 2);
}

/// coverage: 3ds/ipc cfg:u:0x0001 cfg:u:0x0002 cfg:u:0x0003 cfg:u:0x0004 cfg:u:0x0005 cfg:u:0x0006 cfg:u:0x000B
/// coverage: 3ds/ipc cfg:u:0x0008 cfg:u:0x0009 cfg:u:0x000A
static const ctr_cmd cfg_cmds[] = {
    { 0x0001, "GetConfigInfoBlk2", get_block },
    { 0x0002, "SecureInfoGetRegion", secure_info_get_region },
    { 0x0003, "GenHashConsoleUnique", gen_hash_console_unique },
    { 0x0004, "GetRegionCanadaUSA", get_region_canada_usa },
    { 0x0005, "GetSystemModel", get_system_model },
    { 0x0006, "GetModelNintendo2DS", get_model_nintendo_2ds },
    { 0x0008, "TranslateCountryInfo", translate_country_info },
    { 0x0009, "GetCountryCodeString", country },
    { 0x000A, "GetCountryCodeID", country },
    { 0x000B, "IsNFCSupported", is_nfc_supported },
    { 0x0401, "GetConfigInfoBlk4", get_block },
    { 0x0801, "GetConfigInfoBlk8", get_block },
};

static int cfg_handle(rl_ctx *c, ctr_session *s, uint32_t *cmd)
{
    uint32_t header = cmd[0], id = ctr_ipc_id(header), expected = header;
    switch (id) {
    case 0x0001:
    case 0x0401:
    case 0x0801:
        expected = ctr_ipc_header(id, 2, 2);
        break;
    case 0x0008:
        expected = ctr_ipc_header(id, 2, 0);
        break;
    case 0x0009:
    case 0x000A:
        expected = ctr_ipc_header(id, 1, 0);
        break;
    }
    if (header != expected)
        return ctr_ipc_unknown(c, s, header);
    return ctr_dispatch(c, s, cmd, cfg_cmds, sizeof cfg_cmds / sizeof cfg_cmds[0]);
}

static const char *cfg_name(uint32_t id)
{
    return ctr_cmd_name(cfg_cmds, sizeof cfg_cmds / sizeof cfg_cmds[0], id);
}

const ctr_service ctr_srv_cfg_u = { "cfg:u", cfg_handle, cfg_name };
const ctr_service ctr_srv_cfg_s = { "cfg:s", cfg_handle, cfg_name };
const ctr_service ctr_srv_cfg_i = { "cfg:i", cfg_handle, cfg_name };
