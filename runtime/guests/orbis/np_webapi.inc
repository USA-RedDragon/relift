#include "user_service.h"

static struct webapi_context {
    uint32_t id, http, user, push, filter, callback;
    uint64_t bytes, request;
    bool aborted;
} webapi[HTTP2_SLOTS];
static uint32_t web_next, web_object;
static bool web_push_refusal_warned, web_send_refusal_warned;

static void webapi_reset_locked(void)
{
    memset(webapi, 0, sizeof webapi);
    web_next = web_object = 0;
    web_push_refusal_warned = web_send_refusal_warned = false;
}

static _Noreturn void webapi_stop(const char *name)
{
    pthread_mutex_unlock(&g_offline_lock);
    rl_orbis_stop("orbis-offline-web", "%s: unsupported offline WebApi2 state or arguments", name);
}

static uint64_t webapi_result(uint32_t result)
{
    pthread_mutex_unlock(&g_offline_lock);
    return result;
}

uint64_t h_sceNpWebApi2Initialize(rl_orbis_call *k)
{
    const char *name = "sceNpWebApi2Initialize";
    uint32_t http = (uint32_t)k->a[0];
    pthread_mutex_lock(&g_offline_lock);
    bool live = false;
    struct webapi_context *slot = NULL;
    for (unsigned i = 0; i < HTTP2_SLOTS; ++i) {
        if (g_http2[i].pool && g_http2[i].id == http)
            live = true;
        if (!webapi[i].id)
            slot = &webapi[i];
    }
    if (!live || !slot || !k->a[1] || k->a[1] > INT32_MAX || web_next == 0x7fff)
        webapi_stop(name);
    *slot = (struct webapi_context){ .id = ++web_next, .http = http, .bytes = k->a[1] };
    return webapi_result(slot->id);
}

static struct webapi_context *webapi_find(uint32_t id, bool user)
{
    pthread_mutex_lock(&g_offline_lock);
    for (unsigned i = 0; i < HTTP2_SLOTS; ++i)
        if (id && (user ? webapi[i].user : webapi[i].id) == id)
            return &webapi[i];
    return NULL;
}

static uint32_t webapi_id(const char *name)
{
    if (web_object == INT32_MAX)
        webapi_stop(name);
    return ++web_object;
}

uint64_t h_sceNpWebApi2Terminate(rl_orbis_call *k)
{
    struct webapi_context *slot = webapi_find((uint32_t)k->a[0], false);
    if ((int32_t)k->a[0] <= 0)
        webapi_stop("sceNpWebApi2Terminate");
    if (!slot)
        return webapi_result(UINT32_C(0x80553404));
    *slot = (struct webapi_context){0};
    return webapi_result(0);
}

uint64_t h_sceNpWebApi2CreateUserContext(rl_orbis_call *k)
{
    const char *name = "sceNpWebApi2CreateUserContext";
    struct webapi_context *slot = webapi_find((uint32_t)k->a[0], false);
    if (!slot || slot->user || (uint32_t)k->a[1] != RL_ORBIS_LOCAL_USER_ID || !rl_orbis_user_service_initialized())
        webapi_stop(name);
    slot->user = webapi_id(name);
    return webapi_result(slot->user);
}

uint64_t h_sceNpWebApi2DeleteUserContext(rl_orbis_call *k)
{
    struct webapi_context *slot = webapi_find((uint32_t)k->a[0], true);
    if (!slot || slot->callback || slot->request)
        webapi_stop("sceNpWebApi2DeleteUserContext");
    slot->user = 0;
    return webapi_result(0);
}

uint64_t h_sceNpWebApi2PushEventCreateHandle(rl_orbis_call *k)
{
    const char *name = "sceNpWebApi2PushEventCreateHandle";
    struct webapi_context *slot = webapi_find((uint32_t)k->a[0], false);
    if (!slot)
        return webapi_result(UINT32_C(0x80553404));
    if (slot->push)
        webapi_stop(name);
    slot->push = webapi_id(name);
    return webapi_result(slot->push);
}

uint64_t h_sceNpWebApi2PushEventDeleteHandle(rl_orbis_call *k)
{
    struct webapi_context *slot = webapi_find((uint32_t)k->a[0], false);
    if (!slot || !slot->push || slot->push != (uint32_t)k->a[1] || slot->filter)
        webapi_stop("sceNpWebApi2PushEventDeleteHandle");
    slot->push = 0;
    return webapi_result(0);
}

