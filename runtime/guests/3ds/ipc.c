/**
 * @file ipc.c
 * @brief The IPC core: a client's svcSendSyncRequest on a session to a
 * service the runtime implements. The request is the thread's command
 * buffer (TLS + 0x80): a header (command id in bits 31 to 16, the count of
 * normal words in bits 11 to 6, of translate words in bits 5 to 0), the
 * normal words, then translate descriptors (3dbrew, IPC): handles copied or
 * moved (and the calling process id), static buffers, PXI buffers and
 * mapped buffers. The service is host code, so a request runs on the
 * client's thread: the handler reads the words, takes the handles and reads
 * or writes the buffers in guest memory, and writes its reply (header,
 * result, values, handles for the client, static buffer descriptors) into
 * the same command buffer.
 */
#include "ctr.h"

#include <stdio.h>
#include <string.h>

#define CMD_WORDS 64u

static void session_drop(ctr_obj *o)
{
    (void)o;
}

ctr_session *ctr_session_new(const ctr_service *service)
{
    ctr_session *s = ctr_obj_new(CTR_K_SESSION, sizeof *s);
    if (!s)
        return NULL;
    s->o.drop = session_drop;
    s->service = service;
    return s;
}

void ctr_ipc_req_free(ctr_ipc_req *r)
{
    for (uint32_t i = 0; i < r->handle_count; i++)
        ctr_obj_unref(r->handles[i]);
    r->handle_count = 0;
}

uint32_t ctr_ipc_parse(ctr_thread *t, uint32_t *cmd, ctr_ipc_req *r, const char **why)
{
    memset(r, 0, sizeof *r);
    *why = NULL;
    uint32_t h = cmd[0];
    r->id = ctr_ipc_id(h);
    r->normal = ctr_ipc_normal(h);
    r->translate = ctr_ipc_translate(h);
    uint32_t end = 1u + r->normal + r->translate;
    if (end > CMD_WORDS) {
        *why = "the header counts more words than the command buffer holds";
        return CTR_WRONG_ARG;
    }
    for (uint32_t i = 1u + r->normal; i < end;) {
        uint32_t d = cmd[i++];
        if ((d & 0xFu) == 0) {
            uint32_t n = (d >> 26) + 1u;
            if (i + n > end) {
                *why = "a handle descriptor runs past the translate words";
                return CTR_WRONG_ARG;
            }
            for (uint32_t k = 0; k < n; k++, i++) {
                if (d & 0x20u) {
                    cmd[i] = ctr_p.pid;
                    r->has_pid = true;
                    continue;
                }
                uint32_t hv = cmd[i];
                ctr_obj *o = hv ? ctr_handle_get(t, hv) : NULL;
                if (hv && !o) {
                    *why = "a handle descriptor names an invalid handle";
                    ctr_ipc_req_free(r);
                    return CTR_INVALID_HANDLE;
                }
                if (o && r->handle_count < 16) {
                    ctr_obj_ref(o);
                    r->handles[r->handle_count++] = o;
                }
                if (o && (d & 0x10u))
                    ctr_handle_close(hv);
            }
        } else if ((d & 0xFu) == 0x2u) {
            if (i >= end || r->static_count >= 16) {
                *why = "a static buffer descriptor has no address word";
                ctr_ipc_req_free(r);
                return CTR_WRONG_ARG;
            }
            r->statics[r->static_count].index = (d >> 10) & 0xFu;
            r->statics[r->static_count].size = d >> 14;
            r->statics[r->static_count].addr = cmd[i++];
            r->static_count++;
        } else if ((d & 0xFu) == 0x4u || (d & 0xFu) == 0x6u) {
            *why = "PXI buffer descriptors are for ARM9 services, which no application service takes";
            ctr_ipc_req_free(r);
            return CTR_WRONG_ARG;
        } else if (d & 0x8u) {
            if (i >= end || r->mapped_count >= 16) {
                *why = "a mapped buffer descriptor has no address word";
                ctr_ipc_req_free(r);
                return CTR_WRONG_ARG;
            }
            uint32_t perm = (d >> 1) & 3u;
            uint32_t size = d >> 4;
            uint32_t addr = cmd[i++];
            if (!ctr_mem_ok(addr, size, (perm & CTR_PERM_W) != 0)) {
                *why = "a mapped buffer is not mapped with the access it asks for";
                ctr_ipc_req_free(r);
                return CTR_INVALID_ADDRESS;
            }
            r->mapped[r->mapped_count].addr = addr;
            r->mapped[r->mapped_count].size = size;
            r->mapped[r->mapped_count].perm = perm;
            r->mapped_count++;
        } else {
            *why = "an unknown translate descriptor";
            ctr_ipc_req_free(r);
            return CTR_WRONG_ARG;
        }
    }
    return CTR_OK;
}

void ctr_ipc_reply(uint32_t *cmd, uint32_t id, uint32_t normal, ctr_obj *const *move, uint32_t move_count)
{
    uint32_t translate = 0;
    uint32_t at = 1u + normal;
    if (move_count) {
        cmd[at++] = 0x10u | (move_count - 1u) << 26;
        for (uint32_t i = 0; i < move_count; i++) {
            uint32_t h = 0;
            if (move[i] && ctr_handle_add(move[i], &h) != CTR_OK)
                h = 0;
            cmd[at++] = h;
        }
        translate = 1u + move_count;
    }
    cmd[0] = ctr_ipc_header(id, normal, translate);
}

bool ctr_ipc_static_out(ctr_thread *t, uint32_t index, const void *data, uint32_t size, uint32_t *addr)
{
    uint32_t d = ctr_read32(t->tls + 0x180u + 8u * index);
    uint32_t a = ctr_read32(t->tls + 0x184u + 8u * index);
    if ((d & 0xFu) != 0x2u || (d >> 14) < size || !ctr_write(a, data, size))
        return false;
    *addr = a;
    return true;
}

int ctr_ipc_unknown(rl_ctx *c, ctr_session *s, uint32_t header)
{
    const char *name = s->service->command_name ? s->service->command_name(ctr_ipc_id(header)) : NULL;
    uint32_t code = rl_stop_code(c, "3ds", "service %s: command 0x%04x%s%s%s (header 0x%08x) is not implemented",
                                 s->service->name, ctr_ipc_id(header), name ? " (" : "", name ? name : "",
                                 name ? ")" : "", header);
    ctr_process_exit(code);
    return 1;
}

int ctr_ipc_request(rl_ctx *c, ctr_thread *t, ctr_session *s, uint32_t *result)
{
    uint32_t cmd[CMD_WORDS];
    uint32_t base = ctr_cmdbuf(t);
    if (!ctr_read(base, cmd, sizeof cmd)) {
        *result = CTR_INVALID_ADDRESS;
        return RL_OK;
    }
    for (uint32_t i = 0; i < CMD_WORDS; i++)
        cmd[i] = rl_guest_order32(cmd[i]);
    ctr_obj_ref(&s->o);
    int stop = s->service->handle(c, s, cmd);
    ctr_obj_unref(&s->o);
    if (stop)
        return rl_pend_exit_process(c, ctr_p.exit_code);
    uint32_t n = 1u + ctr_ipc_normal(cmd[0]) + ctr_ipc_translate(cmd[0]);
    if (n > CMD_WORDS)
        n = CMD_WORDS;
    for (uint32_t i = 0; i < n; i++)
        cmd[i] = rl_guest_order32(cmd[i]);
    ctr_write(base, cmd, n * 4u);
    *result = CTR_OK;
    return RL_OK;
}
