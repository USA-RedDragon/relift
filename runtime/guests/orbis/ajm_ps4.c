#include "orbis_int.h"
#include "hle_handlers.h"
#include <relift/atrac9.h>
#include <string.h>

typedef struct {
    uint64_t addr;
    size_t size;
} ajm_span;

enum { AJM_ARENA, AJM_INPUT, AJM_RESULT, AJM_PCM, AJM_IN_DESC, AJM_OUT_DESC, AJM_INPUT2, AJM_PCM2,
       AJM_ERROR_BUF, AJM_TICKET, AJM_SPANS };
typedef struct {
    ajm_span span[AJM_SPANS];
    uint8_t arena[96], input[256];
    uint32_t status, detail;
    bool decode, baseline, busy_poll;
} ajm_job;

typedef struct {
    uint32_t id, instance, flags, ticket, collected, samples;
    rl_atrac9 *decoder;
    bool registered, configured, ready, polled;
    ajm_job job;
} ajm_session;

static pthread_mutex_t ps4_lock = PTHREAD_MUTEX_INITIALIZER;
static ajm_session session;
static uint32_t serial;

void rl_orbis_ajm_ps4_reset(void)
{
    pthread_mutex_lock(&ps4_lock);
    rl_atrac9_close(session.decoder);
    session = (ajm_session){0};
    serial = 0;
    pthread_mutex_unlock(&ps4_lock);
}

static uint32_t little(uint32_t word)
{
    return RL_HOST_BE ? __builtin_bswap32(word) : word;
}

static bool store_id(uint64_t addr, uint32_t *id)
{
    if (!addr || serial == UINT32_MAX || !rl_orbis_guest_accessible(addr, 4, RL_VM_W))
        return false;
    uint32_t value = little(serial + 1);
    if (!rl_orbis_write(addr, &value, sizeof value))
        return false;
    *id = ++serial;
    return true;
}

static uint64_t finish(bool ok, const char *name, const char *reason, uint64_t result)
{
    pthread_mutex_unlock(&ps4_lock);
    if (!ok)
        rl_orbis_stop("orbis-ajm", "%s: %s", name, reason);
    return result;
}

static bool owns(uint32_t id)
{
    return id && session.id == id;
}

static bool setup(const char *name, const uint64_t *a, uint64_t *result)
{
    if (!strcmp(name, "sceAjmInitialize"))
        return !session.id && !a[0] && store_id(a[1], &session.id);
    if (!owns(a[0])) {
        bool teardown = !strcmp(name, "sceAjmFinalize") || !strcmp(name, "sceAjmInstanceDestroy");
        bool module = !strcmp(name, "sceAjmModuleUnregister") || (!strcmp(name, "sceAjmModuleRegister") && !a[2]);
        if (!teardown && !(module && (uint32_t)a[1] == 1))
            return false;
        *result = 0x80930002;
        return true;
    }
    if (session.instance && session.flags == 0x409 && !session.configured && (uint32_t)a[1] == 1 &&
        (!session.job.span[AJM_ARENA].size || (session.ticket && session.polled && session.job.baseline))) {
        if (!strcmp(name, "sceAjmModuleRegister") && !a[2]) {
            *result = 0x80930009;
            return true;
        }
        if (!strcmp(name, "sceAjmModuleUnregister")) {
            session.job.busy_poll = session.ticket != 0;
            *result = 0x8093000d;
            return true;
        }
    }
    if (session.ticket)
        return false;
    if (!strcmp(name, "sceAjmModuleRegister")) {
        if (session.instance || (uint32_t)a[1] != 1 || a[2])
            return false;
        if (session.registered)
            *result = 0x80930009;
        session.registered = true;
    } else if (!strcmp(name, "sceAjmModuleUnregister")) {
        if (session.instance || (uint32_t)a[1] != 1)
            return false;
        if (!session.registered)
            *result = 0x8093000a;
        session.registered = false;
    } else if (!strcmp(name, "sceAjmInstanceCreate")) {
        if (!session.registered || session.flags || (uint32_t)a[1] != 1 ||
            (a[2] != 9 && a[2] != 0x409) || !store_id(a[3], &session.instance))
            return false;
        session.flags = (uint32_t)a[2];
    } else if (!strcmp(name, "sceAjmInstanceDestroy")) {
        if (!session.instance || (uint32_t)a[1] != session.instance)
            return false;
        rl_atrac9_close(session.decoder);
        session.decoder = NULL;
        session.instance = 0;
        session.job = (ajm_job){0};
    } else if (!strcmp(name, "sceAjmFinalize")) {
        if (session.instance)
            return false;
        session = (ajm_session){0};
    } else {
        return false;
    }
    return true;
}

