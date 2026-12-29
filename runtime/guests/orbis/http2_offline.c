/** @file http2_offline.c
 * @brief Network-free local SSL and HTTP2 context lifetime.
 * Native profile: obSCEne de5efc406319ade18df00654025494804405a7fb,
 * report-20261013-172400.log lines 13828-13843, layout.c lines 6192-6367.
 */
#include "orbis_int.h"
#include "hle_handlers.h"

#include <stdlib.h>

enum {
    SSL_CONTEXT_ID = 2,
    HTTP2_FIRST_CONTEXT = 0x30000001,
    HTTP2_LAST_CONTEXT = 0x3fffffff,
    OFFLINE_POOL_BYTES = 0x40000,
    HTTP2_SLOTS = 8,
};

typedef struct local_context {
    uint32_t id;
    void *pool;
} local_context;

static pthread_mutex_t g_offline_lock = PTHREAD_MUTEX_INITIALIZER;
static void *g_ssl_pool;
static local_context g_http2[HTTP2_SLOTS];
static uint32_t g_http2_next = HTTP2_FIRST_CONTEXT;

#include "np_webapi.inc"

void rl_orbis_offline_web_reset(void)
{
    pthread_mutex_lock(&g_offline_lock);
    for (unsigned i = 0; i < HTTP2_SLOTS; i++) {
        free(g_http2[i].pool);
        g_http2[i] = (local_context){0};
    }
    webapi_reset_locked();
    free(g_ssl_pool);
    g_ssl_pool = NULL;
    g_http2_next = HTTP2_FIRST_CONTEXT;
    pthread_mutex_unlock(&g_offline_lock);
    rl_orbis_net_pool_reset();
}

static _Noreturn void web_stop(rl_orbis_call *k, const char *api, const char *why)
{
    rl_orbis_stop_import_args(k->a, "orbis-offline-web", api, why);
}

uint64_t h_sceSslInit(rl_orbis_call *k)
{
    const char *api = "sceSslInit";
    if (k->a[0] != OFFLINE_POOL_BYTES)
        web_stop(k, api, "pool size is outside the measured offline profile");
    pthread_mutex_lock(&g_offline_lock);
    bool repeated = g_ssl_pool != NULL;
    if (!repeated)
        g_ssl_pool = malloc(OFFLINE_POOL_BYTES);
    bool initialized = g_ssl_pool != NULL;
    pthread_mutex_unlock(&g_offline_lock);
    if (repeated)
        web_stop(k, api, "second SSL initialization is not verified");
    if (!initialized)
        web_stop(k, api, "could not allocate the local context pool");
    return SSL_CONTEXT_ID;
}

uint64_t h_sceSslTerm(rl_orbis_call *k)
{
    pthread_mutex_lock(&g_offline_lock);
    if ((uint32_t)k->a[0] != SSL_CONTEXT_ID || !g_ssl_pool) {
        pthread_mutex_unlock(&g_offline_lock);
        return UINT32_C(0x8095f006);
    }
    for (unsigned i = 0; i < HTTP2_SLOTS; i++) {
        if (g_http2[i].pool || webapi[i].id) {
            pthread_mutex_unlock(&g_offline_lock);
            web_stop(k, "sceSslTerm", "teardown with a live web context is unverified");
        }
    }
    free(g_ssl_pool);
    g_ssl_pool = NULL;
    pthread_mutex_unlock(&g_offline_lock);
    return 0;
}

uint64_t h_sceHttp2Init(rl_orbis_call *k)
{
    const char *api = "sceHttp2Init";
    if (((uint32_t)k->a[0] && !rl_orbis_net_pool_live((uint32_t)k->a[0])) || (uint32_t)k->a[1] != SSL_CONTEXT_ID ||
        k->a[2] != OFFLINE_POOL_BYTES || (uint32_t)k->a[3] != 1)
        web_stop(k, api, "inputs are outside the measured offline profile");
    uint32_t id = 0;
    pthread_mutex_lock(&g_offline_lock);
    if (g_ssl_pool && g_http2_next <= HTTP2_LAST_CONTEXT) {
        for (unsigned i = 0; i < HTTP2_SLOTS; i++) {
            if (g_http2[i].pool)
                continue;
            void *pool = malloc(OFFLINE_POOL_BYTES);
            if (pool) {
                id = g_http2_next++;
                g_http2[i] = (local_context){ .id = id, .pool = pool };
            }
            break;
        }
    }
    pthread_mutex_unlock(&g_offline_lock);
    if (!id)
        web_stop(k, api, "no live SSL context or local HTTP2 pool available");
    return id;
}

uint64_t h_sceHttp2Term(rl_orbis_call *k)
{
    const uint32_t id = (uint32_t)k->a[0];
    void *pool = NULL;
    pthread_mutex_lock(&g_offline_lock);
    const bool issued = id >= HTTP2_FIRST_CONTEXT && id < g_http2_next;
    for (unsigned i = 0; i < HTTP2_SLOTS && issued; i++) {
        if (g_http2[i].id != id)
            continue;
        pool = g_http2[i].pool;
        g_http2[i] = (local_context){0};
        break;
    }
    pthread_mutex_unlock(&g_offline_lock);
    if (pool) {
        free(pool);
        return 0;
    }
    if (issued)
        return UINT32_C(0x817b1100);
    web_stop(k, "sceHttp2Term", "HTTP2 handle was never issued in this process");
}
