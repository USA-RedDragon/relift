/**
 * @file srv.c
 * @brief The srv: port (3dbrew, Services API): a program registers itself,
 * asks for the notification semaphore and gets a session to each service
 * by name. The services are the runtime's (ctr_p.services); a name the
 * program may ask for but that the runtime does not implement stops the
 * program with a report naming it, and a name outside the program's
 * service access list gets the console's error.
 */
#include "services.h"

#include <string.h>

enum {
    SRV_REGISTER_CLIENT = 0x1,
    SRV_ENABLE_NOTIFICATION = 0x2,
    SRV_REGISTER_SERVICE = 0x3,
    SRV_UNREGISTER_SERVICE = 0x4,
    SRV_GET_SERVICE_HANDLE = 0x5,
    SRV_REGISTER_PORT = 0x6,
    SRV_UNREGISTER_PORT = 0x7,
    SRV_GET_PORT = 0x8,
    SRV_SUBSCRIBE = 0x9,
    SRV_UNSUBSCRIBE = 0xA,
    SRV_RECEIVE_NOTIFICATION = 0xB,
    SRV_PUBLISH_TO_SUBSCRIBER = 0xC,
    SRV_PUBLISH_AND_GET_SUBSCRIBER = 0xD,
    SRV_IS_SERVICE_REGISTERED = 0xE,
    SRV_ONLY_IF_NOT_PENDING = 1,
    SRV_IGNORE_FULL_QUEUE = 2,
};

#define SRV_NOTIFICATION_NOT_FOUND 0xD8806404u
#define SRV_NOTIFICATION_ALREADY_SUBSCRIBED 0xD9006403u
#define SRV_NOTIFICATION_SUBSCRIPTIONS_FULL 0xD9006405u
#define SRV_NOTIFICATION_QUEUE_FULL 0xD8606408u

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
    if (!strcmp(name, ctr_srv_mvd_std.name))
        return ctr_p.profile->model == RL_3DS_MODEL_NEW ? &ctr_srv_mvd_std : NULL;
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

static int notification_reply(uint32_t *cmd, uint32_t normal, uint32_t result)
{
    cmd[1] = result;
    ctr_ipc_reply(cmd, ctr_ipc_id(cmd[0]), normal, NULL, 0);
    return 0;
}

static uint32_t registry_name(const uint32_t *cmd, char name[9])
{
    uint32_t n = cmd[3];
    if (!n || n > 8)
        return 0xD9006405u;
    name_of(cmd[1], cmd[2], n, name);
    return memchr(name, 0, n) ? 0xD9006407u : CTR_OK;
}

static ctr_srv_port_entry *registry_find(const char *name, bool named)
{
    for (uint32_t i = 0; i < ctr_p.srv_port_count; ++i) {
        ctr_srv_port_entry *e = &ctr_p.srv_ports[i];
        if (e->named == named && strcmp(e->name, name) == 0)
            return e;
    }
    return NULL;
}

void ctr_srv_ports_wake(void)
{
    if (ctr_p.exiting)
        return;
    for (ctr_thread *t = ctr_p.threads; t; t = t->next)
        if (t->srv_port_waiting)
            ctr_wake(t, CTR_OK, 0);
}

void ctr_srv_ports_close(void)
{
    while (ctr_p.srv_port_count)
        ctr_obj_unref(&ctr_p.srv_ports[--ctr_p.srv_port_count].client->o);
}

static void registry_wait(ctr_thread *t)
{
    t->srv_port_waiting = true;
    t->wn = 0;
    t->wdone = false;
    t->warb = NULL;
    ctr_block(t, 0);
    t->srv_port_waiting = false;
}

static int registry_handle_reply(uint32_t *cmd, uint32_t result, uint32_t descriptor, uint32_t handle)
{
    cmd[0] = ctr_ipc_header(ctr_ipc_id(cmd[0]), 1, 2);
    cmd[1] = result;
    cmd[2] = descriptor;
    cmd[3] = handle;
    return 0;
}

