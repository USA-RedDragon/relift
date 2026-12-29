#include "orbis_int.h"
#include "hle_handlers.h"

/** @brief PS5 complete Initializer constructor writes one zero byte.
 * obSCEne (MIT OR Apache-2.0), de5efc406319ade18df00654025494804405a7fb,
 * platform.h:1680-1682, layout.c:3382-3400 and report-20261013-172400.log:13418-13421.
 * The native signature is void; no guest return value is required.
 */
uint64_t h__ZN3sce4Json11InitializerC1Ev(rl_orbis_call *k)
{
    const uint8_t state = 0;
    if (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], sizeof state, RL_VM_W) ||
        !rl_orbis_write(k->a[0], &state, sizeof state))
        rl_orbis_stop_import_args(k->a, "orbis-json2", "_ZN3sce4Json11InitializerC1Ev", "unwritable initializer object");
    return 0;
}

static _Noreturn void json_stop(const char *name)
{
    rl_orbis_stop("orbis-json2", "%s: unsupported guest object or state", name);
}

static bool json_span(uint64_t address, size_t size, uint32_t access)
{
    return address && address <= UINT64_MAX - size && rl_orbis_guest_accessible(address, size, access);
}

uint64_t h__ZN3sce4Json12MemAllocatorC2Ev(rl_orbis_call *k)
{
    if ((k->a[0] & 7) || !json_span(k->a[0], 8, RL_VM_W))
        json_stop("_ZN3sce4Json12MemAllocatorC2Ev");
    return k->a[0];
}

uint64_t h__ZN3sce4Json12MemAllocatorD2Ev(rl_orbis_call *k)
{
    if ((k->a[0] & 7) || !json_span(k->a[0], 8, RL_VM_R))
        json_stop("_ZN3sce4Json12MemAllocatorD2Ev");
    return 0;
}

static pthread_mutex_t json_lock = PTHREAD_MUTEX_INITIALIZER;
static struct json_environment {
    uint64_t owner, allocator, user, file_buffer, allocate, release, notify;
} json_env;

void rl_orbis_json_reset(void)
{
    pthread_mutex_lock(&json_lock);
    json_env = (struct json_environment){0};
    pthread_mutex_unlock(&json_lock);
}

uint64_t h__ZN3sce4Json11Initializer10initializeEPKNS0_13InitParameterE(rl_orbis_call *k)
{
    const char *name = "_ZN3sce4Json11Initializer10initializeEPKNS0_13InitParameterE";
    uint64_t self = k->a[0], p = k->a[1];
    uint8_t flag;
    if (!json_span(self, 1, RL_VM_R | RL_VM_W) || !rl_orbis_read(self, &flag, 1) || flag ||
        (p & 7) || !json_span(p, 24, RL_VM_R))
        json_stop(name);
    uint64_t allocator = rl_orbis_ld64(p);
    if ((allocator & 7) || !json_span(allocator, 8, RL_VM_R))
        json_stop(name);
    uint64_t table = rl_orbis_ld64(allocator);
    if ((table & 7) || !json_span(table, 40, RL_VM_R))
        json_stop(name);
    struct json_environment env = { self, allocator, rl_orbis_ld64(p + 8), rl_orbis_ld64(p + 16),
                                    rl_orbis_ld64(table + 16), rl_orbis_ld64(table + 24), rl_orbis_ld64(table + 32) };
    if (!json_span(env.allocate, 1, RL_VM_X) || !json_span(env.release, 1, RL_VM_X) || !json_span(env.notify, 1, RL_VM_X))
        json_stop(name);
    pthread_mutex_lock(&json_lock);
    flag = 1;
    bool accepted = !json_env.owner && rl_orbis_write(self, &flag, 1);
    if (accepted)
        json_env = env;
    pthread_mutex_unlock(&json_lock);
    if (!accepted)
        json_stop(name);
    return 0;
}

static uint64_t json_end(uint64_t self, bool destroy, const char *name)
{
    uint8_t flag;
    if (!json_span(self, 1, RL_VM_R | RL_VM_W) || !rl_orbis_read(self, &flag, 1))
        json_stop(name);
    if (destroy && !flag)
        return 0;
    pthread_mutex_lock(&json_lock);
    uint8_t zero = 0;
    bool ok = flag == 1 && self == json_env.owner && rl_orbis_write(self, &zero, 1);
    if (ok)
        json_env = (struct json_environment){0};
    pthread_mutex_unlock(&json_lock);
    if (!ok)
        json_stop(name);
    return 0;
}

uint64_t h__ZN3sce4Json11Initializer9terminateEv(rl_orbis_call *k)
{
    return json_end(k->a[0], false, "_ZN3sce4Json11Initializer9terminateEv");
}

