#include "orbis_int.h"
#include <stdlib.h>

static pthread_mutex_t allocator_lock = PTHREAD_MUTEX_INITIALIZER;

static uint64_t nested_probe(rl_orbis_call *k)
{
    (void)k;
    if (pthread_mutex_trylock(&allocator_lock))
        rl_orbis_stop("orbis-virtual", "allocator lock held during callback");
    pthread_mutex_unlock(&allocator_lock);
    rl_vm *vm = rl_orbis_vm();
    if (pthread_mutex_trylock(&vm->lock))
        rl_orbis_stop("orbis-virtual", "VM lock held during callback");
    pthread_mutex_unlock(&vm->lock);
    return 88;
}

static uint64_t virtual_probe(rl_orbis_call *k)
{
    const uint64_t object = k->a[0];
    if (!object) {
        const char *mode = getenv("RELIFT_TEST_SLOT");
        return mode ? (uint64_t)atoi(mode) : 0;
    }
    uint64_t fields[2], slots[5];
    pthread_mutex_lock(&allocator_lock);
    bool read_ok = rl_orbis_read(object, fields, sizeof fields) &&
                   rl_orbis_read(fields[0], slots, sizeof slots);
    pthread_mutex_unlock(&allocator_lock);
    if (!read_ok)
        rl_orbis_stop("orbis-virtual", "unreadable allocator");
    for (unsigned i = 2; i <= 3; ++i) {
        uint64_t fn = slots[i];
        if (!fn || (!rl_dispatch_find_ctx(k->c, fn) && !rl_orbis_image_entry(fn)))
            rl_orbis_stop("orbis-virtual", "invalid slot %u", i);
    }
    uint64_t ptr = rl_orbis_call_guest(k->c, slots[2], object, k->a[1], fields[1]);
    if (rl_orbis_pending(k->c) || !ptr)
        return 0;
    uint64_t value = 777;
    if (!rl_orbis_write(ptr, &value, sizeof value))
        rl_orbis_stop("orbis-virtual", "unwritable allocation");
    (void)rl_orbis_call_guest(k->c, slots[3], object, ptr, fields[1]);
    return rl_orbis_pending(k->c) ? 0 : ptr;
}
