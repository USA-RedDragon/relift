/**
 * @file ctrsvc.h
 * @brief What the host services share: a command table per service, the
 * dispatch that parses a request and calls the command's handler, and the
 * reply helpers (result, handles, static buffers, mapped buffers).
 *
 * A handler reads its inputs from k->cmd and k->r before it writes the reply
 * words into k->cmd (the reply overwrites the request), and returns 0, or
 * nonzero after it stopped the program with a report.
 */
#ifndef RELIFT_3DS_CTRSVC_H
#define RELIFT_3DS_CTRSVC_H

#include "ctr.h"

/** @brief One request being handled. */
typedef struct ctr_call {
    rl_ctx *c;
    ctr_thread *t;
    ctr_session *s;
    uint32_t *cmd;
    ctr_ipc_req r;
} ctr_call;

typedef int ctr_cmd_fn(ctr_call *k);

/** @brief A command of a service: its id (the header's upper 16 bits), name and handler. */
typedef struct ctr_cmd {
    uint32_t id;
    const char *name;
    ctr_cmd_fn *fn;
} ctr_cmd;

/** @brief Parses the request in cmd and calls the handler of its command in tab, or stops for an unknown command. */
int ctr_dispatch(rl_ctx *c, ctr_session *s, uint32_t *cmd, const ctr_cmd *tab, size_t n);

/** @brief The name of command id in tab, NULL when tab has none. */
const char *ctr_cmd_name(const ctr_cmd *tab, size_t n, uint32_t id);

/** @brief Defines the dispatch and command-name functions of a service with the command table tab. */
#define CTR_SERVICE_TABLE(prefix, tab)                                                                      \
    static int prefix##_handle(rl_ctx *c, ctr_session *s, uint32_t *cmd)                                  \
    {                                                                                                       \
        return ctr_dispatch(c, s, cmd, tab, sizeof tab / sizeof tab[0]);                                    \
    }                                                                                                       \
    static const char *prefix##_name(uint32_t id) { return ctr_cmd_name(tab, sizeof tab / sizeof tab[0], id); }

/** @brief Ends the reply: result in word 1, normal words (counting the result) already in place. Returns 0. */
int ctr_reply(ctr_call *k, uint32_t result, uint32_t normal);

/** @brief As ctr_reply, then the objects given to the client as handles (NULL gives handle 0). */
int ctr_reply_handles(ctr_call *k, uint32_t result, uint32_t normal, ctr_obj *const *objs, uint32_t n);

/** @brief Appends a static buffer descriptor (index, client address, size) to the reply. */
void ctr_reply_static(ctr_call *k, uint32_t index, uint32_t addr, uint32_t size);

/** @brief Appends a mapped buffer descriptor that hands buffer i of the request back. */
void ctr_reply_mapped(ctr_call *k, uint32_t i);

/**
 * @brief Writes size bytes of data into the client's receive static buffer index and appends its descriptor. False
 * when the client has no such buffer that fits (nothing appended).
 */
bool ctr_reply_static_out(ctr_call *k, uint32_t index, const void *data, uint32_t size);

/** @brief The request's static buffer of index: its address and size; false when it sent none. */
bool ctr_in_static(const ctr_call *k, uint32_t index, uint32_t *addr, uint32_t *size);

/** @brief The request's mapped buffer i: its address and size; false when it sent fewer. */
bool ctr_in_mapped(const ctr_call *k, uint32_t i, uint32_t *addr, uint32_t *size);

/** @brief Stops the program: the command is known but the case it asks for (what) is not implemented. Returns 1. */
int ctr_unsupported(ctr_call *k, const char *fmt, ...) RL_PRINTF(2, 3);

/** @brief A new event of reset type, one reference (not in the handle table). */
ctr_event *ctr_event_new(uint32_t reset);

/** @brief Signals e. Called with the kernel lock held, as every helper here is. */
void ctr_event_signal(ctr_event *e);

/** @brief A kernel-allocated memory block of size bytes the client maps with perm, one reference; NULL when out of memory. */
ctr_memblock *ctr_memblock_kernel(uint32_t size, uint32_t my_perm, uint32_t other_perm);

#endif
