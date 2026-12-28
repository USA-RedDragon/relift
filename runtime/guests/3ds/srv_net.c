/** @file srv_net.c
 * @brief Buffer ownership for libctru's socInit and the offline httpcInit path.
 * https://github.com/devkitPro/libctru/tree/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/source/services
 */
#include "ctrsvc.h"
#include "services.h"

#include <stdlib.h>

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
    uint8_t type[64], flags[64];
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
            sockets.flags[i] = 0;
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

/** @brief https://3dbrew.org/wiki/SOCU:fcntl and libctru services/soc/soc_fcntl.c.
 * The guest flag bit is independent of the host's O_NONBLOCK. */
static int socket_flags(ctr_call *k)
{
    if (k->s != sockets.owner || k->cmd[0] != 0x001300C2u || !k->r.has_pid)
        return ctr_unsupported(k, "expected initialized fcntl request with process ID");
    uint32_t slot = k->cmd[1] - 1;
    if (slot >= sizeof sockets.type || !sockets.type[slot])
        return socket_result(k, -8);
    if (k->cmd[2] == 3)
        return socket_result(k, sockets.flags[slot]);
    if (k->cmd[2] != 4 || (k->cmd[3] & ~4u))
        return ctr_unsupported(k, "unknown fcntl operation or socket flags");
    sockets.flags[slot] = (uint8_t)k->cmd[3];
    return socket_result(k, 0);
}

/// coverage: 3ds/ipc soc:U:0x0001 soc:U:0x0002 soc:U:0x0006 soc:U:0x000B soc:U:0x0013 soc:U:0x0019 http:C:0x0001
static const ctr_cmd soc_cmds[] = {
    { 0x0001, "InitializeSockets", initialize_sockets },
    { 0x0002, "socket", socket_open },
    { 0x0006, "connect", socket_operation },
    { 0x000B, "close", socket_operation },
    { 0x0013, "fcntl", socket_flags },
    { 0x0019, "ShutdownSockets", shutdown_sockets },
};

static const ctr_cmd http_cmds[] = {
    { 0x0001, "Initialize", initialize_http },
    { 0x0002, "CreateContext", NULL },
    { 0x0039, "Finalize", NULL },
};

/** @brief https://3dbrew.org/wiki/BOSSU:InitializeSession ignores program ID. The zero-ID form of
 * https://3dbrew.org/wiki/BOSSP:InitializeSessionPrivileged binds the caller too (libctru bossInit).
 */
static int boss_initialize(ctr_call *k)
{
    if (!k->r.has_pid || (k->cmd[0] != 0x00010082u &&
        (k->cmd[0] != 0x04010082u || k->s->service != &ctr_srv_boss_p || k->cmd[1] || k->cmd[2])))
        return ctr_unsupported(k, "only the calling program's BOSS data is available");
    k->s->state = &ctr_p;
    return ctr_reply(k, CTR_OK, 1);
}

/** @brief https://3dbrew.org/wiki/BOSSU:CancelTask and https://3dbrew.org/wiki/BOSSU:GetTaskState.
 * https://3dbrew.org/wiki/BOSSU:UnregisterTask uses a step ID and the same mapped task ID.
 * No tasks are registered on this offline console: https://3dbrew.org/wiki/BOSS_Services#Errors.
 */
static int boss_missing_task(ctr_call *k, uint32_t normal)
{
    uint32_t n = k->cmd[1];
    uint8_t end;
    if (k->s->state != &ctr_p || k->r.mapped_count != 1 ||
        k->r.mapped[0].perm != 1 || n < 2 || n != k->r.mapped[0].size ||
        !ctr_read(k->r.mapped[0].addr + n - 1, &end, 1) || end)
        return ctr_unsupported(k, "expected an initialized BOSS session and terminated task ID");
    for (uint32_t i = 2; i <= normal; i++)
        k->cmd[i] = 0;
    ctr_reply(k, 0xC8A0F833u, normal);
    ctr_reply_mapped(k, 0);
    return 0;
}

static int boss_task(ctr_call *k)
{
    uint32_t h = k->cmd[0];
    bool state = h == 0x00200082u;
    bool unregister = h == 0x000C0082u && k->cmd[2] <= 0xFF;
    if (!state && !unregister && h != 0x001E0042u)
        return ctr_unsupported(k, "expected an initialized BOSS session and terminated task ID");
    return boss_missing_task(k, state ? 4 : 1);
}