static int registry_register(ctr_thread *t, uint32_t *cmd, ctr_obj *given, bool named)
{
    char name[9] = {0};
    uint32_t sh = 0, ch = 0, result = registry_name(cmd, name);
    if (result == CTR_OK && (registry_find(name, named) || (!named && ctr_service_find(name))))
        result = 0xD9001BFCu;
    if (result == CTR_OK && ctr_p.srv_port_count + ctr_p.service_count >= 0xA0u)
        result = 0xD86067F3u;
    if (result == CTR_OK && named && (!given || given->kind != CTR_K_PORT_CLIENT))
        result = CTR_INVALID_HANDLE;
    if (result == CTR_OK && !named) {
        const char unnamed[9] = {0};
        if (ctr_guest_port_create(unnamed, cmd[4], &sh, &ch) != CTR_OK)
            result = 0xD9001BFCu;
        else
            given = ctr_handle_get(t, ch);
    }
    if (result == CTR_OK) {
        ctr_obj_ref(given);
        ctr_srv_port_entry *entry = &ctr_p.srv_ports[ctr_p.srv_port_count++];
        *entry = (ctr_srv_port_entry){ .client = (ctr_guest_port *)given, .named = named };
        memcpy(entry->name, name, sizeof name);
        ctr_srv_ports_wake();
    }
    if (ch)
        ctr_handle_close(ch);
    return named ? notification_reply(cmd, 1, result) : registry_handle_reply(cmd, result, 0x10u, sh);
}

static int registry_unregister(uint32_t *cmd, bool named)
{
    char name[9];
    uint32_t result = registry_name(cmd, name);
    if (result == CTR_OK) {
        ctr_srv_port_entry *e = registry_find(name, named);
        if (e) {
            ctr_obj_unref(&e->client->o);
            *e = ctr_p.srv_ports[--ctr_p.srv_port_count];
            ctr_srv_ports_wake();
        } else {
            result = !named && ctr_service_find(name) ? CTR_SRV_NOT_REGISTERED : 0xD8801BFAu;
        }
    }
    return notification_reply(cmd, 1, result);
}

static int registry_get_port(ctr_thread *t, uint32_t *cmd)
{
    char name[9];
    uint32_t handle = 0, result = registry_name(cmd, name);
    bool wait = (uint8_t)cmd[4] != 0;
    if (result == CTR_OK && !allowed(name))
        result = CTR_SRV_NOT_REGISTERED;
    if (result == CTR_OK) {
        ctr_srv_port_entry *entry = registry_find(name, true);
        while (!entry && wait) {
            registry_wait(t);
            entry = registry_find(name, true);
        }
        if (!entry)
            result = 0xD8801BFAu;
        else if (!wait)
            result = ctr_handle_add(&entry->client->o, &handle);
    }
    return registry_handle_reply(cmd, result, 0, handle);
}

static int registry_connect(ctr_thread *t, uint32_t *cmd, const char *name, ctr_srv_port_entry *port)
{
    uint32_t handle = 0, result;
    bool wait = !(cmd[4] & 1u);
    for (;;) {
        if (port) {
            result = ctr_guest_port_connect(port->client, &handle);
            if (!wait || result != 0xD0401834u)
                break;
        }
        registry_wait(t);
        port = registry_find(name, false);
    }
    return registry_handle_reply(cmd, result, 0x10u, handle);
}

static int enable_notification(ctr_session *s, uint32_t *cmd)
{
    ctr_srv_notifications *n = &ctr_p.notifications;
    uint32_t handle = 0, result = SRV_NOTIFICATION_NOT_FOUND;
    if (s->state == &ctr_p) {
        result = CTR_OUT_OF_MEMORY;
        ctr_semaphore *sem = n->semaphore;
        if (sem) {
            result = ctr_handle_add(&sem->o, &handle);
        } else if ((sem = ctr_obj_new(CTR_K_SEMAPHORE, sizeof *sem))) {
            sem->max = sizeof n->pending / sizeof n->pending[0];
            result = ctr_handle_add(&sem->o, &handle);
            if (result == CTR_OK)
                n->semaphore = sem;
            else
                ctr_obj_unref(&sem->o);
        }
    }
    cmd[0] = ctr_ipc_header(SRV_ENABLE_NOTIFICATION, 1, 2);
    cmd[1] = result;
    cmd[2] = 0;
    cmd[3] = handle;
    return 0;
}

