#include "orbis_int.h"
#include "hle_handlers.h"

#define RL_ORBIS_IME_NOT_OPEN UINT32_C(0x80bc0002)
#define RL_ORBIS_IME_INVALID_USER UINT32_C(0x80bc0010)

static bool ime_callback(uint64_t addr)
{
    return addr && rl_orbis_guest_accessible(addr, 1, RL_VM_X);
}

static bool ime_measured_keyboard_options(uint64_t addr)
{
    uint64_t options[8];
    if (!addr || !rl_orbis_guest_accessible(addr, sizeof options, RL_VM_R) ||
        !rl_orbis_read(addr, options, sizeof options) ||
        options[0] != 3 || !ime_callback(options[2]))
        return false;
    for (size_t i = 1; i < sizeof options / sizeof options[0]; ++i)
        if (i != 2 && options[i])
            return false;
    return true;
}

uint64_t h_sceImeKeyboardOpen(rl_orbis_call *k)
{
    if ((uint32_t)k->a[0] == UINT32_MAX && ime_measured_keyboard_options(k->a[1]))
        return RL_ORBIS_IME_INVALID_USER;
    rl_orbis_stop_import_args(k->a, "orbis-ime", "sceImeKeyboardOpen", "keyboard options or local keyboard session not modeled");
}

uint64_t h_sceImeKeyboardClose(rl_orbis_call *k)
{
    if ((uint32_t)k->a[0] == UINT32_MAX)
        return RL_ORBIS_IME_NOT_OPEN;
    rl_orbis_stop_import_args(k->a, "orbis-ime", "sceImeKeyboardClose", "local keyboard session not modeled");
}

uint64_t h_sceImeUpdate(rl_orbis_call *k)
{
    if (ime_callback(k->a[0]))
        return RL_ORBIS_IME_NOT_OPEN;
    rl_orbis_stop_import_args(k->a, "orbis-ime", "sceImeUpdate", "keyboard callback argument not modeled");
}