uint64_t h__ZN3sce4Json11InitializerD1Ev(rl_orbis_call *k)
{
    return json_end(k->a[0], true, "_ZN3sce4Json11InitializerD1Ev");
}

static uint32_t json_type(uint64_t self, const char *name)
{
    if ((self & 7) || !json_span(self, 32, RL_VM_R))
        json_stop(name);
    uint32_t type = (uint32_t)(rl_orbis_ld64(self + 24) >> 32);
    if (type > 7)
        json_stop(name);
    return type;
}

static uint64_t json_scalar(uint64_t self, uint32_t type, uint64_t bits, const char *name)
{
    uint8_t data[32];
    if ((self & 7) || !json_span(self, sizeof data, RL_VM_R | RL_VM_W) || !rl_orbis_read(self, data, sizeof data))
        json_stop(name);
    memset(data, 0, 16);
    if (type == 1)
        data[16] = (uint8_t)(bits & 1);
    else if (type)
        rl_st64(data, 16, bits);
    rl_st32(data, 28, type);
    if (!rl_orbis_write(self, data, sizeof data))
        json_stop(name);
    return self;
}

uint64_t h__ZN3sce4Json5ValueC1Ev(rl_orbis_call *k)
{
    return json_scalar(k->a[0], 0, 0, "_ZN3sce4Json5ValueC1Ev");
}

uint64_t h__ZN3sce4Json5ValueC1Eb(rl_orbis_call *k)
{
    return json_scalar(k->a[0], 1, k->a[1], "_ZN3sce4Json5ValueC1Eb");
}

uint64_t h__ZN3sce4Json5ValueC1El(rl_orbis_call *k)
{
    return json_scalar(k->a[0], 2, k->a[1], "_ZN3sce4Json5ValueC1El");
}

uint64_t h__ZN3sce4Json5ValueC1Ed(rl_orbis_call *k)
{
    const char *name = "_ZN3sce4Json5ValueC1Ed";
    if (!k->c)
        json_stop(name);
    return json_scalar(k->a[0], 4, (uint64_t)k->c->xmm[0], name);
}

static uint32_t json_plain(uint64_t self, const char *name)
{
    uint32_t type = json_type(self, name);
    if (type > 4 || rl_orbis_ld64(self) || rl_orbis_ld64(self + 8))
        json_stop(name);
    return type;
}

uint64_t h__ZN3sce4Json5Value3setENS0_9ValueTypeE(rl_orbis_call *k)
{
    const char *name = "_ZN3sce4Json5Value3setENS0_9ValueTypeE";
    if (!rl_orbis_local_control(name))
        rl_orbis_stop_import_args(k->a, "orbis-json2", name, "requires RELIFT_ORBIS_ASSUME with the exact import name");
    const uint32_t type = (uint32_t)k->a[1];
    if (!k->c || type > 4 || json_plain(k->a[0], name) != 0)
        json_stop(name);
    json_scalar(k->a[0], type, 0, name);
    return k->c->r[RL_X64_RAX];
}

uint64_t h__ZN3sce4Json5ValueD1Ev(rl_orbis_call *k)
{
    const char *name = "_ZN3sce4Json5ValueD1Ev";
    json_plain(k->a[0], name);
    return json_scalar(k->a[0], 0, 0, name);
}

uint64_t h__ZN3sce4Json5ValueaSERKS1_(rl_orbis_call *k)
{
    const char *name = "_ZN3sce4Json5ValueaSERKS1_";
    uint64_t dst = k->a[0], src = k->a[1];
    json_plain(dst, name);
    uint32_t type = json_plain(src, name);
    if (src != dst && dst < src + 32 && src < dst + 32)
        json_stop(name);
    return json_scalar(dst, type, rl_orbis_ld64(src + 16), name);
}

uint64_t h__ZNK3sce4Json5Value7getTypeEv(rl_orbis_call *k)
{
    return json_type(k->a[0], "_ZNK3sce4Json5Value7getTypeEv");
}

static uint64_t json_reference(uint64_t self, uint32_t wanted, const char *name)
{
    uint32_t type = json_type(self, name);
    if (type != wanted && !(wanted == 2 && type == 3))
        json_stop(name);
    return self + 16;
}

uint64_t h__ZNK3sce4Json5Value10getBooleanEv(rl_orbis_call *k)
{
    return json_reference(k->a[0], 1, "_ZNK3sce4Json5Value10getBooleanEv");
}

uint64_t h__ZNK3sce4Json5Value10getIntegerEv(rl_orbis_call *k)
{
    return json_reference(k->a[0], 2, "_ZNK3sce4Json5Value10getIntegerEv");
}

uint64_t h__ZNK3sce4Json5Value7getRealEv(rl_orbis_call *k)
{
    return json_reference(k->a[0], 4, "_ZNK3sce4Json5Value7getRealEv");
}
