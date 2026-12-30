#include "orbis_int.h"
#include "hle_handlers.h"
#include "user_service.h"

static pthread_mutex_t keyboard_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t keyboard_callback;
static uint32_t keyboard_user;
static bool keyboard_assumed;

void rl_orbis_ime_reset(void)
{
    pthread_mutex_lock(&keyboard_lock);
    keyboard_callback = 0;
    keyboard_user = 0;
    keyboard_assumed = false;
    pthread_mutex_unlock(&keyboard_lock);
}

#define RL_ORBIS_IME_NOT_OPEN UINT32_C(0x80bc0002)
#define RL_ORBIS_IME_INVALID_USER UINT32_C(0x80bc0010)

static bool ime_callback(uint64_t addr)
{
    return addr && rl_orbis_guest_accessible(addr, 1, RL_VM_X);
}

uint64_t h_sceImeKeyboardOpen(rl_orbis_call *k)
{
    uint64_t words[4] = {0};
    const uint64_t addr = k->a[1];
    const uint32_t user = (uint32_t)k->a[0];
    const bool readable = addr && rl_orbis_guest_accessible(addr, sizeof words, RL_VM_R) &&
                          rl_orbis_read(addr, words, sizeof words);
    if (readable && RL_HOST_BE)
        for (unsigned i = 0; i < 4; ++i)
            words[i] = __builtin_bswap64(words[i]);
    const bool executable = readable && ime_callback(words[2]);
    const bool reserved = (words[0] >> 32) || words[3];
    const uint32_t option = (uint32_t)words[0];
    const bool measured = executable && !reserved && option == 3 && !words[1];
    if (measured && user == UINT32_MAX)
        return RL_ORBIS_IME_INVALID_USER;
    bool local = measured && user == RL_ORBIS_LOCAL_USER_ID;
    bool assumed = !local && user <= INT32_MAX && executable && !reserved && (option == 0 || option == 3) &&
                   rl_orbis_local_control("sceImeKeyboardOpen");
    pthread_mutex_lock(&keyboard_lock);
    uint64_t current = keyboard_callback;
    bool same = current == words[2] && keyboard_user == user;
    if ((local || assumed) && (!current || same)) {
        if (!current) {
            keyboard_user = user;
            keyboard_callback = words[2];
            keyboard_assumed = assumed;
        }
        pthread_mutex_unlock(&keyboard_lock);
        return current ? UINT32_C(0x80bc0001) : 0;
    }
    pthread_mutex_unlock(&keyboard_lock);
    rl_orbis_stop_import_args(k->a, "orbis-ime", "sceImeKeyboardOpen", "keyboard options or local keyboard session not modeled");
}

uint64_t h_sceImeKeyboardClose(rl_orbis_call *k)
{
    pthread_mutex_lock(&keyboard_lock);
    bool closed = keyboard_callback && (uint32_t)k->a[0] == keyboard_user &&
                  (!keyboard_assumed || rl_orbis_local_control("sceImeKeyboardClose"));
    if (closed) {
        keyboard_callback = 0;
        keyboard_user = 0;
        keyboard_assumed = false;
    }
    pthread_mutex_unlock(&keyboard_lock);
    if (closed)
        return 0;
    if ((uint32_t)k->a[0] == UINT32_MAX)
        return RL_ORBIS_IME_NOT_OPEN;
    rl_orbis_stop("orbis-ime", "sceImeKeyboardClose: local keyboard session not modeled");
}

uint64_t h_sceImeUpdate(rl_orbis_call *k)
{
    if (ime_callback(k->a[0])) {
        pthread_mutex_lock(&keyboard_lock);
        uint64_t current = keyboard_callback;
        bool permitted = !keyboard_assumed || rl_orbis_local_control("sceImeUpdate");
        pthread_mutex_unlock(&keyboard_lock);
        if (!current)
            return RL_ORBIS_IME_NOT_OPEN;
        if (current == k->a[0] && permitted)
            return 0;
    }
    rl_orbis_stop_import_args(k->a, "orbis-ime", "sceImeUpdate", "keyboard callback argument not modeled");
}
