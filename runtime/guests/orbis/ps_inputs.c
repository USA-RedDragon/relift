#include "ps_inputs.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

typedef struct input_copy {
    rl_ps_input key;
    size_t offset;
} input_copy;

struct rl_ps_inputs {
    const char *stop;
    bool sealed;
    size_t count, used;
    input_copy entries[RL_PS_INPUT_RANGES];
    uint8_t data[RL_PS_INPUT_BYTES];
};

rl_ps_inputs *rl_ps_inputs_new(void)
{
    return calloc(1, sizeof(rl_ps_inputs));
}

void rl_ps_inputs_free(rl_ps_inputs *set)
{
    free(set);
}

static bool valid(rl_ps_input k)
{
    const uint64_t end = UINT64_C(1) << 48;
    return k.kind >= RL_PS_LAUNCH && k.kind <= RL_PS_TEXTURE && k.bytes &&
           k.address < end && k.bytes <= end - k.address;
}

static const char *writable(const rl_ps_inputs *set)
{
    if (!set)
        return "PS inputs allocation";
    return set->sealed ? "PS inputs sealed" : set->stop;
}

const char *rl_ps_inputs_add(rl_ps_inputs *set, rl_ps_input key, const void *observed)
{
    const char *stop = writable(set);
    if (stop)
        return stop;
    if (!valid(key))
        return set->stop = "PS inputs range";
    if (!observed)
        return set->stop = "PS inputs source";
    if (set->count == RL_PS_INPUT_RANGES)
        return set->stop = "PS inputs range limit";
    if (key.bytes > RL_PS_INPUT_BYTES - set->used)
        return set->stop = "PS inputs byte limit";
    for (size_t i = 0; i < set->count; ++i) {
        rl_ps_input old = set->entries[i].key;
        if (old.kind == key.kind && old.address < key.address + key.bytes && key.address < old.address + old.bytes)
            return set->stop = "PS inputs overlap";
    }
    memcpy(set->data + set->used, observed, key.bytes);
    set->entries[set->count++] = (input_copy){ key, set->used };
    set->used += key.bytes;
    return NULL;
}

const char *rl_ps_inputs_seal(rl_ps_inputs *set)
{
    const char *stop = writable(set);
    if (stop)
        return stop;
    set->sealed = true;
    return NULL;
}

const char *rl_ps_inputs_get(const rl_ps_inputs *set, rl_ps_input key, const uint8_t **copy)
{
    if (!copy)
        return "PS inputs destination";
    *copy = NULL;
    if (!set)
        return "PS inputs allocation";
    if (set->stop)
        return set->stop;
    if (!set->sealed)
        return "PS inputs unsealed";
    if (!valid(key))
        return "PS inputs range";
    for (size_t i = 0; i < set->count; ++i) {
        const input_copy *entry = &set->entries[i];
        rl_ps_input old = entry->key;
        if (old.kind == key.kind && old.address == key.address && old.bytes == key.bytes) {
            *copy = set->data + entry->offset;
            return NULL;
        }
    }
    return "PS inputs missing";
}