/** @brief BOSSU:GetTaskInterval, GetTaskCount, GetTaskServiceStatus, GetTaskResult,
 * GetTaskCommErrorCode, GetTaskStatus, GetTaskError, GetTaskInfo and GetTaskPriority.
 * An empty store has no entry to populate the scalar or context-property outputs.
 * See the per-command request/reply layouts and the BOSS Services error table on 3dbrew. */
static int boss_query_task(ctr_call *k)
{
    if (k->s->service == &ctr_srv_boss_u) {
        switch (k->cmd[0]) {
        case 0x00190042u:
        case 0x001A0042u:
        case 0x001B0042u:
        case 0x00340042u:
            return boss_missing_task(k, 2);
        case 0x00210042u:
        case 0x00220042u:
            return boss_missing_task(k, 4);
        case 0x002300C2u:
            if (k->cmd[2] <= 1 && k->cmd[3] <= 0xFF)
                return boss_missing_task(k, 2);
            break;
        case 0x00240082u:
            if (k->cmd[2] <= 0xFF)
                return boss_missing_task(k, 2);
            break;
        case 0x00250082u:
            if (k->cmd[2] <= 0xFF)
                return boss_missing_task(k, 1);
            break;
        }
    }
    return ctr_unsupported(k, "expected an initialized BOSS session and terminated task ID");
}

/** @brief BOSSU:GetNsDataHeaderInfo, ReadNsData, GetNsDataAdditionalInfo,
 * GetNsDataNewFlag and GetNsDataLastUpdate. An absent NS Data ID does not
 * write to the caller's buffer. See 3dbrew's BOSS Services error table. */
static int boss_query_data(ctr_call *k)
{
    uint32_t h = k->cmd[0], normal = 0, size = 0;
    if (k->s->service != &ctr_srv_boss_u || k->s->state != &ctr_p)
        return ctr_ipc_unknown(k->c, k->s, h);
    switch (h) {
    case 0x002700C2u: {
        static const uint32_t sizes[] = { 8, 4, 4, 4, 4, 4, 0x20 };
        uint32_t type = k->cmd[2];
        if (type < sizeof sizes / sizeof sizes[0] && k->cmd[3] == sizes[type]) {
            normal = 1;
            size = k->cmd[3];
        }
        break;
    }
    case 0x00280102u:
        if (k->cmd[3] <= INT32_MAX && k->cmd[4]) {
            normal = 3;
            size = k->cmd[4];
        }
        break;
    case 0x002A0040u:
    case 0x002C0040u:
        normal = 2;
        break;
    case 0x002D0040u:
        normal = 3;
        break;
    }
    if (!normal || (size && (k->r.mapped_count != 1 || k->r.mapped[0].perm != 2 ||
                             k->r.mapped[0].size != size)))
        return ctr_ipc_unknown(k->c, k->s, h);
    for (uint32_t i = 2; i <= normal; i++)
        k->cmd[i] = 0;
    ctr_reply(k, 0xC8A0F843u, normal);
    if (size)
        ctr_reply_mapped(k, 0);
    return 0;
}

/** @brief https://3dbrew.org/wiki/BOSSU:DeleteNsData and https://3dbrew.org/wiki/BOSS_Services#Errors.
 * No SpotPass content has been downloaded for the current program. */
static int boss_delete_data(ctr_call *k)
{
    if (k->s->state != &ctr_p || k->cmd[0] != 0x00260040u)
        return ctr_unsupported(k, "expected an initialized BOSS session and one NS data ID");
    return ctr_reply(k, 0xC8A0F843u, 1);
}

