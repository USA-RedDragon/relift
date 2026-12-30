#include "orbis_int.h"
#include "hle_handlers.h"
#include <stdatomic.h>

static pthread_mutex_t acm_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t acm_contexts;

void rl_orbis_acm_reset(void)
{
    pthread_mutex_lock(&acm_lock);
    acm_contexts = 0;
    pthread_mutex_unlock(&acm_lock);
}

static const char *context_class(uint32_t id)
{
    pthread_mutex_lock(&acm_lock);
    bool issued = id && id <= acm_contexts;
    pthread_mutex_unlock(&acm_lock);
    return issued ? "issued" : id ? "unknown" : "zero";
}

static const char *number(uint32_t n)
{
    switch (n) {
    case 0: return "zero";
    case 1: return "one";
    case 2: return "two";
    case 3: return "three";
    case 4: return "four";
    case 8: return "eight";
    case 16: return "sixteen";
    case 32: return "thirty-two";
    case 64: return "sixty-four";
    case 128: return "128";
    case 256: return "256";
    case 512: return "512";
    case 1024: return "1024";
    case 2048: return "2048";
    case 4096: return "4096";
    default: return "other";
    }
}

static const char *pointer(uint64_t addr, size_t size, uint32_t perm)
{
    return !addr ? "null" : rl_orbis_guest_accessible(addr, size, perm) ? "mapped" : "unmapped";
}

static void warn_once(atomic_bool *logged, const char *name, const char *scope)
{
    if (!atomic_exchange(logged, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: LOCAL ONLY; %s", name, scope);
}

static void diagnostic_opt_in(const char *name, atomic_bool *logged)
{
    if (!rl_orbis_local_control(name))
        rl_orbis_stop("orbis-acm", "%s: not implemented", name);
    warn_once(logged, name, "argument classification only; no processing");
}

uint64_t h_sceAcmContextCreate(rl_orbis_call *k)
{
    const char *name = "sceAcmContextCreate";
    if (!rl_orbis_local_control(name))
        rl_orbis_stop("orbis-acm", "%s: no verified implementation", name);
    const uint64_t p = k->a[0];
    if (!p || !rl_orbis_guest_accessible(p, 4, RL_VM_W))
        rl_orbis_stop("orbis-acm", "%s: output=%s", name, pointer(p, 4, RL_VM_W));
    pthread_mutex_lock(&acm_lock);
    const uint32_t id = acm_contexts + 1;
    const uint32_t value = RL_HOST_BE ? __builtin_bswap32(id) : id;
    const bool ok = id && rl_orbis_write(p, &value, 4);
    if (ok)
        acm_contexts = id;
    pthread_mutex_unlock(&acm_lock);
    if (!ok)
        rl_orbis_stop("orbis-acm", "%s: identity could not be written (%s)", name, id ? "write" : "limit");
    static atomic_bool logged;
    warn_once(&logged, name, "context identity only; no processing");
    return 0;
}

uint64_t h_sceAcmContextDestroy(rl_orbis_call *k)
{
    const char *name = "sceAcmContextDestroy";
    static atomic_bool logged;
    diagnostic_opt_in(name, &logged);
    rl_orbis_stop("orbis-acm", "%s: context=%s; not destroyed", name, context_class(k->a[0]));
}

uint64_t h_sceAcmBatchStartBuffers(rl_orbis_call *k)
{
    const char *name = "sceAcmBatchStartBuffers";
    static atomic_bool logged;
    diagnostic_opt_in(name, &logged);
    rl_orbis_stop("orbis-acm", "%s: context=%s count=%s infos=%s error=%s batch=%s; not submitted", name,
                  context_class(k->a[0]), number(k->a[1]), pointer(k->a[2], 8, RL_VM_R),
                  pointer(k->a[3], 32, RL_VM_W), pointer(k->a[4], 4, RL_VM_W));
}

uint64_t h_sceAcmBatchWait(rl_orbis_call *k)
{
    const char *name = "sceAcmBatchWait";
    static atomic_bool logged;
    diagnostic_opt_in(name, &logged);
    const uint32_t timeout = k->a[2];
    rl_orbis_stop("orbis-acm", "%s: context=%s batch=%s timeout=%s; no completed batch", name,
                  context_class(k->a[0]), (uint32_t)k->a[1] ? "present" : "zero",
                  !timeout ? "zero" : timeout == UINT32_MAX ? "max" : "finite");
}

static const char *stack_output_class(uint64_t addr)
{
    return pointer(RL_HOST_BE ? __builtin_bswap64(addr) : addr, 8, RL_VM_R);
}

uint64_t h_sceAcm_ConvReverb_SharedInput(rl_orbis_call *k)
{
    const char *name = "sceAcm_ConvReverb_SharedInput";
    static atomic_bool logged;
    diagnostic_opt_in(name, &logged);
    uint64_t addr;
    const bool have = rl_orbis_import_stack_read(k, &addr, sizeof addr);
    rl_orbis_stop("orbis-acm", "%s: info=%s mode=%s input=%s count=%s filters=%s gains=%s outputs=%s", name,
                  pointer(k->a[0], 24, RL_VM_RW), number(k->a[1]), pointer(k->a[2], 1, RL_VM_R), number(k->a[3]),
                  pointer(k->a[4], 8, RL_VM_R), pointer(k->a[5], 4, RL_VM_R),
                  have ? stack_output_class(addr) : "unreadable-stack");
}

uint64_t h_sceAcm_FFT(rl_orbis_call *k)
{
    const char *name = "sceAcm_FFT";
    static atomic_bool logged;
    diagnostic_opt_in(name, &logged);
    uint64_t addr;
    uint32_t words[3];
    const bool output = rl_orbis_import_stack_read(k, &addr, sizeof addr);
    const bool flags = rl_orbis_import_stack_read(k, words, sizeof words);
    rl_orbis_stop("orbis-acm", "%s: info=%s size=%s count=%s input-format=%s inputs=%s output-format=%s outputs=%s flags=%s",
                  name, pointer(k->a[0], 24, RL_VM_RW), number(k->a[1]), number(k->a[2]), number(k->a[3]),
                  pointer(k->a[4], 8, RL_VM_R), number(k->a[5]), output ? stack_output_class(addr) : "unreadable-stack",
                  flags ? number(RL_HOST_BE ? __builtin_bswap32(words[2]) : words[2]) : "unreadable-stack");
}