static unsigned subscription_index(const ctr_srv_notifications *n, uint32_t id)
{
    for (unsigned i = 0; i < n->subscriptions; i++)
        if (n->subscribed[i] == id)
            return i;
    return n->subscriptions;
}

static int subscribe(ctr_session *s, uint32_t *cmd, bool add)
{
    ctr_srv_notifications *n = &ctr_p.notifications;
    if (!n->semaphore || s->state != &ctr_p)
        return notification_reply(cmd, 1, SRV_NOTIFICATION_NOT_FOUND);
    unsigned i = subscription_index(n, cmd[1]);
    if (add) {
        if (i != n->subscriptions)
            return notification_reply(cmd, 1, SRV_NOTIFICATION_ALREADY_SUBSCRIBED);
        if (i == sizeof n->subscribed / sizeof n->subscribed[0])
            return notification_reply(cmd, 1, SRV_NOTIFICATION_SUBSCRIPTIONS_FULL);
        n->subscribed[n->subscriptions++] = cmd[1];
    } else {
        if (i == n->subscriptions)
            return notification_reply(cmd, 1, SRV_NOTIFICATION_NOT_FOUND);
        n->subscribed[i] = n->subscribed[--n->subscriptions];
    }
    return notification_reply(cmd, 1, CTR_OK);
}

static unsigned notification_slot(const ctr_srv_notifications *n, unsigned offset)
{
    return (n->head + offset) % (sizeof n->pending / sizeof n->pending[0]);
}

static int receive_notification(ctr_session *s, uint32_t *cmd)
{
    ctr_srv_notifications *n = &ctr_p.notifications;
    cmd[2] = 0;
    if (!n->count || s->state != &ctr_p)
        return notification_reply(cmd, 2, SRV_NOTIFICATION_NOT_FOUND);
    cmd[2] = n->pending[n->head];
    n->head = notification_slot(n, 1);
    n->count--;
    return notification_reply(cmd, 2, CTR_OK);
}

