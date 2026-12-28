/**
 * @file srv_csnd.c
 * @brief Older sound service (3dbrew CSND Shared Memory; libctru csndPlaySound).
 * Assume channels 8..31 for the application. Schedule a first 160-frame block
 * on start, then catch up at each LCD tick. This is not cycle-accurate CSND.
 */
#include "ctrsvc.h"
#include "services.h"
#include "gsp.h"
#include <relift/audio.h>
#include <string.h>

#define CHANNEL_MASK 0xFFFFFF00u

typedef struct channel {
    bool playing;
    uint16_t predictor;
    uint8_t step;
    uint32_t flags, volumes, pa[2], size[2], pos, block;
    uint64_t phase;
} channel;

static channel channels[32];
static ctr_memblock *shared;
static uint32_t limit, info, capture_info;
static bool acquired;
static bool leased[2];
static rl_audio_out *out;
static uint64_t remainder;

static void reset(void)
{
    memset(channels, 0, sizeof channels);
    rl_audio_close(out);
    out = NULL;
    remainder = 0;
}

void ctr_csnd_close(void)
{
    reset();
    if (shared)
        ctr_obj_unref(&shared->o);
    shared = NULL;
    leased[0] = leased[1] = false;
    acquired = false;
}

static int initialize(ctr_call *k)
{
    uint32_t *p = k->cmd;
    if (shared || p[0] != 0x10140 || p[1] > 0x20000 || p[2] > 0x10000 || p[2] < 32 || (p[2] & 31) ||
        p[3] > p[1] || p[4] > p[1] || p[5] > p[1] || p[2] + 8 > p[3] || p[3] + 384 > p[4] ||
        p[4] + 16 > p[5] || p[5] + 60 > p[1])
        return ctr_reply(k, CTR_INVALID_SIZE, 1);
    ctr_mutex *mutex = ctr_obj_new(CTR_K_MUTEX, sizeof *mutex);
    if (!mutex)
        return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
    shared = ctr_memblock_kernel((p[1] + CTR_PAGE - 1) & ~(CTR_PAGE - 1), 3, 3);
    if (!shared) {
        ctr_obj_unref(&mutex->o);
        return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
    }
    uint32_t lock = 0, memory = 0;
    uint32_t result = ctr_handle_add(&mutex->o, &lock);
    ctr_obj_unref(&mutex->o);
    if (result == CTR_OK)
        result = ctr_handle_add(&shared->o, &memory);
    if (result != CTR_OK) {
        if (lock)
            ctr_handle_close(lock);
        ctr_csnd_close();
        return ctr_reply(k, result, 1);
    }
    limit = p[2];
    info = p[3];
    capture_info = p[4];
    p[0] = ctr_ipc_header(1, 1, 3);
    p[1] = CTR_OK;
    p[2] = 0x4000000;
    p[3] = lock;
    p[4] = memory;
    return 0;
}

static int control(ctr_call *k)
{
    if (!shared)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    if (k->r.id == 5) {
        acquired = true;
        k->cmd[2] = CHANNEL_MASK;
        return ctr_reply(k, CTR_OK, 2);
    }
    if (k->r.id == 2)
        ctr_csnd_close();
    else {
        reset();
        if (k->r.id == 6)
            acquired = false;
    }
    return ctr_reply(k, CTR_OK, 1);
}

/** @brief 3dbrew CSND:AcquireCapUnit and ReleaseCapUnit. Reservations
 * are distinct from playback channel allocation and capture list commands. */
static int capture_unit(ctr_call *k)
{
    if (!shared)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    if (k->cmd[0] == 0x70000) {
        for (unsigned i = 0; i < 2; ++i) {
            if (leased[i])
                continue;
            leased[i] = true;
            k->cmd[2] = i;
            return ctr_reply(k, CTR_OK, 2);
        }
        return ctr_reply(k, CTR_LIMIT, 1);
    }
    if (k->cmd[0] != 0x80040 || k->cmd[1] >= 2 || !leased[k->cmd[1]])
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    leased[k->cmd[1]] = false;
    return ctr_reply(k, CTR_OK, 1);
}

static int cache(ctr_call *k)
{
    if (k->r.handle_count != 1 || k->r.handles[0] != &ctr_p.o)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    if (k->r.normal != 2 || !ctr_mem_ok(k->cmd[1], k->cmd[2], false))
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    return ctr_reply(k, CTR_OK, 1);
}

static bool running(void)
{
    for (unsigned i = 8; i < 32; i++)
        if (channels[i].playing)
            return true;
    return false;
}

static const char *sample(channel *c, int32_t *left, int32_t *right)
{
    unsigned width = 1 + ((c->flags >> 12) & 3);
    unsigned loop = (c->flags >> 10) & 3;
    unsigned timer = c->flags >> 16;
    if (timer < 0x42 || width > 2 || (loop != 1 && loop != 2) || (c->flags & 0x40))
        return "unsupported timer, codec, loop or interpolation";
    uint64_t pa = (uint64_t)c->pa[c->block] + c->pos;
    uint32_t va = ctr_gsp_to_virt((uint32_t)pa);
    uint8_t bytes[2];
    if (pa > UINT32_MAX || !va || (uint64_t)c->pos + width > c->size[c->block] || !ctr_read(va, bytes, width))
        return "invalid PCM buffer";
    int32_t x = width == 1 ? (int8_t)bytes[0] * 256 : (int16_t)(bytes[0] | bytes[1] << 8);
    *left += x * (int32_t)(c->volumes & 65535) / 32768;
    *right += x * (int32_t)(c->volumes >> 16) / 32768;
    uint64_t period = (uint64_t)timer * 32728;
    c->phase += 0x3FEC3FC;
    while (c->phase >= period) {
        c->phase -= period;
        if ((uint64_t)c->pos + width < c->size[c->block]) {
            c->pos += width;
        } else if (loop == 1) {
            c->block = 1;
            c->pos = 0;
        } else {
            c->playing = false;
            break;
        }
    }
    return NULL;
}