/// coverage: 3ds/ipc boss:U:0x0001 boss:U:0x000C boss:U:0x001E boss:U:0x0020 boss:U:0x0026
/// coverage: 3ds/ipc boss:U:0x0019 boss:U:0x001A boss:U:0x001B boss:U:0x0021 boss:U:0x0022 boss:U:0x0023 boss:U:0x0024 boss:U:0x0025 boss:U:0x0034
/// coverage: 3ds/ipc boss:U:0x0027 boss:U:0x0028 boss:U:0x002A boss:U:0x002C boss:U:0x002D
static const ctr_cmd boss_cmds[] = {
    { 0x0001, "InitializeSession", boss_initialize },
    { 0x0002, "SetStorageInfo", NULL },
    { 0x000B, "RegisterTask", NULL },
    { 0x000C, "UnregisterTask", boss_task },
    { 0x0019, "GetTaskInterval", boss_query_task },
    { 0x001A, "GetTaskCount", boss_query_task },
    { 0x001B, "GetTaskServiceStatus", boss_query_task },
    { 0x001E, "CancelTask", boss_task },
    { 0x0020, "GetTaskState", boss_task },
    { 0x0021, "GetTaskResult", boss_query_task },
    { 0x0022, "GetTaskCommErrorCode", boss_query_task },
    { 0x0023, "GetTaskStatus", boss_query_task },
    { 0x0024, "GetTaskError", boss_query_task },
    { 0x0025, "GetTaskInfo", boss_query_task },
    { 0x0026, "DeleteNsData", boss_delete_data },
    { 0x0027, "GetNsDataHeaderInfo", boss_query_data },
    { 0x0028, "ReadNsData", boss_query_data },
    { 0x002A, "GetNsDataAdditionalInfo", boss_query_data },
    { 0x002C, "GetNsDataNewFlag", boss_query_data },
    { 0x002D, "GetNsDataLastUpdate", boss_query_data },
    { 0x0034, "GetTaskPriority", boss_query_task },
    { 0x0401, "InitializeSessionPrivileged", boss_initialize },
};

CTR_SERVICE_TABLE(boss, boss_cmds)
const ctr_service ctr_srv_boss_u = { "boss:U", boss_handle, boss_name };
const ctr_service ctr_srv_boss_p = { "boss:P", boss_handle, boss_name };

/** @brief Session-local empty containers, not certificates or TLS connections. */
typedef struct ssl_chain {
    uint32_t id;
    struct ssl_chain *next;
} ssl_chain;

typedef struct ssl_main {
    uint32_t last;
    ssl_chain *chains;
} ssl_main;

static void ssl_drop(ctr_obj *obj)
{
    ctr_session *session = (ctr_session *)obj;
    ssl_main *main = session->state;
    while (main->chains) {
        ssl_chain *chain = main->chains;
        main->chains = chain->next;
        free(chain);
    }
    free(main);
}

/** @brief https://3dbrew.org/wiki/SSLC:Initialize and libctru services/sslc.c sslcInit/sslcExit. */
static int ssl_initialize(ctr_call *k)
{
    if (k->cmd[0] != 0x00010002u || !k->r.has_pid || k->s->state)
        return ctr_unsupported(k, "expected a new SSL main session and process ID");
    k->s->state = calloc(1, sizeof(ssl_main));
    if (!k->s->state)
        return ctr_unsupported(k, "cannot allocate SSL session");
    k->s->o.drop = ssl_drop;
    return ctr_reply(k, CTR_OK, 1);
}

/** @brief https://3dbrew.org/wiki/SSLC:CreateRootCertChain, https://3dbrew.org/wiki/SSLC:DestroyRootCertChain
 * and https://3dbrew.org/wiki/SSL_Services (missing root-chain handle 0xD8A0B836). */
static int ssl_container(ctr_call *k)
{
    ssl_main *main = k->s->state;
    if (!main || (k->cmd[0] != 0x00030000u && k->cmd[0] != 0x00040040u))
        return ctr_unsupported(k, "expected main-session root chain request");
    if (k->r.id == 3) {
        ssl_chain *chain = main->last == UINT32_MAX ? NULL : malloc(sizeof *chain);
        if (!chain)
            return ctr_unsupported(k, "cannot allocate empty chain handle");
        chain->id = ++main->last;
        chain->next = main->chains;
        main->chains = chain;
        k->cmd[2] = chain->id;
        return ctr_reply(k, CTR_OK, 2);
    }
    ssl_chain **link = &main->chains;
    while (*link && (*link)->id != k->cmd[1])
        link = &(*link)->next;
    if (!*link)
        return ctr_reply(k, 0xD8A0B836u, 1);
    ssl_chain *chain = *link;
    *link = chain->next;
    free(chain);
    return ctr_reply(k, CTR_OK, 1);
}

/// coverage: 3ds/ipc ssl:C:0x0001 ssl:C:0x0003 ssl:C:0x0004
static const ctr_cmd ssl_cmds[] = {
    { 0x0001, "Initialize", ssl_initialize },
    { 0x0002, "CreateContext", NULL },
    { 0x0003, "CreateRootCertChain", ssl_container },
    { 0x0004, "DestroyRootCertChain", ssl_container },
    { 0x0005, "AddTrustedRootCA", NULL },
    { 0x0012, "InitializeConnectionSession", NULL },
};

