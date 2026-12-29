#include "orbis_int.h"
#include "hle_handlers.h"
#include <stdatomic.h>
#include <string.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t contexts;
static uint32_t registered[32];

void rl_orbis_ajm_reset(void)
{
    pthread_mutex_lock(&lock);
    contexts = 0;
    memset(registered, 0, sizeof registered);
    rl_orbis_ajm_ps4_reset();
    pthread_mutex_unlock(&lock);
}

static const char *ajm_codec(uint32_t codec)
{
    switch (codec) {
    case 0: return "mp3";
    case 1: return "atrac9";
    case 2: return "aac";
    case 3: return "celp8-dec";
    case 4: return "celp8-enc";
    case 12: return "celp16-dec";
    case 13: return "celp16-enc";
    case 14: return "codec14";
    case 22: return "he-vag";
    case 23: return "pcm";
    case 24: return "opus";
    default: return "unknown";
    }
}

static const char *ajm_context_class(uint32_t id, uint32_t codec, bool *active)
{
    pthread_mutex_lock(&lock);
    bool live = id && id <= contexts;
    if (active)
        *active = live && codec < 32 && (registered[id - 1] & (UINT32_C(1) << codec));
    pthread_mutex_unlock(&lock);
    return live ? "live" : id ? "unknown" : "zero";
}

static _Noreturn void ajm_init_stop(uint64_t options, uint64_t out, const char *reason)
{
    const char *output = !out ? "null" : rl_orbis_guest_accessible(out, 4, RL_VM_W) ? "writable" : "not-writable";
    if (__builtin_popcountll(options) == 1) {
        int bit = __builtin_ctzll(options);
        rl_orbis_stop("orbis-ajm", "sceAjmInitialize: options=single bits=1 bit=%d half=%s output=%s reason=%s",
                      bit, bit < 32 ? "low" : "high", output, reason);
    }
    rl_orbis_stop("orbis-ajm", "sceAjmInitialize: options=%s bits=%d output=%s reason=%s",
                  !options ? "zero" : options == (UINT64_C(3) << 32) ? "opaque-three" : "other",
                  __builtin_popcountll(options), output, reason);
}

uint64_t h_sceAjmInitialize(rl_orbis_call *k)
{
    if (!rl_orbis_is_ps5())
        return rl_orbis_ajm_ps4(k, "sceAjmInitialize");
    uint64_t options = k->a[0], out = k->a[1];
    if (options)
        ajm_init_stop(options, out, "options");
    if (!out || !rl_orbis_guest_accessible(out, 4, RL_VM_W))
        ajm_init_stop(options, out, "output");
    pthread_mutex_lock(&lock);
    uint32_t id = contexts + 1;
    uint32_t value = RL_HOST_BE ? __builtin_bswap32(id) : id;
    bool ok = id <= 32 && rl_orbis_write(out, &value, sizeof value);
    if (ok)
        contexts = id;
    pthread_mutex_unlock(&lock);
    if (!ok)
        ajm_init_stop(options, out, id > 32 ? "limit" : "write");
    return 0;
}

