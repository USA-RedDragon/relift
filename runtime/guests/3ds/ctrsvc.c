/**
 * @file ctrsvc.c
 * @brief The command dispatch and reply helpers the host services share.
 */
#include "ctrsvc.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

const char *ctr_cmd_name(const ctr_cmd *tab, size_t n, uint32_t id)
{
    for (size_t i = 0; i < n; i++)
        if (tab[i].id == id)
            return tab[i].name;
    return NULL;
}

int ctr_dispatch(rl_ctx *c, ctr_session *s, uint32_t *cmd, const ctr_cmd *tab, size_t n)
{
    ctr_call k = { .c = c, .t = ctr_self(c), .s = s, .cmd = cmd };
    uint32_t header = cmd[0];
    uint32_t id = ctr_ipc_id(header);
    const ctr_cmd *e = NULL;
    for (size_t i = 0; i < n && !e; i++)
        if (tab[i].id == id)
            e = &tab[i];
    if (!e || !e->fn)
        return ctr_ipc_unknown(c, s, header);
    const char *why;
    uint32_t res = ctr_ipc_parse(k.t, cmd, &k.r, &why);
    if (res != CTR_OK) {
        cmd[1] = res;
        ctr_ipc_reply(cmd, id, 1, NULL, 0);
        return 0;
    }
    int stop = e->fn(&k);
    ctr_ipc_req_free(&k.r);
    return stop;
}

int ctr_reply(ctr_call *k, uint32_t result, uint32_t normal)
{
    k->cmd[1] = result;
    ctr_ipc_reply(k->cmd, k->r.id, normal, NULL, 0);
    return 0;
}

int ctr_reply_handles(ctr_call *k, uint32_t result, uint32_t normal, ctr_obj *const *objs, uint32_t n)
{
    k->cmd[1] = result;
    ctr_ipc_reply(k->cmd, k->r.id, normal, objs, n);
    return 0;
}

static void append(ctr_call *k, uint32_t a, uint32_t b)
{
    uint32_t h = k->cmd[0];
    uint32_t normal = ctr_ipc_normal(h), translate = ctr_ipc_translate(h);
    uint32_t at = 1u + normal + translate;
    if (at + 2u > 64u)
        return;
    k->cmd[at] = a;
    k->cmd[at + 1u] = b;
    k->cmd[0] = ctr_ipc_header(ctr_ipc_id(h), normal, translate + 2u);
}

void ctr_reply_static(ctr_call *k, uint32_t index, uint32_t addr, uint32_t size)
{
    append(k, 0x2u | (index & 0xFu) << 10 | size << 14, addr);
}

void ctr_reply_mapped(ctr_call *k, uint32_t i)
{
    if (i >= k->r.mapped_count)
        return;
    append(k, 0x8u | k->r.mapped[i].perm << 1 | k->r.mapped[i].size << 4, k->r.mapped[i].addr);
}

bool ctr_reply_static_out(ctr_call *k, uint32_t index, const void *data, uint32_t size)
{
    uint32_t addr = 0;
    if (!ctr_ipc_static_out(k->t, index, data, size, &addr))
        return false;
    ctr_reply_static(k, index, addr, size);
    return true;
}

bool ctr_in_static(const ctr_call *k, uint32_t index, uint32_t *addr, uint32_t *size)
{
    for (uint32_t i = 0; i < k->r.static_count; i++) {
        if (k->r.statics[i].index == index) {
            *addr = k->r.statics[i].addr;
            *size = k->r.statics[i].size;
            return true;
        }
    }
    return false;
}

bool ctr_in_mapped(const ctr_call *k, uint32_t i, uint32_t *addr, uint32_t *size)
{
    if (i >= k->r.mapped_count)
        return false;
    *addr = k->r.mapped[i].addr;
    *size = k->r.mapped[i].size;
    return true;
}

int ctr_unsupported(ctr_call *k, const char *fmt, ...)
{
    char what[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(what, sizeof what, fmt, ap);
    va_end(ap);
    const char *name = k->s->service->command_name ? k->s->service->command_name(k->r.id) : NULL;
    uint32_t code = rl_stop_code(k->c, "3ds", "service %s: command 0x%04x (%s): %s is not implemented", k->s->service->name,
                                 k->r.id, name ? name : "?", what);
    ctr_process_exit(code);
    return 1;
}

ctr_event *ctr_event_new(uint32_t reset)
{
    ctr_event *e = ctr_obj_new(CTR_K_EVENT, sizeof *e);
    if (e)
        e->reset = reset;
    return e;
}

void ctr_event_signal(ctr_event *e)
{
    e->signaled = true;
    ctr_obj_signaled(&e->o);
}

ctr_memblock *ctr_memblock_kernel(uint32_t size, uint32_t my_perm, uint32_t other_perm)
{
    uint32_t h = 0;
    ctr_memblock *b = NULL;
    if (ctr_memblock_create(0, size, my_perm, other_perm, &h) == CTR_OK) {
        b = ctr_handle_kind(NULL, h, CTR_K_MEMBLOCK);
        if (b)
            ctr_obj_ref(&b->o);
        ctr_handle_close(h);
    }
    return b;
}