static bool buffers(const ajm_job *job, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        ajm_span x = job->span[i];
        if (!x.size)
            continue;
        bool read = i == AJM_INPUT || i == AJM_INPUT2 || i == AJM_IN_DESC || i == AJM_OUT_DESC;
        unsigned perm = read ? RL_VM_R : i == AJM_ARENA ? RL_VM_RW : RL_VM_W;
        if (!x.addr || x.addr > UINT64_MAX - x.size || !rl_orbis_guest_accessible(x.addr, x.size, perm))
            return false;
        for (unsigned j = 0; j < i; ++j) {
            ajm_span y = job->span[j];
            if (y.size && x.addr < y.addr + y.size && y.addr < x.addr + x.size)
                return false;
        }
    }
    return true;
}

uint64_t h_sceAjmBatchJobInlineBuffer(rl_orbis_call *k)
{
    const uint64_t *a = k->a;
    ajm_job job = {0};
    job.span[AJM_ARENA] = (ajm_span){ a[0], 24 };
    job.span[AJM_INPUT] = (ajm_span){ a[1], 11 };
    job.span[AJM_RESULT] = (ajm_span){ a[3], 8 };
    uint8_t record[19];
    uint32_t padded = little(16);
    uint64_t payload = RL_HOST_BE ? __builtin_bswap64(a[0] + 8) : a[0] + 8;
    if (a[2] != 11 || (a[0] & 7) || !buffers(&job, AJM_RESULT + 1) ||
        !rl_orbis_read(a[0], record, 4) || !rl_orbis_read(a[1], record + 8, 11))
        rl_orbis_stop("orbis-ajm", "sceAjmBatchJobInlineBuffer: unsupported length, alignment or buffers");
    record[0] = (record[0] & 0xe0) | 7;
    memcpy(record + 4, &padded, sizeof padded);
    if (!rl_orbis_write(a[0], record, sizeof record) || !rl_orbis_write(a[3], &payload, sizeof payload))
        rl_orbis_stop("orbis-ajm", "sceAjmBatchJobInlineBuffer: inaccessible output");
    return a[0] + 24;
}

static bool config(ajm_job *job, uint64_t flags)
{
    const uint8_t *p = job->input;
    unsigned n = job->span[AJM_INPUT].size, out = job->span[AJM_RESULT].size;
    if (p[0] != 0xfe || p[1] != 0x70 || p[4] || p[5] || p[6] || p[7])
        return false;
    unsigned shape = (unsigned)p[2] << 8 | p[3];
    if (shape == 0x580 && session.flags == 9 && out == 64 && flags == 0x6001) {
        job->status = 0x80000004;
        job->detail = n == 4 ? 0 : 0xfffe7960;
        return true;
    }
    if (n != 8 || (flags != 0x6001 && flags != 0x4001))
        return false;
    unsigned changes = (shape != 0x7f0) + (session.flags != 0x409) + (out != 8) + (flags != 0x6001);
    if (changes > 1)
        return false;
    job->baseline = !changes;
    if (shape == 0x590 || shape == 0x7d0 || shape == 0x810) {
        job->status = 0x80000004;
        job->detail = 0xfffe7960;
        return true;
    }
    return shape == 0x7f0 || shape == 0x7e0 || shape == 0x5f0 || shape == 0x9f0;
}

static bool descriptors(uint64_t addr, ajm_span pair[2])
{
    uint64_t words[4];
    if (!addr || addr > UINT64_MAX - sizeof words || !rl_orbis_guest_accessible(addr, sizeof words, RL_VM_R) ||
        !rl_orbis_read(addr, words, sizeof words))
        return false;
    if (RL_HOST_BE)
        for (unsigned i = 0; i < 4; ++i)
            words[i] = __builtin_bswap64(words[i]);
    if (words[1] > 2048 || words[3] > 2048)
        return false;
    pair[0] = (ajm_span){ words[0], (size_t)words[1] };
    pair[1] = (ajm_span){ words[2], (size_t)words[3] };
    return true;
}

static bool split_spans(ajm_job *job, bool check)
{
    ajm_span pair[4];
    if (!descriptors(job->span[AJM_IN_DESC].addr, pair) || !descriptors(job->span[AJM_OUT_DESC].addr, pair + 2) ||
        pair[0].size != 17 || pair[1].size != 239 || pair[2].size != 768 || pair[3].size != 1280)
        return false;
    const unsigned indices[] = { AJM_INPUT, AJM_INPUT2, AJM_PCM, AJM_PCM2 };
    for (unsigned i = 0; i < 4; ++i) {
        ajm_span *s = &job->span[indices[i]];
        if (check && s->addr != pair[i].addr)
            return false;
        *s = pair[i];
    }
    return true;
}

