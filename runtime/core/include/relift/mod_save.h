#ifndef RELIFT_MOD_SAVE_H
#define RELIFT_MOD_SAVE_H

#include <stddef.h>
#include <stdint.h>

#include <relift/abi_core.h>

typedef struct rl_mod_save_file {
    uint64_t user_id[2];
    uint64_t size;
    uint64_t generation;
    uint8_t sha256[32];
    char mount[4096];
    char path[4096];
    char name[4096];
} rl_mod_save_file;

typedef void (*rl_mod_save_commit_fn)(const rl_mod_save_file *file, void *userdata);

RL_RUNTIME_API int rl_mod_save_on_commit(int mod, rl_mod_save_commit_fn fn, void *userdata);
RL_RUNTIME_API int rl_mod_save_last_read(const char *mount, const char *const *names, size_t name_count,
                                         rl_mod_save_file *out);

#endif
