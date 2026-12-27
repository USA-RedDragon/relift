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

/** @brief https://3dbrew.org/wiki/Socket_Services limits SOC to 64 sockets, with one initialization per PID.
 * Relift has one guest process. Descriptors are local to its offline network service, never host fds.
 */
static struct {
    ctr_session *owner;
    uint8_t type[64];
} sockets;

static void release_buffer(ctr_obj *obj)
{
    ctr_session *session = (ctr_session *)obj;
    if (sockets.owner == session) {
        sockets.owner = NULL;
        for (size_t i = 0; i < sizeof sockets.type; i++)
            sockets.type[i] = 0;
    }
    if (session->state)
        ctr_obj_unref(session->state);
    session->state = NULL;
}

/** @brief https://3dbrew.org/wiki/SOCU:InitializeSockets and libctru soc/soc_init.c. */
static int initialize_sockets(ctr_call *k)
{
    if (!buffer_request(k) || !k->cmd[1])
        return ctr_unsupported(k, "InitializeSockets requires one new shared socket buffer");
    if (sockets.owner)
        return ctr_reply(k, 0xC8A0700Bu, 1);
    sockets.owner = k->s;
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

/** @brief libctru services/soc/soc_common.c _net_error_code_map: EBADF 8, EMFILE 33, ENETDOWN 38.
 * Word one is the IPC result; word two carries the signed socket operation result. */
static int socket_result(ctr_call *k, int value)
{
    k->cmd[2] = (uint32_t)value;
    return ctr_reply(k, CTR_OK, 2);
}

/** @brief https://3dbrew.org/wiki/SOCU:socket and libctru services/soc/soc_socket.c. */
static int socket_open(ctr_call *k)
{
    if (k->s != sockets.owner || k->cmd[0] != 0x000200C2u || !k->r.has_pid || k->cmd[1] != 2 ||
        (k->cmd[2] != 1 && k->cmd[2] != 2) || k->cmd[3])
        return ctr_unsupported(k, "expected initialized IPv4 stream or datagram socket, protocol zero");
    for (size_t i = 0; i < sizeof sockets.type; i++) {
        if (!sockets.type[i]) {
            sockets.type[i] = (uint8_t)k->cmd[2];
            return socket_result(k, (int)i + 1);
        }
    }
    return socket_result(k, -33);
}

/** @brief https://3dbrew.org/wiki/SOCU:close and https://3dbrew.org/wiki/SOCU:connect.
 * libctru services/soc/soc_connect.c sends eight bytes for AF_INET even with a larger addrlen.
 * Relift's offline console has no external network interface; no connection is attempted. */
static int socket_operation(ctr_call *k)
{
    if (k->s != sockets.owner || !k->r.has_pid || (k->cmd[0] != 0x000B0042u && k->cmd[0] != 0x00060084u))
        return ctr_unsupported(k, "expected initialized socket request with process ID");
    uint32_t slot = k->cmd[1] - 1;
    if (slot >= sizeof sockets.type || !sockets.type[slot])
        return socket_result(k, -8);
    if (k->r.id == 0xB) {
        sockets.type[slot] = 0;
        return socket_result(k, 0);
    }
    uint8_t addr[8];
    if (sockets.type[slot] != 1 || k->cmd[2] < sizeof addr || k->r.static_count != 1 ||
        k->r.statics[0].index || k->r.statics[0].size != sizeof addr ||
        !ctr_read(k->r.statics[0].addr, addr, sizeof addr) || addr[0] != sizeof addr || addr[1] != 2 ||
        addr[4] == 127 || !addr[4])
        return ctr_unsupported(k, "expected external IPv4 stream destination");
    return socket_result(k, -38);
}

/// coverage: 3ds/ipc soc:U:0x0001 soc:U:0x0002 soc:U:0x0006 soc:U:0x000B soc:U:0x0019 http:C:0x0001
static const ctr_cmd soc_cmds[] = {
    { 0x0001, "InitializeSockets", initialize_sockets },
    { 0x0002, "socket", socket_open },
    { 0x0006, "connect", socket_operation },
    { 0x000B, "close", socket_operation },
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
