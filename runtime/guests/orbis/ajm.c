#include "orbis_int.h"
#include "hle_handlers.h"
#include <stdatomic.h>
#include <string.h>
#include <stdlib.h>
#include <relift/audio.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t contexts;
static uint32_t registered[32];

enum { MAX_INSTANCES = 64, MAX_BATCHES = 32, MAX_JOBS = 32, MAX_SPANS = 8, MAX_BYTES = 1048576 };

typedef struct {
    uint32_t id, context, limit, channels;
    uint64_t samples;
    rl_opus *decoder;
} ajm_instance;

typedef struct { uint64_t addr, size; } ajm_span;
typedef struct {
    enum { CONFIGURE, CLEAR, DECODE } kind;
    uint32_t instance, config[3], ni, no;
    bool single;
    uint64_t result;
    ajm_span in[MAX_SPANS], out[MAX_SPANS];
} ajm_job;

typedef struct {
    uint64_t info, descriptor[5];
    uint32_t ticket, context, count;
    ajm_job jobs[MAX_JOBS];
} ajm_batch;

static ajm_instance instances[MAX_INSTANCES];
static ajm_batch batches[MAX_BATCHES];
static uint32_t next_instance, next_ticket, retired;

static bool alive(uint32_t id)
{
    return id && id <= contexts && !(retired & (UINT32_C(1) << (id - 1)));
}

static ajm_instance *instance_by_id(uint32_t id)
{
    for (size_t i = 0; i < MAX_INSTANCES; ++i)
        if (instances[i].id == id)
            return &instances[i];
    return NULL;
}

static ajm_batch *batch_by_info(uint64_t info)
{
    for (size_t i = 0; i < MAX_BATCHES; ++i)
        if (batches[i].info == info)
            return &batches[i];
    return NULL;
}

static bool access_ok(uint64_t addr, uint64_t n, unsigned perm)
{
    return addr && n && n <= MAX_BYTES && addr <= UINT64_MAX - n && rl_orbis_guest_accessible(addr, n, perm);
}