static bool read_input(const ajm_job *job, uint8_t *bytes)
{
    ajm_span first = job->span[AJM_INPUT], second = job->span[AJM_INPUT2];
    return rl_orbis_read(first.addr, bytes, first.size) &&
           (!second.size || rl_orbis_read(second.addr, bytes + first.size, second.size));
}

enum ajm_kind { AJM_CONTROL, AJM_RUN, AJM_SPLIT };

static bool append(rl_orbis_call *k, enum ajm_kind kind)
{
    const uint64_t *a = k->a;
    bool decode = kind != AJM_CONTROL, split = kind == AJM_SPLIT;
    if (!session.instance || (uint32_t)a[1] != session.instance || session.ticket ||
        (decode ? !session.ready : session.configured) || (a[0] & 15))
        return false;
    uint64_t spill[4] = {0};
    if (!rl_orbis_import_stack_read(k, spill, decode ? 32 : 16))
        return false;
    if (RL_HOST_BE)
        for (unsigned i = 0; i < 4; ++i)
            spill[i] = __builtin_bswap64(spill[i]);
    if (decode) {
        if (a[2] != UINT64_C(0x800000001001) || spill[2] != 64 || spill[3] ||
            (split ? (session.samples || a[4] != 2 || spill[0] != 2) : (a[4] != 256 || spill[0] != 2048)))
            return false;
    } else if ((a[4] != 4 && a[4] != 8) || (spill[0] != 8 && spill[0] != 64) || spill[1]) {
        return false;
    }
    ajm_job job = { .decode = decode };
    job.span[AJM_ARENA] = (ajm_span){ a[0], split ? 96 : decode ? 64 : 48 };
    job.span[AJM_RESULT] = (ajm_span){ decode ? spill[1] : a[5], decode ? 64 : spill[0] };
    if (split) {
        job.span[AJM_IN_DESC] = (ajm_span){ a[3], 32 };
        job.span[AJM_OUT_DESC] = (ajm_span){ a[5], 32 };
        if (!split_spans(&job, false))
            return false;
    } else {
        job.span[AJM_INPUT] = (ajm_span){ a[3], a[4] };
        if (decode)
            job.span[AJM_PCM] = (ajm_span){ a[5], 2048 };
    }
    if (!buffers(&job, AJM_ERROR_BUF) || !rl_orbis_read(a[0], job.arena, job.span[AJM_ARENA].size) ||
        memcmp(job.arena, (uint8_t[96]){0}, sizeof job.arena) || !read_input(&job, job.input) ||
        (!decode && !config(&job, a[2])))
        return false;
    session.job = job;
    return true;
}

uint64_t h_sceAjmBatchJobControlBufferRa(rl_orbis_call *k)
{
    pthread_mutex_lock(&ps4_lock);
    return finish(append(k, AJM_CONTROL), "sceAjmBatchJobControlBufferRa", "unsupported PS4 ATRAC9 control or buffers", k->a[0] + 48);
}

uint64_t h_sceAjmBatchJobRunBufferRa(rl_orbis_call *k)
{
    pthread_mutex_lock(&ps4_lock);
    return finish(append(k, AJM_RUN), "sceAjmBatchJobRunBufferRa", "unsupported PS4 ATRAC9 decode or buffers", k->a[0] + 64);
}

uint64_t h_sceAjmBatchJobRunSplitBufferRa(rl_orbis_call *k)
{
    pthread_mutex_lock(&ps4_lock);
    return finish(append(k, AJM_SPLIT), "sceAjmBatchJobRunSplitBufferRa", "unsupported PS4 ATRAC9 split buffers", k->a[0] + 96);
}

static bool unchanged(ajm_job *job)
{
    uint8_t bytes[256];
    return buffers(job, AJM_SPANS) && rl_orbis_read(job->span[AJM_ARENA].addr, bytes, job->span[AJM_ARENA].size) &&
           !memcmp(bytes, job->arena, job->span[AJM_ARENA].size) &&
           (!job->span[AJM_IN_DESC].size || split_spans(job, true)) && read_input(job, bytes) &&
           !memcmp(bytes, job->input, job->span[AJM_INPUT].size + job->span[AJM_INPUT2].size);
}

