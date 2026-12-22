#ifndef RELIFT_MOD_FILE_H
#define RELIFT_MOD_FILE_H
#include <relift/mod_save.h>

typedef struct rl_mod_file_scope rl_mod_file_scope;
typedef enum rl_mod_file_result {
    RL_MOD_FILE_OK,
    RL_MOD_FILE_INVALID,
    RL_MOD_FILE_UNAVAILABLE,
    RL_MOD_FILE_NOT_FOUND,
    RL_MOD_FILE_TOO_SMALL,
    RL_MOD_FILE_IO,
    RL_MOD_FILE_COMMITTED_UNCERTAIN
} rl_mod_file_result;

RL_RUNTIME_API rl_mod_file_result rl_mod_file_scope_open(uint32_t mod, rl_mod_file_scope **out);
/** Accepts an exact copy of one of the last 32 read/commit publications.
 * The publisher pins the parent of the journal mount. Files live outside the
 * swapped tree in .relift-mods/<game-mod-user-slot digest>/. No caller path
 * is opened. A retained scope stays usable after event eviction. */
RL_RUNTIME_API rl_mod_file_result rl_mod_file_scope_from_save(uint32_t mod, const rl_mod_save_file *event,
                                                              rl_mod_file_scope **out);
RL_RUNTIME_API void rl_mod_file_scope_close(rl_mod_file_scope *scope);
/** One basename, 1..128 ASCII letters, digits, dots, dashes or underscores;
 * no leading/trailing dot. TOO_SMALL reports required bytes through size. */
RL_RUNTIME_API rl_mod_file_result rl_mod_file_read(const rl_mod_file_scope *scope, const char *name, void *data,
                                                   size_t capacity, size_t *size);
RL_RUNTIME_API rl_mod_file_result rl_mod_file_write(const rl_mod_file_scope *scope, const char *name, const void *data,
                                                    size_t size);
#endif
