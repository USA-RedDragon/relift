/**
 * @file srv.c
 * @brief The srv: port (3dbrew, Services API): a program registers itself,
 * asks for the notification semaphore and gets a session to each service
 * by name. The services are the runtime's (ctr_p.services); a name the
 * program may ask for but that the runtime does not implement stops the
 * program with a report naming it, and a name outside the program's
 * service access list gets the console's error.
 */
#include "ctr.h"

#include <string.h>

enum {
    SRV_REGISTER_CLIENT = 0x1,
    SRV_ENABLE_NOTIFICATION = 0x2,
    SRV_GET_SERVICE_HANDLE = 0x5,
    SRV_IS_SERVICE_REGISTERED = 0xE
};

static const char *srv_command(uint32_t id)
{
    static const char *const names[] = { NULL,
                                         "RegisterClient",
                                         "EnableNotification",
                                         "RegisterService",
                                         "UnregisterService",
                                         "GetServiceHandle",
                                         "RegisterPort",
                                         "UnregisterPort",
                                         "GetPort",
                                         "Subscribe",
                                         "Unsubscribe",
                                         "ReceiveNotification",
                                         "PublishToSubscriber",
                                         "PublishAndGetSubscriber",
                                         "IsServiceRegistered" };
    return id < sizeof names / sizeof names[0] ? names[id] : NULL;
}

const ctr_service *ctr_service_find(const char *name)
{
    for (uint32_t i = 0; i < ctr_p.service_count; i++)
        if (!strcmp(ctr_p.services[i]->name, name))
            return ctr_p.services[i];
    return NULL;
}

static bool allowed(const char *name)
{
    if (!ctr_p.allowed)
        return true;
    for (uint32_t i = 0; i < ctr_p.allowed_count; i++)
        if (!strcmp(ctr_p.allowed[i], name))
            return true;
    return false;
}

/** @brief The service name of words w0 and w1 cut to len bytes (at most 8). */
static void name_of(uint32_t w0, uint32_t w1, uint32_t len, char out[9])
{
    for (uint32_t i = 0; i < 4; i++) {
        out[i] = (char)(w0 >> (8 * i));
        out[4 + i] = (char)(w1 >> (8 * i));
    }
    out[len < 8 ? len : 8] = 0;
}

static int missing(rl_ctx *c, const char *name, const char *what)
{
    uint32_t code = rl_stop_code(c, "3ds", "srv: %s %s: the service is not implemented", what, name);
    ctr_process_exit(code);
    return 1;
}

/// coverage:region 3ds/ipc kind=cases prefix=srv::
static int srv_handle(rl_ctx *c, ctr_session *s, uint32_t *cmd)
{
    ctr_thread *t = ctr_self(c);
    uint32_t id = ctr_ipc_id(cmd[0]);
    ctr_ipc_req r;
    const char *why;
    uint32_t res = ctr_ipc_parse(t, cmd, &r, &why);
    if (res != CTR_OK) {
        cmd[1] = res;
        ctr_ipc_reply(cmd, id, 1, NULL, 0);
        return 0;
    }
    switch (id) {
    case SRV_REGISTER_CLIENT:
        ctr_ipc_req_free(&r);
        cmd[1] = r.has_pid ? CTR_OK : CTR_WRONG_ARG;
        ctr_ipc_reply(cmd, id, 1, NULL, 0);
        return 0;
    case SRV_ENABLE_NOTIFICATION: {
        ctr_ipc_req_free(&r);
        ctr_semaphore *sem = ctr_obj_new(CTR_K_SEMAPHORE, sizeof *sem);
        if (!sem) {
            cmd[1] = CTR_OUT_OF_MEMORY;
            ctr_ipc_reply(cmd, id, 1, NULL, 0);
            return 0;
        }
        sem->max = 0x40;
        cmd[1] = CTR_OK;
        ctr_obj *o = &sem->o;
        ctr_ipc_reply(cmd, id, 1, &o, 1);
        cmd[2] = 0;
        ctr_obj_unref(o);
        return 0;
    }
    case SRV_GET_SERVICE_HANDLE: {
        ctr_ipc_req_free(&r);
        char name[9];
        name_of(cmd[1], cmd[2], cmd[3], name);
        if (!allowed(name)) {
            cmd[1] = CTR_SRV_NOT_REGISTERED;
            ctr_ipc_reply(cmd, id, 1, NULL, 0);
            return 0;
        }
        const ctr_service *svc = ctr_service_find(name);
        if (!svc)
            return missing(c, name, "GetServiceHandle");
        ctr_session *ss = ctr_session_new(svc);
        if (!ss) {
            cmd[1] = CTR_OUT_OF_MEMORY;
            ctr_ipc_reply(cmd, id, 1, NULL, 0);
            return 0;
        }
        cmd[1] = CTR_OK;
        ctr_obj *o = &ss->o;
        ctr_ipc_reply(cmd, id, 1, &o, 1);
        ctr_obj_unref(o);
        return 0;
    }
    case SRV_IS_SERVICE_REGISTERED: {
        ctr_ipc_req_free(&r);
        char name[9];
        name_of(cmd[1], cmd[2], cmd[3], name);
        if (!ctr_service_find(name))
            return missing(c, name, "IsServiceRegistered");
        cmd[1] = CTR_OK;
        cmd[2] = 1;
        ctr_ipc_reply(cmd, id, 2, NULL, 0);
        return 0;
    }
    default:
        ctr_ipc_req_free(&r);
        return ctr_ipc_unknown(c, s, cmd[0]);
    }
}

/// coverage:end
const ctr_service ctr_srv_port = { "srv:", srv_handle, srv_command };
