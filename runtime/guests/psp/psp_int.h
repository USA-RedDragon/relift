/**
 * @file psp_int.h
 * @brief The PSP machine's state, shared by psp.c and hle.c.
 */
#ifndef RELIFT_PSP_INT_H
#define RELIFT_PSP_INT_H

#include "psp.h"

struct rl_psp {
    /** @brief The memory window at physical addresses. */
    uint8_t *mem;
    /** @brief The guest thread. */
    struct rl_thread *t;
    /** @brief Where writes to stdout and stderr go. */
    rl_psp_sink *sink;
    /** @brief Its argument. */
    void *sink_user;
    /** @brief The next kernel object id (callbacks). */
    uint32_t next_uid;
    /** @brief The exit callback the program registered, 0 for none. */
    uint32_t exit_callback;
};

#endif
