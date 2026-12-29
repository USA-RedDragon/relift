#ifndef RELIFT_LINUX_SYS_KEYS_H
#define RELIFT_LINUX_SYS_KEYS_H

#include "linux_priv.h"

enum {
    LX_KEY_EDQUOT = 122, LX_KEY_ENOKEY = 126, LX_KEY_EEXPIRED = 127, LX_KEY_EREVOKED = 128,
};

/** @brief Shared Linux key-management syscall numbers. */
enum {
    NR_add_key = 217,
    NR_request_key = 218,
    NR_keyctl = 219,
    X64_add_key = 248,
    X64_request_key = 249,
    X64_keyctl = 250,
    I386_add_key = 286,
    I386_request_key = 287,
    I386_keyctl = 288,
};

/** @brief The guest-only keyring syscall handler for nr, or NULL. */
lx_sys_fn *lx_keys_call(uint32_t nr);
/** @brief Repair keyring state in a newly forked child. */
void lx_keys_fork_child(void);
/** @brief Start with a new process key store. */
void lx_keys_init(void);
/** @brief Drop the dying task's private keyring. */
void lx_keys_thread_end(lx_thread *t);

#endif