static void assumed(const char *name, unsigned index)
{
    static atomic_bool logged[11];
    if (!atomic_exchange(&logged[index], true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: assuming synchronous Opus jobs as in compatibility projects, not measured on a console", name);
}

void rl_orbis_ajm_reset(void)
{
    pthread_mutex_lock(&lock);
    for (size_t i = 0; i < MAX_INSTANCES; ++i)
        rl_opus_close(instances[i].decoder);
    memset(instances, 0, sizeof instances);
    memset(batches, 0, sizeof batches);
    contexts = next_instance = next_ticket = retired = 0;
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
    bool live = alive(id);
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
    if (options && (options != 4 || !rl_orbis_local_control("sceAjmInitialize")))
        ajm_init_stop(options, out, "options");
    if (!out && !options)
        return UINT32_C(0x80930005);
    if (!out || !rl_orbis_guest_accessible(out, 4, RL_VM_W))
        ajm_init_stop(options, out, "output");
    static atomic_bool warned;
    if (options && !atomic_exchange(&warned, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "sceAjmInitialize: option 4 meaning unknown; using the local zero-option context");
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
    bool live = alive(id);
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
    uint32_t id = k->a[0];
    if (!RL_HOST_BE && rl_orbis_local_control("sceAjmFinalize")) {
        pthread_mutex_lock(&lock);
        bool ok = alive(id);
        for (size_t i = 0; i < MAX_INSTANCES; ++i)
            ok = ok && instances[i].context != id;
        for (size_t i = 0; i < MAX_BATCHES; ++i)
            ok = ok && batches[i].context != id;
        if (ok)
            retired |= UINT32_C(1) << (id - 1);
        pthread_mutex_unlock(&lock);
        if (ok) {
            assumed("sceAjmFinalize", 9);
            return 0;
        }
    }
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
    if (active && codec == 24 && (flags == 1 || flags == 2) && !RL_HOST_BE && rl_orbis_local_control("sceAjmInstanceCreate") &&
        access_ok(k->a[3], 4, RL_VM_W)) {
        if (!rl_opus_available())
            rl_orbis_stop("orbis-ajm", "sceAjmInstanceCreate: codec=opus context=live registered=yes "
                          "backend=missing; rebuild with libopus");
        pthread_mutex_lock(&lock);
        ajm_instance *slot = instance_by_id(0);
        uint32_t value = next_instance + 1;
        bool ok = slot && value && alive(id) && rl_orbis_write(k->a[3], &value, 4);
        if (ok) {
            next_instance = value;
            *slot = (ajm_instance){ .context = id, .id = value, .limit = low };
        }
        pthread_mutex_unlock(&lock);
        if (ok) {
            assumed("sceAjmInstanceCreate", 0);
            return 0;
        }
    }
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
    uint32_t id = k->a[1];
    if (id && !RL_HOST_BE && rl_orbis_local_control("sceAjmInstanceDestroy")) {
        pthread_mutex_lock(&lock);
        ajm_instance *slot = instance_by_id(id);
        bool ok = slot && slot->context == (uint32_t)k->a[0];
        for (size_t i = 0; i < MAX_BATCHES && ok; ++i)
            for (size_t j = 0; j < batches[i].count; ++j)
                if (batches[i].jobs[j].instance == id)
                    ok = false;
        if (ok) {
            rl_opus_close(slot->decoder);
            *slot = (ajm_instance){0};
        }
        pthread_mutex_unlock(&lock);
        if (ok) {
            assumed("sceAjmInstanceDestroy", 8);
            return 0;
        }
    }
    rl_orbis_stop("orbis-ajm", "sceAjmInstanceDestroy: context=%s instance=%s; no live decoder",
                  ajm_context_class(k->a[0], 0, NULL), (uint32_t)k->a[1] ? "present" : "zero");
}

uint64_t h_sceAjmBatchInitialize(rl_orbis_call *k)
{
    uint64_t info = k->a[2], desc[] = { k->a[0], 0, k->a[1], 0, 0 };
    if (!RL_HOST_BE && rl_orbis_local_control("sceAjmBatchInitialize") && access_ok(info, 40, RL_VM_RW) && access_ok(desc[0], desc[2], RL_VM_W) &&
        (info + 40 <= desc[0] || info >= desc[0] + desc[2])) {
        pthread_mutex_lock(&lock);
        ajm_batch *b = batch_by_info(0);
        bool ok = b && !batch_by_info(info) && rl_orbis_write(info, desc, 40);
        if (ok) {
            b->info = info;
            memcpy(b->descriptor, desc, 40);
        }
        pthread_mutex_unlock(&lock);
        if (ok) {
            assumed("sceAjmBatchInitialize", 1);
            return 0;
        }
    }
    rl_orbis_stop("orbis-ajm", "sceAjmBatchInitialize: buffer=%s capacity=%s info=%s",
                  ajm_pointer(k->a[0], RL_VM_W), ajm_extent(k->a[1]), ajm_pointer(k->a[2], RL_VM_W));
}

static bool batch_matches(ajm_batch *b)
{
    uint64_t d[5];
    return b && !b->ticket && access_ok(b->info, 40, RL_VM_RW) && rl_orbis_read(b->info, d, 40) &&
           !memcmp(d, b->descriptor, 40);
}

static size_t result_bytes(const ajm_job *j)
{
    return j->kind != DECODE ? 8 : j->single ? 24 : 32;
}

static bool append_job(uint64_t info, ajm_job *j, uint64_t size)
{
    if (!info || !j->instance || !access_ok(j->result, result_bytes(j), RL_VM_W))
        return false;
    pthread_mutex_lock(&lock);
    ajm_batch *b = batch_by_info(info);
    ajm_instance *inst = instance_by_id(j->instance);
    bool ok = inst && batch_matches(b) && b->count < MAX_JOBS && (!b->context || b->context == inst->context) &&
              size <= b->descriptor[2] - b->descriptor[1];
    if (ok) {
        uint64_t d[5];
        memcpy(d, b->descriptor, 40);
        d[3] = d[0] + d[1];
        d[1] += size;
        ok = rl_orbis_write(info, d, 40);
        if (ok) {
            memcpy(b->descriptor, d, 40);
            b->jobs[b->count++] = *j;
            b->context = inst->context;
        }
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

static uint32_t span_size(const ajm_span *v, unsigned n, unsigned perm)
{
    uint32_t total = 0;
    for (unsigned i = 0; i < n; ++i) {
        if (v[i].size > MAX_BYTES - total || !access_ok(v[i].addr, v[i].size, perm))
            return 0;
        total += (uint32_t)v[i].size;
    }
    return total;
}

static bool spans(ajm_span *v, uint32_t *n, uint64_t addr, uint64_t size, bool split, unsigned perm)
{
    if (split) {
        if (!size || size > MAX_SPANS || !access_ok(addr, 16 * size, RL_VM_R) || !rl_orbis_read(addr, v, 16 * size))
            return false;
        *n = (uint32_t)size;
    } else {
        *n = 1;
        v[0] = (ajm_span){ addr, size };
    }
    return span_size(v, *n, perm) != 0;
}

uint64_t h_sceAjmBatchJobClearContext(rl_orbis_call *k)
{
    ajm_job j = { .kind = CLEAR, .instance = k->a[1], .result = k->a[2] };
    if (!RL_HOST_BE && rl_orbis_local_control("sceAjmBatchJobClearContext") && append_job(k->a[0], &j, 48)) {
        assumed("sceAjmBatchJobClearContext", 2);
        return 0;
    }
    rl_orbis_stop("orbis-ajm", "sceAjmBatchJobClearContext: info=%s instance=%s result=%s",
                  ajm_pointer(k->a[0], RL_VM_RW), (uint32_t)k->a[1] ? "present" : "zero", ajm_pointer(k->a[2], RL_VM_W));
}

uint64_t h_sceAjmBatchJobInitialize(rl_orbis_call *k)
{
    ajm_job j = { .kind = CONFIGURE, .instance = k->a[1], .result = k->a[4] };
    if (!RL_HOST_BE && rl_orbis_local_control("sceAjmBatchJobInitialize") && k->a[3] == 12 && access_ok(k->a[2], 12, RL_VM_R) &&
        rl_orbis_read(k->a[2], j.config, 12) && !j.config[2] && append_job(k->a[0], &j, 48)) {
        assumed("sceAjmBatchJobInitialize", 3);
        return 0;
    }
    rl_orbis_stop("orbis-ajm", "sceAjmBatchJobInitialize: info=%s instance=%s parameters=%s size=%s result=%s",
                  ajm_pointer(k->a[0], RL_VM_RW), (uint32_t)k->a[1] ? "present" : "zero", ajm_pointer(k->a[2], RL_VM_R),
                  ajm_extent(k->a[3]), ajm_pointer(k->a[4], RL_VM_W));
}

static uint64_t ajm_decode_job(rl_orbis_call *k, bool split, bool single)
{
    uint64_t result;
    bool available = rl_orbis_import_stack_read(k, &result, sizeof result);
    const char *api = single ? "sceAjmBatchJobDecodeSingle" : split ? "sceAjmBatchJobDecodeSplit" : "sceAjmBatchJobDecode";
    ajm_job j = { .kind = DECODE, .single = single, .instance = k->a[1], .result = available ? result : 0 };
    if (!RL_HOST_BE && rl_orbis_local_control(api) && available && spans(j.in, &j.ni, k->a[2], k->a[3], split, RL_VM_R) &&
        spans(j.out, &j.no, k->a[4], k->a[5], split, RL_VM_W) && append_job(k->a[0], &j, 32 + 16 * (j.ni + j.no))) {
        assumed(api, single ? 10 : split ? 4 : 5);
        return 0;
    }
    rl_orbis_stop("orbis-ajm", "%s: info=%s instance=%s input=%s output=%s units=%s in=%s out=%s result=%s; no decode",
                  api, ajm_pointer(k->a[0], RL_VM_RW),
                  (uint32_t)k->a[1] ? "present" : "zero", ajm_pointer(k->a[2], RL_VM_R), ajm_pointer(k->a[4], split ? RL_VM_R : RL_VM_W),
                  split ? "buffers" : "bytes", ajm_extent(k->a[3]), ajm_extent(k->a[5]),
                  available ? ajm_pointer(RL_HOST_BE ? __builtin_bswap64(result) : result, RL_VM_W) : "unreadable-stack");
}

uint64_t h_sceAjmBatchJobDecode(rl_orbis_call *k) { return ajm_decode_job(k, false, false); }
uint64_t h_sceAjmBatchJobDecodeSplit(rl_orbis_call *k) { return ajm_decode_job(k, true, false); }

uint64_t h_sceAjmBatchJobDecodeSingle(rl_orbis_call *k)
{
    if (!rl_orbis_local_control("sceAjmBatchJobDecodeSingle"))
        rl_orbis_stop("orbis-ajm", "sceAjmBatchJobDecodeSingle: PS5 AJM behavior unverified");
    return ajm_decode_job(k, false, true);
}

typedef struct {
    uint32_t status, internal, consumed, produced;
    uint64_t samples;
    uint32_t frames, reserved;
} ajm_result;

static bool decode_stream(ajm_instance *inst, const ajm_job *j, ajm_result *r)
{
    uint32_t input = span_size(j->in, j->ni, RL_VM_R);
    uint32_t capacity = span_size(j->out, j->no, RL_VM_W);
    if (!input || !capacity)
        return false;
    uint8_t *data = malloc(input);
    int16_t *pcm = malloc(capacity);
    bool ok = false;
    if (!data || !pcm)
        goto done;
    uint32_t pos = 0;
    for (unsigned i = 0; i < j->ni; ++i) {
        if (!rl_orbis_read(j->in[i].addr, data + pos, j->in[i].size))
            goto done;
        pos += (uint32_t)j->in[i].size;
    }
    while (r->consumed < input && r->produced < capacity) {
        uint32_t left = input - r->consumed;
        const uint8_t *p = data + r->consumed;
        if (left < 2) {
            r->status = 8;
            break;
        }
        uint32_t bytes = p[0] | (uint32_t)p[1] << 8;
        if (bytes > left - 2) {
            r->status = 8;
            break;
        }
        if (j->single && bytes != left - 2)
            goto done;
        int32_t samples = rl_opus_packet_frames(p + 2, bytes, 48000);
        int32_t frames = rl_opus_packet_count(p + 2, bytes);
        if (samples <= 0 || frames <= 0 || frames > 6 || samples > frames * 960) {
            r->status = UINT32_C(0x40000002);
            break;
        }
        uint32_t need = (uint32_t)samples * inst->channels * 2;
        if (need > capacity - r->produced) {
            r->status = 16;
            break;
        }
        if (rl_opus_decode(inst->decoder, p + 2, bytes, pcm + r->produced / 2, (uint32_t)samples) != samples) {
            r->status = UINT32_C(0x40000002);
            break;
        }
        r->consumed += bytes + 2;
        r->produced += need;
        r->frames += (uint32_t)frames;
        inst->samples += (uint32_t)samples;
    }
    pos = 0;
    for (unsigned i = 0; i < j->no && pos < r->produced; ++i) {
        uint32_t n = r->produced - pos;
        if (j->out[i].size < n)
            n = (uint32_t)j->out[i].size;
        if (!rl_orbis_write(j->out[i].addr, (uint8_t *)pcm + pos, n))
            goto done;
        pos += n;
    }
    ok = pos == r->produced && (r->status || pos);
done:
    free(data);
    free(pcm);
    return ok;
}

static bool execute_job(const ajm_job *j)
{
    ajm_instance *inst = instance_by_id(j->instance);
    ajm_result r = {0};
    size_t size = result_bytes(j);
    if (!inst || !access_ok(j->result, size, RL_VM_W))
        return false;
    if (j->kind == CONFIGURE) {
        uint32_t channels = j->config[0];
        if (!channels || channels > 2 || j->config[1] != 48000)
            r.status = UINT32_C(0x80000004);
        else if (channels > inst->limit)
            r.status = UINT32_C(0x80000040);
        else {
            rl_opus *decoder = rl_opus_open(48000, channels, 0, 0, NULL);
            if (!decoder || decoder->b == rl_opus_stub_backend()) {
                rl_opus_close(decoder);
                return false;
            }
            rl_opus_close(inst->decoder);
            inst->decoder = decoder;
            inst->channels = channels;
            inst->samples = 0;
        }
    } else if (!inst->decoder) {
        r.status = 1;
    } else if (j->kind == CLEAR) {
        rl_opus_reset(inst->decoder);
        inst->samples = 0;
    } else if (!decode_stream(inst, j, &r)) {
        return false;
    }
    r.samples = inst->samples;
    return rl_orbis_write(j->result, &r, size);
}

static bool clear_error(uint64_t addr)
{
    return !addr || (access_ok(addr, 32, RL_VM_W) && rl_orbis_write(addr, (uint8_t[32]){0}, 32));
}

uint64_t h_sceAjmBatchStart(rl_orbis_call *k)
{
    if (!RL_HOST_BE && rl_orbis_local_control("sceAjmBatchStart") && k->a[1] && (uint32_t)k->a[2] == 40 && access_ok(k->a[4], 4, RL_VM_W)) {
        pthread_mutex_lock(&lock);
        ajm_batch *b = batch_by_info(k->a[1]);
        uint32_t ticket = next_ticket + 1;
        bool ok = ticket && batch_matches(b) && b->count && b->context == (uint32_t)k->a[0] && clear_error(k->a[3]);
        for (unsigned i = 0; ok && i < b->count; ++i)
            ok = execute_job(&b->jobs[i]);
        if (ok && rl_orbis_write(k->a[4], &ticket, 4)) {
            b->ticket = next_ticket = ticket;
            pthread_mutex_unlock(&lock);
            assumed("sceAjmBatchStart", 6);
            return 0;
        }
        pthread_mutex_unlock(&lock);
    }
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
    if (!RL_HOST_BE && rl_orbis_local_control("sceAjmBatchWait") && (uint32_t)k->a[1]) {
        pthread_mutex_lock(&lock);
        for (unsigned i = 0; i < MAX_BATCHES; ++i) {
            ajm_batch *b = &batches[i];
            if (b->ticket == (uint32_t)k->a[1] && b->context == (uint32_t)k->a[0] && clear_error(k->a[3])) {
                memset(b, 0, sizeof *b);
                pthread_mutex_unlock(&lock);
                assumed("sceAjmBatchWait", 7);
                return 0;
            }
        }
        bool unissued = alive((uint32_t)k->a[0]) && (uint32_t)k->a[1] > next_ticket &&
                        !(uint32_t)k->a[2] && (!(uint32_t)k->a[4] || (uint32_t)k->a[4] == 30) &&
                        access_ok(k->a[3], 32, RL_VM_W);
        pthread_mutex_unlock(&lock);
        if (unissued)
            return UINT32_C(0x80930004);
    }
    rl_orbis_stop("orbis-ajm", "sceAjmBatchWait: context=%s batch=%s timeout=%s error=%s; no completed batch",
                  ajm_context_class(k->a[0], 0, NULL), (uint32_t)k->a[1] ? "present" : "zero", (uint32_t)k->a[2] == UINT32_MAX ? "max" : (uint32_t)k->a[2] ? "finite" : "zero",
                  ajm_pointer(k->a[3], RL_VM_W));
}
