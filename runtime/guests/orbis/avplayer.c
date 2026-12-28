/** @file avplayer.c
 * @brief Empty-stream lifecycle observed in obSCEne de5efc406319ade18df00654025494804405a7fb,
 * report-20261017-gt-census.log:855–859,1686–1727; base.c:3201–3227 and wave2_checks.inc:704–712,903–937.
 */
#include "orbis_int.h"
#include "hle_handlers.h"

#include <stdlib.h>

#define AVPLAYER_INVALID UINT32_C(0x806a0001)
#define AVPLAYER_NOT_STARTED UINT32_C(0x806a0002)

enum { AVPLAYER_ALIGNMENT = 0x20, AVPLAYER_BYTES = 0x5c0 };
enum avplayer_state { AVPLAYER_INITIALIZED, AVPLAYER_CONFIG_REFUSED, AVPLAYER_ZERO_CONFIG_REFUSED };

typedef struct avplayer_init {
    uint64_t size, object, allocate, release, allocate_texture, release_texture;
    uint8_t options[0x200];
} avplayer_init;

_Static_assert(sizeof(avplayer_init) == 0x230, "AVPlayer InitEx size");

typedef struct avplayer {
    struct avplayer *next;
    uint64_t handle, object, release;
    uint32_t streams;
    enum avplayer_state state;
    bool extended_init;
} avplayer;

static pthread_mutex_t g_avplayer_lock = PTHREAD_MUTEX_INITIALIZER;
static avplayer *g_avplayers;

static avplayer **find_player(uint64_t handle)
{
    avplayer **entry = &g_avplayers;
    while (*entry && (*entry)->handle != handle)
        entry = &(*entry)->next;
    return entry;
}

void rl_orbis_avplayer_reset(void)
{
    pthread_mutex_lock(&g_avplayer_lock);
    while (g_avplayers) {
        avplayer *p = g_avplayers;
        g_avplayers = p->next;
        free(p);
    }
    pthread_mutex_unlock(&g_avplayer_lock);
}

static bool measured_options(const avplayer_init *init, bool extended)
{
    for (unsigned i = 0x30; i < sizeof *init; ++i) {
        uint8_t expected = 0;
        if (extended && i >= 0x80 && i <= 0x200 && (i - 0x80) % 0x30 == 0)
            expected = 0xff;
        if (extended && i == 0x228)
            expected = 6;
        if (init->options[i - 0x30] != expected)
            return false;
    }
    return true;
}

uint64_t h_sceAvPlayerInitEx(rl_orbis_call *k)
{
    avplayer_init init;
    const uint64_t input = k->a[0], output = k->a[1];
    if (!input || !rl_orbis_guest_accessible(input, sizeof init, RL_VM_R) || !rl_orbis_read(input, &init, sizeof init))
        rl_orbis_stop("orbis-avplayer", "sceAvPlayerInitEx: unreadable initialization record");
    const bool extended = measured_options(&init, true);
    if (init.size != sizeof init || !init.object || !init.allocate || !init.release || !init.allocate_texture || !init.release_texture ||
        (!extended && (!measured_options(&init, false) || init.allocate_texture != init.allocate || init.release_texture != init.release)))
        rl_orbis_stop("orbis-avplayer", "sceAvPlayerInitEx: unsupported initialization profile");
    if (!output || !rl_orbis_guest_accessible(output, sizeof(uint64_t), RL_VM_W))
        rl_orbis_stop("orbis-avplayer", "sceAvPlayerInitEx: unwritable handle output");
    if ((!rl_dispatch_find(init.allocate) && !rl_orbis_image_entry(init.allocate)) ||
        (!rl_dispatch_find(init.release) && !rl_orbis_image_entry(init.release)))
        rl_orbis_stop("orbis-avplayer", "sceAvPlayerInitEx: memory callbacks must be lifted guest functions");
    avplayer *p = calloc(1, sizeof *p);
    if (!p)
        rl_orbis_stop("orbis-avplayer", "sceAvPlayerInitEx: could not track the player");
    const uint64_t handle = rl_orbis_call_guest(k->c, init.allocate, init.object, AVPLAYER_ALIGNMENT, AVPLAYER_BYTES);
    if (rl_orbis_pending(k->c)) {
        free(p);
        return 0;
    }
    if (!handle || (handle & (AVPLAYER_ALIGNMENT - 1)) || !rl_orbis_guest_accessible(handle, AVPLAYER_BYTES, RL_VM_W)) {
        free(p);
        rl_orbis_stop("orbis-avplayer", "sceAvPlayerInitEx: unsupported allocator result");
    }

    p->handle = handle;
    p->object = init.object;
    p->release = init.release;
    p->extended_init = extended;
    pthread_mutex_lock(&g_avplayer_lock);
    const bool duplicate = *find_player(handle) != NULL;
    const bool published = !duplicate && rl_orbis_guest_accessible(output, sizeof handle, RL_VM_W) && rl_orbis_write(output, &handle, sizeof handle);
    if (published) {
        p->next = g_avplayers;
        g_avplayers = p;
    }
    pthread_mutex_unlock(&g_avplayer_lock);
    if (!published) {
        free(p);
        rl_orbis_stop("orbis-avplayer", duplicate ? "sceAvPlayerInitEx: allocator reused a live handle" : "sceAvPlayerInitEx: unwritable handle output");
    }
    return 0;
}

