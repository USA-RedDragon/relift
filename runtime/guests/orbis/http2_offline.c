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
    LOCAL_POOL_LIMIT = 8 * 1024 * 1024,
    LOCAL_REQUEST_LIMIT = 32,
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

static bool uri_overlap(uint64_t a, size_t na, uint64_t b, size_t nb)
{
    return a <= b ? b - a < na : a - b < nb;
}

uint64_t h_sceHttpUriEscape(rl_orbis_call *k)
{
    const uint64_t out = k->a[0], size = k->a[1], src = k->a[3];
    const char *name = "sceHttpUriEscape";
    if (!out && !size)
        rl_orbis_stop("orbis-offline-web", "%s: both outputs missing", name);
    if (!src)
        return UINT32_C(0x804311fe);
    static const char hex[] = "0123456789ABCDEF";
    char encoded[4096 * 3];
    size_t n = 0, len = 0;
    for (;;) {
        uint8_t c;
        if (len == 4096 || src > UINT64_MAX - len || !rl_orbis_guest_accessible(src + len, 1, RL_VM_R) ||
            !rl_orbis_read(src + len, &c, 1))
            rl_orbis_stop("orbis-offline-web", "%s: unverified input span", name);
        ++len;
        if (!c)
            break;
        if (c == '~' || c == '*')
            rl_orbis_stop("orbis-offline-web", "%s: SDK-dependent escaping", name);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.') {
            encoded[n++] = (char)c;
        } else {
            encoded[n++] = '%';
            encoded[n++] = hex[c >> 4];
            encoded[n++] = hex[c & 15];
        }
    }
    encoded[n++] = 0;
    if ((out && (k->a[2] < n || !rl_orbis_guest_accessible(out, n, RL_VM_W) || uri_overlap(out, n, src, len))) ||
        (size && (!rl_orbis_guest_accessible(size, 8, RL_VM_W) || uri_overlap(size, 8, src, len) ||
                  (out && uri_overlap(size, 8, out, n)))))
        rl_orbis_stop("orbis-offline-web", "%s: short, overlapping or inaccessible output", name);
    uint64_t required = RL_HOST_BE ? __builtin_bswap64((uint64_t)n) : (uint64_t)n;
    if ((out && !rl_orbis_write(out, encoded, n)) || (size && !rl_orbis_write(size, &required, 8)))
        rl_orbis_stop("orbis-offline-web", "%s: output unavailable", name);
    return 0;
}

static size_t local_web_size(rl_orbis_call *k, const char *api, uint64_t size)
{
    if (size == OFFLINE_POOL_BYTES)
        return OFFLINE_POOL_BYTES;
    if (!size || size > LOCAL_POOL_LIMIT || !rl_orbis_local_control(api))
        web_stop(k, api, "pool size is outside the measured offline profile");
    return (size_t)size;
}

uint64_t h_sceSslInit(rl_orbis_call *k)
{
    const char *api = "sceSslInit";
    const size_t size = local_web_size(k, api, k->a[0]);
    pthread_mutex_lock(&g_offline_lock);
    bool repeated = g_ssl_pool != NULL;
    if (!repeated)
        g_ssl_pool = malloc(size);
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
    const uint32_t requests = (uint32_t)k->a[3];
    if (((uint32_t)k->a[0] && !rl_orbis_net_pool_live((uint32_t)k->a[0])) || (uint32_t)k->a[1] != SSL_CONTEXT_ID ||
        !requests || requests > LOCAL_REQUEST_LIMIT || (requests != 1 && !rl_orbis_local_control(api)))
        web_stop(k, api, "inputs are outside the measured offline profile");
    const size_t size = local_web_size(k, api, k->a[2]);
    uint32_t id = 0;
    pthread_mutex_lock(&g_offline_lock);
    if (g_ssl_pool && g_http2_next <= HTTP2_LAST_CONTEXT) {
        for (unsigned i = 0; i < HTTP2_SLOTS; i++) {
            if (g_http2[i].pool)
                continue;
            void *pool = malloc(size);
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