uint64_t h_sceAjmModuleRegister(rl_orbis_call *k)
{
    if (!rl_orbis_is_ps5())
        return rl_orbis_ajm_ps4(k, "sceAjmModuleRegister");
    uint32_t id = (uint32_t)k->a[0], codec = (uint32_t)k->a[1];
    pthread_mutex_lock(&lock);
    bool live = id && id <= contexts;
    uint32_t bit = codec < 32 ? UINT32_C(1) << codec : 0;
    bool active = live && (registered[id - 1] & bit);
    bool allowed = !codec || (codec == 24 && rl_orbis_local_control("sceAjmModuleRegister"));
    bool ok = live && allowed && !active && !k->a[2];
    if (ok)
        registered[id - 1] |= bit;
    pthread_mutex_unlock(&lock);
    if (!ok)
        rl_orbis_stop("orbis-ajm", "sceAjmModuleRegister: context=%s codec=%s reserved=%s registered=%s",
                      live ? "live" : id ? "unknown" : "zero", ajm_codec(codec),
                      k->a[2] ? "nonzero" : "zero", active ? "yes" : "no");
    static atomic_bool logged;
    if (codec == 24 && !atomic_exchange(&logged, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "sceAjmModuleRegister: assuming Opus registration as in compatibility projects, not measured on a console");
    return 0;
}

uint64_t h_sceAjmFinalize(rl_orbis_call *k)
{
    if (!rl_orbis_is_ps5())
        return rl_orbis_ajm_ps4(k, "sceAjmFinalize");
    rl_orbis_stop("orbis-ajm", "sceAjmFinalize: context=%s", ajm_context_class(k->a[0], 0, NULL));
}

uint64_t h_sceAjmModuleUnregister(rl_orbis_call *k)
{
    if (!rl_orbis_is_ps5())
        return rl_orbis_ajm_ps4(k, "sceAjmModuleUnregister");
    bool active;
    const char *state = ajm_context_class(k->a[0], k->a[1], &active);
    rl_orbis_stop("orbis-ajm", "sceAjmModuleUnregister: context=%s codec=%s registered=%s",
                  state, ajm_codec(k->a[1]), active ? "yes" : "no");
}

static const char *ajm_extent(uint64_t n)
{
    if (!n) return "zero";
    if (n == 1) return "one";
    if (n == 2) return "two";
    if (n == 4) return "four";
    if (n == 8) return "eight";
    if (n == 12) return "twelve";
    if (n <= 16) return "tiny";
    if (n <= 256) return "small";
    if (n <= 4096) return "page";
    if (n <= 1048576) return "buffer";
    return "large";
}

static const char *ajm_pointer(uint64_t addr, unsigned perm)
{
    return !addr ? "null" : rl_orbis_guest_accessible(addr, 1, perm) ? "mapped" : "unmapped";
}

uint64_t h_sceAjmInstanceCreate(rl_orbis_call *k)
{
    if (!rl_orbis_is_ps5())
        return rl_orbis_ajm_ps4(k, "sceAjmInstanceCreate");
    uint32_t id = (uint32_t)k->a[0], codec = (uint32_t)k->a[1];
    uint64_t flags = k->a[2];
    unsigned low = flags & 127, fmt = (flags >> 7) & 7;
    bool active;
    const char *state = ajm_context_class(id, codec, &active);
    rl_orbis_stop("orbis-ajm", "sceAjmInstanceCreate: codec=%s context=%s registered=%s low=%s "
                  "format=%s extra=%s upper=%s output=%s; no decoder", ajm_codec(codec), state,
                  active ? "yes" : "no", !low ? "zero" : low == 1 ? "one" : low == 2 ? "two" :
                  low == 9 ? "nine" : low == 17 ? "seventeen" : "other",
                  !fmt ? "s16" : fmt == 1 ? "s32" : fmt == 2 ? "float" : "other",
                  (uint32_t)flags >> 10 ? "yes" : "no", flags >> 32 ? "yes" : "no", ajm_pointer(k->a[3], RL_VM_W));
}

uint64_t h_sceAjmInstanceDestroy(rl_orbis_call *k)
{
    if (!rl_orbis_is_ps5())
        return rl_orbis_ajm_ps4(k, "sceAjmInstanceDestroy");
    rl_orbis_stop("orbis-ajm", "sceAjmInstanceDestroy: context=%s instance=%s; no live decoder",
                  ajm_context_class(k->a[0], 0, NULL), (uint32_t)k->a[1] ? "present" : "zero");
}

uint64_t h_sceAjmBatchInitialize(rl_orbis_call *k)
{
    rl_orbis_stop("orbis-ajm", "sceAjmBatchInitialize: buffer=%s capacity=%s info=%s",
                  ajm_pointer(k->a[0], RL_VM_W), ajm_extent(k->a[1]), ajm_pointer(k->a[2], RL_VM_W));
}

uint64_t h_sceAjmBatchJobClearContext(rl_orbis_call *k)
{
    rl_orbis_stop("orbis-ajm", "sceAjmBatchJobClearContext: info=%s instance=%s result=%s",
                  ajm_pointer(k->a[0], RL_VM_RW), (uint32_t)k->a[1] ? "present" : "zero", ajm_pointer(k->a[2], RL_VM_W));
}

uint64_t h_sceAjmBatchJobInitialize(rl_orbis_call *k)
{
    rl_orbis_stop("orbis-ajm", "sceAjmBatchJobInitialize: info=%s instance=%s parameters=%s size=%s result=%s",
                  ajm_pointer(k->a[0], RL_VM_RW), (uint32_t)k->a[1] ? "present" : "zero", ajm_pointer(k->a[2], RL_VM_R),
                  ajm_extent(k->a[3]), ajm_pointer(k->a[4], RL_VM_W));
}

static _Noreturn void ajm_decode_stop(rl_orbis_call *k, bool split)
{
    uint64_t result;
    bool available = rl_orbis_import_stack_read(k, &result, sizeof result);
    rl_orbis_stop("orbis-ajm", "%s: info=%s instance=%s input=%s output=%s units=%s in=%s out=%s result=%s; no decode",
                  split ? "sceAjmBatchJobDecodeSplit" : "sceAjmBatchJobDecode", ajm_pointer(k->a[0], RL_VM_RW),
                  (uint32_t)k->a[1] ? "present" : "zero", ajm_pointer(k->a[2], RL_VM_R), ajm_pointer(k->a[4], split ? RL_VM_R : RL_VM_W),
                  split ? "buffers" : "bytes", ajm_extent(k->a[3]), ajm_extent(k->a[5]),
                  available ? ajm_pointer(RL_HOST_BE ? __builtin_bswap64(result) : result, RL_VM_W) : "unreadable-stack");
}

uint64_t h_sceAjmBatchJobDecode(rl_orbis_call *k) { ajm_decode_stop(k, false); }
uint64_t h_sceAjmBatchJobDecodeSplit(rl_orbis_call *k) { ajm_decode_stop(k, true); }

uint64_t h_sceAjmBatchStart(rl_orbis_call *k)
{
    rl_orbis_stop("orbis-ajm", "sceAjmBatchStart: context=%s info=%s priority=%s error=%s batch=%s; not submitted",
                  ajm_context_class(k->a[0], 0, NULL), ajm_pointer(k->a[1], RL_VM_R), (uint32_t)k->a[2] == 40 ? "normal" : (uint32_t)k->a[2] ? "other" : "zero",
                  ajm_pointer(k->a[3], RL_VM_W), ajm_pointer(k->a[4], RL_VM_W));
}

#define AJM_NAMED_STOP(name) \
    uint64_t h_##name(rl_orbis_call *k) { \
        (void)k; \
        rl_orbis_stop("orbis-ajm", #name ": PS5 AJM behavior unverified"); \
    }

uint64_t h_sceAjmBatchCancel(rl_orbis_call *k)
{
    if (!rl_orbis_is_ps5())
        return rl_orbis_ajm_ps4(k, "sceAjmBatchCancel");
    rl_orbis_stop("orbis-ajm", "sceAjmBatchCancel: PS5 AJM behavior unverified");
}

AJM_NAMED_STOP(sceAjmBatchJobControl)
AJM_NAMED_STOP(sceAjmBatchJobDecodeSingle)
AJM_NAMED_STOP(sceAjmBatchJobGetResampleInfo)
AJM_NAMED_STOP(sceAjmBatchJobGetStatistics)
AJM_NAMED_STOP(sceAjmBatchJobRun)
AJM_NAMED_STOP(sceAjmBatchJobRunSplit)
AJM_NAMED_STOP(sceAjmBatchJobSetGaplessDecode)
AJM_NAMED_STOP(sceAjmBatchJobSetResampleParameters)
AJM_NAMED_STOP(sceAjmBatchJobSetResampleParametersEx)

#undef AJM_NAMED_STOP

uint64_t h_sceAjmBatchWait(rl_orbis_call *k)
{
    if (!rl_orbis_is_ps5())
        return rl_orbis_ajm_ps4(k, "sceAjmBatchWait");
    rl_orbis_stop("orbis-ajm", "sceAjmBatchWait: context=%s batch=%s timeout=%s error=%s; no completed batch",
                  ajm_context_class(k->a[0], 0, NULL), (uint32_t)k->a[1] ? "present" : "zero", (uint32_t)k->a[2] == UINT32_MAX ? "max" : (uint32_t)k->a[2] ? "finite" : "zero",
                  ajm_pointer(k->a[3], RL_VM_W));
}