uint64_t h_sceAvPlayerPostInit(rl_orbis_call *k)
{
    const uint8_t expected[0x80] = { [2] = 0x80, [8] = 1, [0x1c] = 4 };
    const uint8_t zero[0x80] = { 0 };
    uint8_t post[0x80];
    pthread_mutex_lock(&g_avplayer_lock);
    avplayer *p = *find_player(k->a[0]);
    const size_t size = p && p->extended_init ? sizeof post : 0x40;
    bool refused = false;
    if (p && p->state == AVPLAYER_INITIALIZED && k->a[1] && rl_orbis_guest_accessible(k->a[1], size, RL_VM_R) && rl_orbis_read(k->a[1], post, size)) {
        if (!memcmp(post, expected, size))
            p->state = AVPLAYER_CONFIG_REFUSED;
        else if (p->extended_init && !memcmp(post, zero, size))
            p->state = AVPLAYER_ZERO_CONFIG_REFUSED;
        refused = p->state != AVPLAYER_INITIALIZED;
    }
    pthread_mutex_unlock(&g_avplayer_lock);
    if (!refused)
        rl_orbis_stop("orbis-avplayer", "sceAvPlayerPostInit: unsupported player or initialization profile");
    return AVPLAYER_INVALID;
}

uint64_t h_sceAvPlayerStop(rl_orbis_call *k)
{
    pthread_mutex_lock(&g_avplayer_lock);
    const avplayer *p = *find_player(k->a[0]);
    const bool refused = p && p->state == AVPLAYER_CONFIG_REFUSED && !p->streams;
    pthread_mutex_unlock(&g_avplayer_lock);
    if (!refused)
        rl_orbis_stop("orbis-avplayer", "sceAvPlayerStop: unsupported player state");
    return AVPLAYER_NOT_STARTED;
}

uint64_t h_sceAvPlayerStreamCount(rl_orbis_call *k)
{
    pthread_mutex_lock(&g_avplayer_lock);
    const avplayer *p = *find_player(k->a[0]);
    const bool live = p != NULL;
    const uint32_t count = live ? p->streams : 0;
    pthread_mutex_unlock(&g_avplayer_lock);
    if (!live)
        rl_orbis_stop("orbis-avplayer", "sceAvPlayerStreamCount: unknown player handle");
    return count;
}

uint64_t h_sceAvPlayerClose(rl_orbis_call *k)
{
    pthread_mutex_lock(&g_avplayer_lock);
    avplayer **entry = find_player(k->a[0]);
    avplayer *p = *entry;
    if (p)
        *entry = p->next;
    pthread_mutex_unlock(&g_avplayer_lock);
    if (!p)
        rl_orbis_stop("orbis-avplayer", "sceAvPlayerClose: unknown player handle");
    const uint64_t release = p->release, object = p->object, handle = p->handle;
    free(p);
    (void)rl_orbis_call_guest(k->c, release, object, handle, 0);
    return 0;
}

uint64_t h_sceAvPlayerIsActive(rl_orbis_call *k)
{
    (void)k;
    rl_orbis_stop("orbis-avplayer", "sceAvPlayerIsActive: return ABI is not established");
}