uint64_t h_sceNpWebApi2PushEventCreateFilter(rl_orbis_call *k)
{
    const char *name = "sceNpWebApi2PushEventCreateFilter";
    struct webapi_context *slot = webapi_find((uint32_t)k->a[0], false);
    if (!slot || !slot->push || slot->push != (uint32_t)k->a[1] || slot->filter || !k->a[2] ||
        !rl_orbis_guest_accessible(k->a[2], 1, RL_VM_R) || (uint32_t)k->a[3] || k->a[4] || k->a[5])
        webapi_stop(name);
    slot->filter = webapi_id(name);
    return webapi_result(slot->filter);
}

uint64_t h_sceNpWebApi2PushEventDeleteFilter(rl_orbis_call *k)
{
    struct webapi_context *slot = webapi_find((uint32_t)k->a[0], false);
    if (!slot || !slot->filter || slot->filter != (uint32_t)k->a[1] || slot->callback)
        webapi_stop("sceNpWebApi2PushEventDeleteFilter");
    slot->filter = 0;
    return webapi_result(0);
}

uint64_t h_sceNpWebApi2PushEventRegisterCallback(rl_orbis_call *k)
{
    const char *name = "sceNpWebApi2PushEventRegisterCallback";
    struct webapi_context *slot = webapi_find((uint32_t)k->a[0], true);
    if (!slot || !slot->filter || slot->filter != (uint32_t)k->a[1] || slot->callback || !k->a[2] ||
        !rl_orbis_guest_accessible(k->a[2], 1, RL_VM_X))
        webapi_stop(name);
    slot->callback = webapi_id(name);
    return webapi_result(slot->callback);
}

uint64_t h_sceNpWebApi2PushEventUnregisterCallback(rl_orbis_call *k)
{
    struct webapi_context *slot = webapi_find((uint32_t)k->a[0], true);
    if (!slot || !slot->callback || slot->callback != (uint32_t)k->a[1])
        webapi_stop("sceNpWebApi2PushEventUnregisterCallback");
    slot->callback = 0;
    return webapi_result(0);
}

uint64_t h_sceNpWebApi2CreateRequest(rl_orbis_call *k)
{
    const char *name = "sceNpWebApi2CreateRequest";
    struct webapi_context *slot = webapi_find((uint32_t)k->a[0], true);
    if (!slot || slot->request || k->a[4] || !k->a[5] || !rl_orbis_guest_accessible(k->a[5], 8, RL_VM_W))
        webapi_stop(name);
    for (unsigned i = 1; i <= 3; ++i)
        if (!k->a[i] || !rl_orbis_guest_accessible(k->a[i], 1, RL_VM_R))
            webapi_stop(name);
    uint64_t id = (uint64_t)slot->user << 32 | webapi_id(name);
    uint64_t out = RL_HOST_BE ? __builtin_bswap64(id) : id;
    if (!rl_orbis_write(k->a[5], &out, sizeof out))
        webapi_stop(name);
    slot->request = id;
    slot->aborted = false;
    return webapi_result(0);
}

static struct webapi_context *webapi_request(uint64_t id, const char *name)
{
    struct webapi_context *slot = webapi_find((uint32_t)(id >> 32), true);
    if (!slot || slot->request != id)
        webapi_stop(name);
    return slot;
}

uint64_t h_sceNpWebApi2AbortRequest(rl_orbis_call *k)
{
    webapi_request(k->a[0], "sceNpWebApi2AbortRequest")->aborted = true;
    return webapi_result(0);
}

uint64_t h_sceNpWebApi2DeleteRequest(rl_orbis_call *k)
{
    webapi_request(k->a[0], "sceNpWebApi2DeleteRequest")->request = 0;
    return webapi_result(0);
}

uint64_t h_sceNpWebApi2PushEventCreatePushContext(rl_orbis_call *k)
{
    const char *api = "sceNpWebApi2PushEventCreatePushContext";
    struct webapi_context *slot = webapi_find((uint32_t)k->a[0], true);
    if (!slot || !k->a[1] || !rl_orbis_local_control(api))
        webapi_stop(api);
    bool warn = !web_push_refusal_warned;
    web_push_refusal_warned = true;
    pthread_mutex_unlock(&g_offline_lock);
    if (warn)
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: assuming offline refusal without a push context", api);
    return UINT32_C(0x80553406);
}

uint64_t h_sceNpWebApi2SendRequest(rl_orbis_call *k)
{
    const char *api = "sceNpWebApi2SendRequest";
    struct webapi_context *slot = webapi_request(k->a[0], api);
    if (slot->aborted || !rl_orbis_local_control(api))
        webapi_stop(api);
    bool warn = !web_send_refusal_warned;
    web_send_refusal_warned = true;
    pthread_mutex_unlock(&g_offline_lock);
    if (warn)
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: assuming signed-out refusal without reading or sending data", api);
    return UINT32_C(0x80553407);
}