CTR_SERVICE_TABLE(ssl, ssl_cmds)
const ctr_service ctr_srv_ssl_c = { "ssl:C", ssl_handle, ssl_name };

typedef struct uds_session {
    ctr_obj *buffer;
    ctr_event *changed;
} uds_session;

static void uds_drop(ctr_obj *obj)
{
    ctr_session *session = (ctr_session *)obj;
    uds_session *uds = session->state;
    if (uds) {
        ctr_obj_unref(uds->buffer);
        ctr_obj_unref(&uds->changed->o);
        free(uds);
        session->state = NULL;
    }
}

/** @brief https://3dbrew.org/wiki/NWMUDS:InitializeWithVersion and libctru services/uds.c
 * udsipc_InitializeWithVersion. No bindings or network exist on the offline console. */
static int uds_initialize(ctr_call *k)
{
    if (k->s->state || k->cmd[0] != 0x001B0302u || k->cmd[12] != 0x400 || k->cmd[13] ||
        k->r.handle_count != 1 || k->r.handles[0]->kind != CTR_K_MEMBLOCK)
        return ctr_unsupported(k, "expected a new UDS v0x400 session with shared memory");
    ctr_memblock *block = (ctr_memblock *)k->r.handles[0];
    if (!block->size || block->size != k->cmd[1] || block->my_perm || block->other_perm != 3)
        return ctr_unsupported(k, "UDS shared memory size or permissions");
    uds_session *uds = calloc(1, sizeof *uds);
    if (!uds || !(uds->changed = ctr_event_new(CTR_RESET_ONESHOT))) {
        free(uds);
        return ctr_unsupported(k, "cannot allocate UDS status event");
    }
    uds->buffer = &block->o;
    ctr_obj_ref(uds->buffer);
    k->s->state = uds;
    k->s->o.drop = uds_drop;
    ctr_obj *event = &uds->changed->o;
    ctr_reply_handles(k, CTR_OK, 1, &event, 1);
    if (!k->cmd[3]) {
        uds_drop(&k->s->o);
        return ctr_unsupported(k, "cannot share UDS status event");
    }
    k->cmd[2] = 0;
    return 0;
}

/** @brief https://3dbrew.org/wiki/NWMUDS:GetConnectionStatus specifies 0x30 zero bytes except status 3
 * immediately after initialization. https://3dbrew.org/wiki/NWMUDS:Finalize releases the session. */
static int uds_control(ctr_call *k)
{
    if (!k->s->state || k->r.normal || k->r.translate)
        return ctr_unsupported(k, "expected an initialized UDS session without parameters");
    if (k->r.id == 3) {
        uds_drop(&k->s->o);
        return ctr_reply(k, CTR_OK, 1);
    }
    if (k->r.id == 0x001A) {
        k->cmd[2] = 0;
        return ctr_reply(k, CTR_OK, 2);
    }
    k->cmd[2] = 3;
    for (unsigned i = 3; i < 14; i++)
        k->cmd[i] = 0;
    return ctr_reply(k, CTR_OK, 13);
}

/// coverage: 3ds/ipc nwm::UDS:0x0003 nwm::UDS:0x000B nwm::UDS:0x001A nwm::UDS:0x001B
static const ctr_cmd uds_cmds[] = {
    { 0x0001, "Initialize", NULL },
    { 0x0003, "Finalize", uds_control },
    { 0x000B, "GetConnectionStatus", uds_control },
    { 0x000F, "StartScan", NULL },
    { 0x0012, "Bind", NULL },
    { 0x001A, "GetChannel", uds_control },
    { 0x001B, "InitializeWithVersion", uds_initialize },
};

CTR_SERVICE_TABLE(uds, uds_cmds)
const ctr_service ctr_srv_uds = { "nwm::UDS", uds_handle, uds_name };

CTR_SERVICE_TABLE(soc, soc_cmds)
CTR_SERVICE_TABLE(http, http_cmds)

const ctr_service ctr_srv_soc_u = { "soc:U", soc_handle, soc_name };
const ctr_service ctr_srv_http_c = { "http:C", http_handle, http_name };
