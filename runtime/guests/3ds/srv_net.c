/** @file srv_net.c
 * @brief Buffer ownership for libctru's socInit and the offline httpcInit path.
 * https://github.com/devkitPro/libctru/tree/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/source/services
 */
#include "ctrsvc.h"
#include "services.h"

static bool buffer_request(const ctr_call *k)
{
    if (k->cmd[0] != 0x00010044u || k->cmd[2] != 0x20 || k->cmd[4] != 0 || !k->r.has_pid)
        return false;
    if (!k->cmd[1])
        return !k->cmd[5];
    if (k->r.handle_count != 1 || k->r.handles[0]->kind != CTR_K_MEMBLOCK)
        return false;
    const ctr_memblock *block = (const ctr_memblock *)k->r.handles[0];
    return block->size == k->cmd[1] && block->other_perm == (CTR_PERM_R | CTR_PERM_W);
}

static void release_buffer(ctr_obj *obj)
{
    ctr_session *session = (ctr_session *)obj;
    ctr_obj_unref(session->state);
    session->state = NULL;
}

/** @brief https://3dbrew.org/wiki/SOCU:InitializeSockets and libctru soc/soc_init.c. */
static int initialize_sockets(ctr_call *k)
{
    if (!buffer_request(k) || !k->cmd[1] || k->s->state)
        return ctr_unsupported(k, "InitializeSockets requires one new shared socket buffer");
    ctr_obj_ref(k->r.handles[0]);
    k->s->state = k->r.handles[0];
    k->s->o.drop = release_buffer;
    return ctr_reply(k, CTR_OK, 1);
}

/** @brief https://3dbrew.org/wiki/SOCU:ShutdownSockets; socExit closes its own buffer handle first. */
static int shutdown_sockets(ctr_call *k)
{
    if (k->cmd[0] != 0x00190000u || !k->s->state)
        return ctr_unsupported(k, "ShutdownSockets without an initialized session");
    release_buffer(&k->s->o);
    return ctr_reply(k, CTR_OK, 1);
}

/** @brief https://3dbrew.org/wiki/HTTPC:Initialize and https://3dbrew.org/wiki/HTTP_Services#Error_codes.
 * libctru httpc.c also allows no POST buffer. Relift has no network connection. */
static int initialize_http(ctr_call *k)
{
    if (!buffer_request(k))
        return ctr_unsupported(k, "Initialize with an unsupported POST buffer");
    return ctr_reply(k, 0xD8A0A046u, 1);
}

/// coverage: 3ds/ipc soc:U:0x0001 soc:U:0x0019 http:C:0x0001
static const ctr_cmd soc_cmds[] = {
    { 0x0001, "InitializeSockets", initialize_sockets },
    { 0x0002, "socket", NULL },
    { 0x0019, "ShutdownSockets", shutdown_sockets },
};

static const ctr_cmd http_cmds[] = {
    { 0x0001, "Initialize", initialize_http },
    { 0x0002, "CreateContext", NULL },
    { 0x0039, "Finalize", NULL },
};

CTR_SERVICE_TABLE(soc, soc_cmds)
CTR_SERVICE_TABLE(http, http_cmds)

const ctr_service ctr_srv_soc_u = { "soc:U", soc_handle, soc_name };
const ctr_service ctr_srv_http_c = { "http:C", http_handle, http_name };