static int publish_notification(rl_ctx *c, ctr_session *s, uint32_t *cmd, bool list)
{
    ctr_srv_notifications *n = &ctr_p.notifications;
    uint32_t id = cmd[1], flags = list ? 0 : cmd[2];
    uint32_t result = CTR_OK;
    bool delivered = false;
    if (n->semaphore && subscription_index(n, id) != n->subscriptions) {
        if (flags & SRV_ONLY_IF_NOT_PENDING)
            for (unsigned i = 0; i < n->count; i++)
                if (n->pending[notification_slot(n, i)] == id)
                    return notification_reply(cmd, 1, CTR_OK);
        if (n->count == sizeof n->pending / sizeof n->pending[0]) {
            if (!(flags & SRV_IGNORE_FULL_QUEUE))
                result = SRV_NOTIFICATION_QUEUE_FULL;
        } else {
            if (n->semaphore->count >= n->semaphore->max)
                return ctr_ipc_unknown(c, s, cmd[0]);
            n->pending[notification_slot(n, n->count++)] = id;
            n->semaphore->count++;
            ctr_obj_signaled(&n->semaphore->o);
            delivered = true;
        }
    }
    if (list) {
        memset(cmd + 2, 0, 61 * sizeof cmd[0]);
        if (delivered) {
            cmd[2] = 1;
            cmd[3] = ctr_p.pid;
        }
    }
    return notification_reply(cmd, list ? 62 : 1, result);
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
    case SRV_REGISTER_CLIENT: {
        ctr_ipc_req_free(&r);
        bool registered = r.has_pid && cmd[0] == 0x00010002u && cmd[1] == 0x20u;
        if (registered)
            s->state = &ctr_p;
        return notification_reply(cmd, 1, registered ? CTR_OK : CTR_WRONG_ARG);
    }
    case SRV_ENABLE_NOTIFICATION:
        ctr_ipc_req_free(&r);
        return cmd[0] == 0x00020000u ? enable_notification(s, cmd) : ctr_ipc_unknown(c, s, cmd[0]);
    case SRV_SUBSCRIBE:
        ctr_ipc_req_free(&r);
        return cmd[0] == 0x00090040u ? subscribe(s, cmd, true) : ctr_ipc_unknown(c, s, cmd[0]);
    case SRV_UNSUBSCRIBE:
        ctr_ipc_req_free(&r);
        return cmd[0] == 0x000A0040u ? subscribe(s, cmd, false) : ctr_ipc_unknown(c, s, cmd[0]);
    case SRV_RECEIVE_NOTIFICATION:
        ctr_ipc_req_free(&r);
        return cmd[0] == 0x000B0000u ? receive_notification(s, cmd) : ctr_ipc_unknown(c, s, cmd[0]);
    case SRV_PUBLISH_TO_SUBSCRIBER:
        ctr_ipc_req_free(&r);
        return cmd[0] == 0x000C0080u ? publish_notification(c, s, cmd, false) : ctr_ipc_unknown(c, s, cmd[0]);
    case SRV_PUBLISH_AND_GET_SUBSCRIBER:
        ctr_ipc_req_free(&r);
        return cmd[0] == 0x000D0040u ? publish_notification(c, s, cmd, true) : ctr_ipc_unknown(c, s, cmd[0]);
    case SRV_REGISTER_SERVICE:
        ctr_ipc_req_free(&r);
        return cmd[0] == 0x00030100u ? registry_register(t, cmd, NULL, false) : ctr_ipc_unknown(c, s, cmd[0]);
    case SRV_UNREGISTER_SERVICE:
        ctr_ipc_req_free(&r);
        return cmd[0] == 0x000400C0u ? registry_unregister(cmd, false) : ctr_ipc_unknown(c, s, cmd[0]);
    case SRV_REGISTER_PORT: {
        int result = cmd[0] == 0x000600C2u && cmd[4] == 0
                         ? registry_register(t, cmd, r.handle_count ? r.handles[0] : NULL, true)
                         : ctr_ipc_unknown(c, s, cmd[0]);
        ctr_ipc_req_free(&r);
        return result;
    }
    case SRV_UNREGISTER_PORT:
        ctr_ipc_req_free(&r);
        return cmd[0] == 0x000700C0u ? registry_unregister(cmd, true) : ctr_ipc_unknown(c, s, cmd[0]);
    case SRV_GET_PORT:
        ctr_ipc_req_free(&r);
        return cmd[0] == 0x00080100u ? registry_get_port(t, cmd) : ctr_ipc_unknown(c, s, cmd[0]);
    case SRV_GET_SERVICE_HANDLE: {
        ctr_ipc_req_free(&r);
        char name[9];
        name_of(cmd[1], cmd[2], cmd[3], name);
        if (!allowed(name)) {
            cmd[1] = CTR_SRV_NOT_REGISTERED;
            ctr_ipc_reply(cmd, id, 1, NULL, 0);
            return 0;
        }
        ctr_srv_port_entry *port = registry_find(name, false);
        if (port)
            return registry_connect(t, cmd, name, port);
        const ctr_service *svc = ctr_service_find(name);
        if (!svc)
            return missing(c, name, "GetServiceHandle");
        if (svc == &ctr_srv_mvd_std)
            return ctr_mvd_open(t, cmd);
        ctr_session *ss = ctr_session_new(svc);
        if (!ss) {
            cmd[1] = CTR_OUT_OF_MEMORY;
            ctr_ipc_reply(cmd, id, 1, NULL, 0);
            return 0;
        }
        if ((svc == &ctr_srv_mic && !ctr_mic_attach(ss)) ||
            ((svc == &ctr_srv_iru || svc == &ctr_srv_irrst || svc == &ctr_srv_iruser) && !ctr_ir_attach(ss))) {
            ctr_obj_unref(&ss->o);
            cmd[1] = CTR_LIMIT;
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
