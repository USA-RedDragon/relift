#include "mod_save.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <relift/mods.h>

typedef struct listener {
    struct listener *next;
    rl_mod_save_commit_fn fn;
    void *user;
    int mod;
} listener;

typedef struct last_read {
    struct last_read *next;
    rl_mod_save_file file;
} last_read;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic(listener *) listeners;
static last_read *reads;
static uint64_t generation;

int rl_mod_save_on_commit(int mod, rl_mod_save_commit_fn fn, void *userdata)
{
    if (!fn || mod < -1)
        return EINVAL;
    listener *l = malloc(sizeof *l);
    if (!l)
        return ENOMEM;
    *l = (listener){ .fn = fn, .user = userdata, .mod = mod };
    pthread_mutex_lock(&lock);
    l->next = atomic_load_explicit(&listeners, memory_order_relaxed);
    atomic_store_explicit(&listeners, l, memory_order_release);
    pthread_mutex_unlock(&lock);
    return 0;
}

bool rl_save_events_enabled(void) { return atomic_load_explicit(&listeners, memory_order_relaxed) != NULL; }

bool rl_save_event_init(rl_mod_save_file *out, const uint64_t user[2], const char *mount, const char *relative)
{
    const char *name = strrchr(relative, '/');
    name = name ? name + 1 : relative;
    size_t nm = strlen(mount), nn = strlen(name);
    if (!nn || nm >= sizeof out->mount || nn >= sizeof out->name)
        return false;
    memset(out, 0, sizeof *out);
    int n = snprintf(out->path, sizeof out->path, "%s/%s", mount, relative);
    if (n < 0 || (size_t)n >= sizeof out->path)
        return false;
    memcpy(out->mount, mount, nm + 1);
    memcpy(out->name, name, nn + 1);
    memcpy(out->user_id, user, sizeof out->user_id);
    return true;
}

enum { PIN_COUNT = 32 };
static struct {
    rl_mod_save_file file;
    rl_save_parent *parent;
} pins[PIN_COUNT];
static unsigned next_pin, used;

static void remember(const rl_mod_save_file *file, rl_save_parent *parent)
{
    unsigned i = next_pin;
    next_pin = (next_pin + 1) % PIN_COUNT;
    if (used < PIN_COUNT)
        ++used;
    rl_save_parent_release(pins[i].parent);
    pins[i].file = *file;
    pins[i].parent = parent;
}

rl_save_parent *rl_save_event_parent(const rl_mod_save_file *file)
{
    pthread_mutex_lock(&lock);
    rl_save_parent *parent = NULL;
    for (unsigned n = 1; n <= used; ++n) {
        unsigned i = (next_pin + PIN_COUNT - n) % PIN_COUNT;
        if (!memcmp(file, &pins[i].file, sizeof *file)) {
            parent = pins[i].parent;
            if (parent)
                rl_save_parent_retain(parent);
            break;
        }
    }
    pthread_mutex_unlock(&lock);
    return parent;
}

void rl_save_event_read(const rl_mod_save_file *file, rl_save_parent *parent)
{
    if (!rl_save_events_enabled()) {
        rl_save_parent_release(parent);
        return;
    }
    pthread_mutex_lock(&lock);
    remember(file, parent);
    last_read **p = &reads;
    while (*p && (strcmp((*p)->file.mount, file->mount) || strcmp((*p)->file.path, file->path) ||
                  memcmp((*p)->file.user_id, file->user_id, sizeof file->user_id)))
        p = &(*p)->next;
    last_read *r = *p;
    if (r)
        *p = r->next;
    else
        r = malloc(sizeof *r);
    if (r) {
        r->file = *file;
        r->next = reads;
        reads = r;
    }
    pthread_mutex_unlock(&lock);
}

int rl_mod_save_last_read(const char *mount, const char *const *names, size_t name_count, rl_mod_save_file *out)
{
    if (!out || (name_count && !names))
        return 0;
    char *resolved = NULL;
    if (mount && *mount) {
#if defined(_WIN32)
        resolved = _fullpath(NULL, mount, 0);
#else
        resolved = realpath(mount, NULL);
#endif
    }
    if (resolved)
        mount = resolved;
    int found = 0;
    pthread_mutex_lock(&lock);
    for (const last_read *r = reads; r; r = r->next) {
        if (mount && strcmp(mount, r->file.mount))
            continue;
        size_t i = 0;
        while (i < name_count && (!names[i] || strcmp(names[i], r->file.name)))
            ++i;
        if (name_count && i == name_count)
            continue;
        *out = r->file;
        found = 1;
        break;
    }
    pthread_mutex_unlock(&lock);
    free(resolved);
    return found;
}

uint64_t rl_save_event_generation(void)
{
    pthread_mutex_lock(&lock);
    uint64_t g = ++generation;
    pthread_mutex_unlock(&lock);
    return g;
}

void rl_save_event_committed(const rl_mod_save_file *file, rl_save_parent *parent)
{
    pthread_mutex_lock(&lock);
    remember(file, parent);
    pthread_mutex_unlock(&lock);
    for (const listener *l = atomic_load_explicit(&listeners, memory_order_acquire); l; l = l->next)
        if (l->mod < 0 || rl_mod_on((uint32_t)l->mod))
            l->fn(file, l->user);
}
