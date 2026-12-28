#include "orbis_int.h"
#include "hle_handlers.h"
#include "user_service.h"

#include <stdatomic.h>

static _Atomic uint64_t keyboard_callback;

void rl_orbis_ime_reset(void)
{
    atomic_store(&keyboard_callback, 0);
}

#define RL_ORBIS_IME_NOT_OPEN UINT32_C(0x80bc0002)
#define RL_ORBIS_IME_INVALID_USER UINT32_C(0x80bc0010)

static bool ime_callback(uint64_t addr)
{
    return addr && rl_orbis_guest_accessible(addr, 1, RL_VM_X);
}

static uint64_t ime_measured_keyboard_callback(uint64_t addr)
{
    uint64_t options[8];
    if (!addr || !rl_orbis_guest_accessible(addr, sizeof options, RL_VM_R) ||
        !rl_orbis_read(addr, options, sizeof options) ||
        options[0] != 3 || !ime_callback(options[2]))
        return false;
    for (size_t i = 1; i < sizeof options / sizeof options[0]; ++i)
        if (i != 2 && options[i])
            return false;
    return options[2];
}

uint64_t h_sceImeKeyboardOpen(rl_orbis_call *k)
{
    uint64_t callback = ime_measured_keyboard_callback(k->a[1]);
    if (callback && (uint32_t)k->a[0] == UINT32_MAX)
        return RL_ORBIS_IME_INVALID_USER;
    if (callback && (uint32_t)k->a[0] == RL_ORBIS_LOCAL_USER_ID) {
        uint64_t current = 0;
        if (atomic_compare_exchange_strong(&keyboard_callback, &current, callback))
            return 0;
        if (callback == current)
            return UINT32_C(0x80bc0001);
    }
    rl_orbis_stop_import_args(k->a, "orbis-ime", "sceImeKeyboardOpen", "keyboard options or local keyboard session not modeled");
}

uint64_t h_sceImeKeyboardClose(rl_orbis_call *k)
{
    if ((uint32_t)k->a[0] == RL_ORBIS_LOCAL_USER_ID && atomic_exchange(&keyboard_callback, 0))
        return 0;
    if ((uint32_t)k->a[0] == UINT32_MAX)
        return RL_ORBIS_IME_NOT_OPEN;
    rl_orbis_stop_import_args(k->a, "orbis-ime", "sceImeKeyboardClose", "local keyboard session not modeled");
}

uint64_t h_sceImeUpdate(rl_orbis_call *k)
{
    if (ime_callback(k->a[0])) {
        uint64_t current = atomic_load(&keyboard_callback);
        if (!current)
            return RL_ORBIS_IME_NOT_OPEN;
        if (current == k->a[0])
            return 0;
    }
    rl_orbis_stop_import_args(k->a, "orbis-ime", "sceImeUpdate", "keyboard callback argument not modeled");
}