uint64_t h_sceAjmBatchStartBuffer(rl_orbis_call *k)
{
    const uint64_t *a = k->a;
    pthread_mutex_lock(&ps4_lock);
    ajm_job job = session.job;
    bool owner = owns(a[0]), full = a[2] == job.span[AJM_ARENA].size;
    bool ok = !session.ticket && session.instance && job.span[AJM_ARENA].size &&
              a[1] == job.span[AJM_ARENA].addr && (uint32_t)a[3] == 40;
    job.span[AJM_ERROR_BUF] = (ajm_span){ a[4], 32 };
    job.span[AJM_TICKET] = (ajm_span){ a[5], 4 };
    uint32_t result = 0;
    if (ok && owner && full && unchanged(&job) && store_id(a[5], &session.ticket)) {
        session.job = job;
        session.polled = false;
        session.collected = 0;
    } else if (ok && job.baseline && ((owner && !a[2]) || (!owner && (uint32_t)a[0] == UINT32_MAX && full))) {
        uint32_t invalid = UINT32_MAX;
        ok = unchanged(&job) && rl_orbis_write(a[5], &invalid, sizeof invalid);
        result = owner ? 0x80930005 : 0x80930002;
    } else {
        ok = false;
    }
    return finish(ok, "sceAjmBatchStartBuffer", "expected original unchanged single-job arena and buffers", result);
}

static bool publish(ajm_job *job)
{
    uint32_t result[8] = { little(job->status), little(job->detail) };
    if (job->decode) {
        const uint8_t cfg[] = { 0xfe, 0x70, 7, 0xf0 };
        int16_t pcm[1024];
        if (!session.decoder)
            session.decoder = rl_atrac9_open(cfg, sizeof cfg);
        if (rl_atrac9_decode(session.decoder, job->input, 256, pcm, 1024) != 1024)
            return false;
        if (RL_HOST_BE)
            for (unsigned i = 0; i < 1024; ++i)
                pcm[i] = (int16_t)__builtin_bswap16((uint16_t)pcm[i]);
        ajm_span first = job->span[AJM_PCM], second = job->span[AJM_PCM2];
        if (!rl_orbis_write(first.addr, pcm, first.size) ||
            (second.size && !rl_orbis_write(second.addr, (uint8_t *)pcm + first.size, second.size)))
            return false;
        result[0] = little(0x18);
        result[2] = little(256);
        result[3] = little(2048);
        session.samples += 1024;
        result[4] = little(session.samples);
        result[6] = little(4);
    }
    if (!rl_orbis_write(job->span[AJM_RESULT].addr, result, job->decode ? sizeof result : 8))
        return false;
    session.configured = true;
    session.ready = job->baseline || (job->decode && !job->span[AJM_PCM2].size && session.samples == 1024);
    session.collected = session.ticket;
    session.ticket = 0;
    *job = (ajm_job){0};
    return true;
}

static bool bad_initial_ticket(uint32_t id)
{
    return id == UINT32_MAX && session.instance && session.flags == 0x409 && !session.configured &&
           !session.job.span[AJM_ARENA].size;
}

static bool wait_job(const uint64_t *a, uint64_t *result)
{
    uint32_t id = (uint32_t)a[1], timeout = (uint32_t)a[2];
    if (!owns(a[0]) || !id || !a[3] || !rl_orbis_guest_accessible(a[3], 32, RL_VM_W))
        return false;
    if (!timeout && (id == session.collected || bad_initial_ticket(id))) {
        *result = 0x80930004;
        return true;
    }
    if (id != session.ticket)
        return false;
    ajm_job *job = &session.job;
    job->span[AJM_ERROR_BUF] = (ajm_span){ a[3], 32 };
    if (!unchanged(job))
        return false;
    if (!timeout && (!session.polled || job->busy_poll)) {
        job->busy_poll = false;
        session.polled = true;
        *result = 0x8093000f;
        return true;
    }
    return timeout == 250 && session.polled && publish(job);
}

uint64_t rl_orbis_ajm_ps4(rl_orbis_call *k, const char *name)
{
    pthread_mutex_lock(&ps4_lock);
    if (!strcmp(name, "sceAjmBatchCancel"))
        return finish(owns(k->a[0]) && bad_initial_ticket((uint32_t)k->a[1]), name,
                      "unsupported PS4 cancellation or ticket", 0x80930004);
    uint64_t result = 0;
    bool ok = !strcmp(name, "sceAjmBatchWait") ? wait_job(k->a, &result) : setup(name, k->a, &result);
    return finish(ok, name, "unsupported PS4 ATRAC9 lifecycle, ticket, buffers or stream", result);
}