static const char *render(void)
{
    int16_t pcm[320];
    for (unsigned i = 0; i < 160; i++) {
        int32_t sum[2] = { 0 };
        for (unsigned j = 8; j < 32; j++) {
            if (!channels[j].playing)
                continue;
            const char *error = sample(&channels[j], &sum[0], &sum[1]);
            if (error)
                return error;
        }
        for (unsigned j = 0; j < 2; j++)
            pcm[i * 2 + j] = sum[j] > 32767 ? 32767 : sum[j] < -32768 ? -32768 : (int16_t)sum[j];
    }
    if (!out) {
        out = rl_audio_open(32728, 2);
        if (!out)
            return "cannot open audio output";
        rl_audio_pause(out, false);
    }
    rl_audio_write(out, pcm, 160);
    return NULL;
}

void ctr_csnd_tick(uint64_t ticks)
{
    if (!running())
        return;
    remainder += ticks * 32728;
    while (running() && remainder >= 160 * CTR_TICK_HZ) {
        remainder -= 160 * CTR_TICK_HZ;
        const char *error = render();
        if (error) {
            ctr_process_exit(rl_stop_code(NULL, "3ds", "csnd:SND: %s", error));
            return;
        }
    }
}

static void status(uint32_t mem)
{
    for (unsigned i = 8; i < 32; i++) {
        const channel *c = &channels[i];
        uint32_t addr = mem + info + (i - 8) * 12;
        uint8_t playing = c->playing;
        uint8_t state[] = {(uint8_t)c->predictor, (uint8_t)(c->predictor >> 8), c->step};
        ctr_write(addr, &playing, 1);
        ctr_write(addr + 4, state, sizeof state);
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (!leased[i])
            continue;
        uint32_t addr = mem + capture_info + 8 * i;
        uint8_t idle = 0;
        ctr_write(addr, &idle, 1);
        ctr_write32(addr + 4, 0);
    }
}

static const char *command(uint32_t mem, uint32_t a, unsigned id)
{
    if (id == 0x300) {
        status(mem);
        return NULL;
    }
    uint32_t flags = ctr_read32(a + 8), param = ctr_read32(a + 12);
    unsigned index = flags & 31;
    if (index < 8)
        return "unallocated sound channel";
    channel *c = &channels[index];
    switch (id) {
    case 0:
        if (!param)
            *c = (channel){ 0 };
        else
            c->playing = true;
        break;
    case 1: c->playing = param != 0; break;
    case 2: c->flags = (c->flags & ~0x3000u) | (param & 3) << 12; break;
    case 3:
    case 10:
        c->pa[id == 3] = param;
        c->size[id == 3] = ctr_read32(a + 16);
        break;
    case 4: c->flags = (c->flags & ~0xC00u) | (param & 3) << 10; break;
    case 8: c->flags = (c->flags & 65535) | param << 16; break;
    case 9: c->volumes = param; break;
    case 11:
        c->predictor = (uint16_t)param;
        c->step = ctr_read32(a + 16) & 0x7f;
        break;
    case 14:
        *c = (channel){ .flags = flags, .playing = (flags & 0x4000) != 0, .volumes = param,
                        .pa = { ctr_read32(a + 20), ctr_read32(a + 24) },
                        .size = { ctr_read32(a + 28), ctr_read32(a + 28) } };
        status(mem);
        break;
    default: return "unimplemented sound command";
    }
    return NULL;
}

static int execute(ctr_call *k)
{
    if (!shared || !shared->mapped || !acquired || k->r.normal != 1)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    uint32_t mem = shared->mapped, first = k->cmd[1], off = first;
    if (!ctr_mem_ok(mem, shared->size, true))
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    bool active = running();
    for (unsigned i = 0;; i++) {
        if (off >= limit || off % 32 || i >= limit / 32)
            return ctr_unsupported(k, "bad sound command link 0x%x", off);
        uint32_t header = ctr_read32(mem + off);
        const char *error = command(mem, mem + off, header >> 16);
        if (error)
            return ctr_unsupported(k, "command 0x%x: %s", header >> 16, error);
        off = header & 65535;
        if (off == 65535)
            break;
    }
    if (!active && running()) {
        remainder = 0;
        const char *error = render();
        if (error)
            return ctr_unsupported(k, "%s", error);
    }
    uint8_t done = 1;
    ctr_write(mem + first + 4, &done, 1);
    return ctr_reply(k, CTR_OK, 1);
}

/// coverage:region 3ds/ipc kind=entries prefix=csnd:SND:
static const ctr_cmd commands[] = {
    { 0x0001, "Initialize", initialize },
    { 0x0002, "Shutdown", control },
    { 0x0003, "ExecuteCommands", execute },
    { 0x0005, "AcquireSoundChannels", control },
    { 0x0006, "ReleaseSoundChannels", control },
    { 0x0007, "AcquireCapUnit", capture_unit },
    { 0x0008, "ReleaseCapUnit", capture_unit },
    { 0x0009, "FlushDataCache", cache },
    { 0x000A, "StoreDataCache", cache },
    { 0x000B, "InvalidateDataCache", cache },
    { 0x000C, "Reset", control },
};
/// coverage:end

CTR_SERVICE_TABLE(csnd, commands)

/// coverage: 3ds/ipc csnd:SND:*
const ctr_service ctr_srv_csnd = { "csnd:SND", csnd_handle, csnd_name };
