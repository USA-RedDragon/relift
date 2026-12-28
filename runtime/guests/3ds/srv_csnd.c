/**
 * @file srv_csnd.c
 * @brief Older sound service (3dbrew CSND Shared Memory; libctru csndPlaySound).
 * Clients share channels 8..31 (Azahar CSND_SND::AcquireSoundChannels).
 * The session that starts a channel owns its teardown. Schedule a first 160-frame block
 * on start, then catch up at each LCD tick. This is not cycle-accurate CSND.
 */
#include "ctrsvc.h"
#include "services.h"
#include "gsp.h"
#include <relift/audio.h>
#include <stdlib.h>
#include <string.h>

#define CHANNEL_MASK 0xFFFFFF00u

typedef struct channel {
    bool playing;
    uint16_t predictor;
    uint8_t step, loop_step, duty;
    uint16_t loop_predictor;
    bool reload, high, ready;
    int16_t current;
    uint32_t flags, volumes, pa[2], size[2], pos, block;
    uint64_t phase;
} channel;

static channel channels[32];
typedef struct sound_client {
    ctr_memblock *shared;
    ctr_mutex *mutex;
    uint32_t limit, info, capture_info, direct, mask;
} sound_client;

static sound_client *owners[32], *leased[2];
static rl_audio_out *out;
static uint64_t remainder;

static void reset(void)
{
    memset(channels, 0, sizeof channels);
    memset(owners, 0, sizeof owners);
    rl_audio_close(out);
    out = NULL;
    remainder = 0;
}

void ctr_csnd_close(void)
{
    reset();
    leased[0] = leased[1] = NULL;
}

/** @brief Drop the session buffers, not the playing voices.
 * Azahar 004fe74d073ca02a7cbc146871a9fbbf158de6ec,
 * src/core/hle/service/csnd/csnd_snd.cpp:601:
 * "Channels keep playing and stay acquired, as in real hardware."
 */
static void shutdown_client(sound_client *client)
{
    if (client->shared) {
        ctr_obj_unref(&client->shared->o);
        ctr_obj_unref(&client->mutex->o);
        client->shared = NULL;
        client->mutex = NULL;
    }
}

static void disconnect(ctr_obj *o)
{
    sound_client *client = ((ctr_session *)o)->state;
    shutdown_client(client);
    for (unsigned i = 0; i < 2; ++i)
        if (leased[i] == client)
            leased[i] = NULL;
    bool remaining = false;
    for (unsigned i = 8; i < 32; ++i) {
        if (owners[i] == client) {
            channels[i] = (channel){0};
            owners[i] = NULL;
        }
        remaining |= owners[i] != NULL;
    }
    if (!remaining)
        reset();
    free(client);
}

/** @brief 3dbrew CSND:Initialize, 0x00010140: size and four offsets;
 * reply includes "Mutex handle" and "Shared memory block handle" (0x04000000).
 */
static int initialize(ctr_call *k)
{
    uint32_t *p = k->cmd;
    sound_client *client = k->s->state;
    if ((client && client->shared) || p[0] != 0x10140 || p[1] > 0x20000 || p[2] > 0x10000 ||
        p[2] < 32 || (p[2] & 31) || p[3] > p[1] || p[4] > p[1] || p[5] > p[1] ||
        p[2] + 8 > p[3] || p[3] + 24 * 12 > p[4] || p[4] + 16 > p[5] || p[5] + 60 > p[1])
        return ctr_reply(k, CTR_INVALID_SIZE, 1);
    if (!client) {
        client = calloc(1, sizeof *client);
        if (!client)
            return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
        k->s->state = client;
        k->s->o.drop = disconnect;
    }
    ctr_mutex *mutex = ctr_obj_new(CTR_K_MUTEX, sizeof *mutex);
    if (!mutex)
        return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
    ctr_memblock *shared = ctr_memblock_kernel((p[1] + CTR_PAGE - 1) & ~(CTR_PAGE - 1), 3, 3);
    if (!shared) {
        ctr_obj_unref(&mutex->o);
        return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
    }
    uint32_t lock = 0, memory = 0;
    uint32_t result = ctr_handle_add(&mutex->o, &lock);
    if (result == CTR_OK)
        result = ctr_handle_add(&shared->o, &memory);
    if (result != CTR_OK) {
        if (lock)
            ctr_handle_close(lock);
        ctr_obj_unref(&mutex->o);
        ctr_obj_unref(&shared->o);
        return ctr_reply(k, result, 1);
    }
    client->shared = shared;
    client->mutex = mutex;
    client->limit = p[2];
    client->info = p[3];
    client->capture_info = p[4];
    client->direct = p[5];
    p[0] = ctr_ipc_header(1, 1, 3);
    p[1] = CTR_OK;
    p[2] = 0x4000000;
    p[3] = lock;
    p[4] = memory;
    return 0;
}

static int control(ctr_call *k)
{
    sound_client *client = k->s->state;
    if (k->cmd[0] != (uint32_t)k->r.id << 16)
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    if (k->r.id == 2) {
        if (client)
            shutdown_client(client);
        return ctr_reply(k, CTR_OK, 1);
    }
    if (!client || !client->shared)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    if (k->r.id == 5) {
        client->mask = CHANNEL_MASK;
        k->cmd[2] = client->mask;
        return ctr_reply(k, CTR_OK, 2);
    }
    if (k->r.id == 6)
        client->mask = 0;
    else
        reset();
    return ctr_reply(k, CTR_OK, 1);
}

/** @brief 3dbrew CSND:AcquireCapUnit and ReleaseCapUnit. Reservations
 * are distinct from playback channel allocation and capture list commands. */
static int capture_unit(ctr_call *k)
{
    sound_client *client = k->s->state;
    if (!client || !client->shared)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    if (k->cmd[0] == 0x70000) {
        for (unsigned i = 0; i < 2; ++i) {
            if (leased[i])
                continue;
            leased[i] = client;
            k->cmd[2] = i;
            return ctr_reply(k, CTR_OK, 2);
        }
        return ctr_reply(k, CTR_LIMIT, 1);
    }
    if (k->cmd[0] != 0x80040 || k->cmd[1] >= 2 || leased[k->cmd[1]] != client)
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    leased[k->cmd[1]] = NULL;
    return ctr_reply(k, CTR_OK, 1);
}

static int cache(ctr_call *k)
{
    if (k->cmd[0] != ctr_ipc_header(k->r.id, 2, 2) || k->cmd[3] ||
        k->r.handle_count != 1 || k->r.handles[0] != &ctr_p.o)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    if (!ctr_linear_range(k->cmd[1], k->cmd[2]))
        return ctr_reply(k, CTR_INVALID_POINTER, 1);
    return ctr_reply(k, CTR_OK, 1);
}

static bool running(void)
{
    for (unsigned i = 8; i < 32; i++)
        if (channels[i].playing)
            return true;
    return false;
}

/** @brief IMA/DVI quantizer, low nibble first. CSND Shared Memory commands B-D
 * select the starting state and optional restart at each second block. */
static int16_t ima(channel *c, unsigned code)
{
    static const uint16_t steps[] = {
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
        34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
        157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544,
        598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707,
        1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
        5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635,
        13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
    };
    int scale = steps[c->step];
    int delta = scale / 8;
    for (unsigned bit = 0; bit < 3; bit++)
        if (code & (1u << bit))
            delta += scale >> (2 - bit);
    int value = (int16_t)c->predictor + ((code & 8) ? -delta : delta);
    int magnitude = code & 7;
    int index = c->step + (magnitude < 4 ? -1 : 2 * (magnitude - 3));
    c->step = index < 0 ? 0 : index > 88 ? 88 : (uint8_t)index;
    c->predictor = (uint16_t)(value < -32767 ? -32767 : value > 32767 ? 32767 : value);
    return (int16_t)c->predictor;
}

static const char *fetch(channel *c, unsigned codec)
{
    if (codec == 3) {
        if (c - channels > 13)
            return "unsupported PSG noise or channel";
        unsigned high = ((c->duty + 1) & 7) * 4;
        c->current = c->pos >= 32 - high ? 32767 : -32767;
        c->ready = true;
        return NULL;
    }
    unsigned width = codec == 1 ? 2 : 1;
    uint64_t pa = (uint64_t)c->pa[c->block] + c->pos;
    uint32_t va = ctr_gsp_to_virt((uint32_t)pa);
    uint8_t bytes[2];
    if (pa + width > UINT64_C(0x100000000) || !va || (uint64_t)c->pos + width > c->size[c->block] ||
        !ctr_read(va, bytes, width))
        return "invalid sample buffer";
    if (codec == 2) {
        if (c->step > 88)
            return "invalid IMA step index";
        c->current = ima(c, c->high ? bytes[0] >> 4 : bytes[0] & 15);
    } else {
        c->current = width == 1 ? (int8_t)bytes[0] * 256 : (int16_t)(bytes[0] | bytes[1] << 8);
    }
    c->ready = true;
    return NULL;
}

static void advance(channel *c, unsigned codec, unsigned loop)
{
    c->ready = false;
    if (codec == 3) {
        c->pos = (c->pos + 1) & 31;
        return;
    }
    if (codec == 2) {
        c->high = !c->high;
        if (c->high)
            return;
    }
    c->pos += codec == 1 ? 2 : 1;
    if (c->pos < c->size[c->block])
        return;
    if (loop == 2) {
        c->playing = false;
        return;
    }
    c->block = 1;
    c->pos = 0;
    if (codec == 2 && c->reload) {
        c->predictor = c->loop_predictor;
        c->step = c->loop_step;
    }
}

static const char *sample(channel *c, int32_t *left, int32_t *right)
{
    unsigned codec = (c->flags >> 12) & 3;
    unsigned loop = (c->flags >> 10) & 3;
    unsigned timer = c->flags >> 16;
    if (timer < 0x42 || (codec != 3 && loop != 1 && loop != 2) || (c->flags & 0x40))
        return "unsupported timer, codec, loop or interpolation";
    uint64_t period = (uint64_t)timer * 32728;
    for (;;) {
        if (!c->ready) {
            const char *error = fetch(c, codec);
            if (error)
                return error;
        }
        if (c->phase < period)
            break;
        c->phase -= period;
        advance(c, codec, loop);
        if (!c->playing)
            return NULL;
    }
    *left += c->current * (int32_t)(c->volumes & 65535) / 32768;
    *right += c->current * (int32_t)(c->volumes >> 16) / 32768;
    c->phase += 0x3FEC3FC;
    if (c->phase >= period) {
        c->phase -= period;
        advance(c, codec, loop);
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
    if (ctr_p.exiting || !running())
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

static void status(const sound_client *client, uint32_t mem)
{
    for (unsigned i = 8; i < 32; i++) {
        const channel *c = &channels[i];
        uint32_t addr = mem + client->info + (i - 8) * 12;
        uint8_t playing = c->playing;
        uint8_t state[] = {(uint8_t)c->predictor, (uint8_t)(c->predictor >> 8), c->step};
        ctr_write(addr, &playing, 1);
        ctr_write(addr + 4, state, sizeof state);
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (leased[i] != client)
            continue;
        uint32_t addr = mem + client->capture_info + 8 * i;
        uint8_t idle = 0;
        ctr_write(addr, &idle, 1);
        ctr_write32(addr + 4, 0);
    }
}

static const char *command(sound_client *client, uint32_t mem, uint32_t a, unsigned id)
{
    if (id == 0x300) {
        status(client, mem);
        return NULL;
    }
    uint32_t flags = ctr_read32(a + 8), param = ctr_read32(a + 12);
    unsigned index = flags & 31;
    if (!(client->mask & (1u << index)))
        return "unallocated sound channel";
    channel *c = &channels[index];
    if (!owners[index] || id == 14 || id == 15 || (id <= 1 && param && !c->playing))
        owners[index] = client;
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
    case 7:
        c->duty = param & 7;
        if ((c->flags & 0x3000) == 0x3000)
            c->ready = false;
        break;
    case 8: c->flags = (c->flags & 65535) | param << 16; break;
    case 9: c->volumes = param; break;
    case 11:
        c->predictor = (uint16_t)param;
        c->step = ctr_read32(a + 16) & 0x7f;
        c->reload = false;
        c->loop_step = 0;
        c->loop_predictor = 0;
        break;
    case 12:
        c->loop_predictor = (uint16_t)param;
        c->loop_step = ctr_read32(a + 16) & 0x7f;
        c->reload = true;
        break;
    case 13: c->reload = param != 0; break;
    case 16: return "PSG noise sequence is not proven";
    case 15:
        if (index > 13)
            return "PSG square requires channel 8 through 13";
        *c = (channel){.flags = (flags & 0xffff4000) | 0x3000, .playing = (flags & 0x4000) != 0,
                       .volumes = param, .duty = ctr_read32(a + 20) & 7};
        break;
    case 14: {
        channel old = *c;
        *c = (channel){ .flags = flags, .playing = (flags & 0x4000) != 0, .volumes = param,
                        .pa = { ctr_read32(a + 20), ctr_read32(a + 24) },
                        .size = { ctr_read32(a + 28), ctr_read32(a + 28) } };
        if ((flags & 0x3000) == 0x2000) {
            c->predictor = old.predictor;
            c->step = old.step;
            c->loop_step = old.loop_step;
            c->loop_predictor = old.loop_predictor;
            c->reload = old.reload;
        }
        status(client, mem);
        break;
    }
    default: return "unimplemented sound command";
    }
    return NULL;
}

static int execute(ctr_call *k)
{
    sound_client *client = k->s->state;
    ctr_memblock *shared = client ? client->shared : NULL;
    if (!shared || !shared->mapped || !client->mask || k->r.normal != 1)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    uint32_t mem = shared->mapped, first = k->cmd[1], off = first;
    if (!ctr_mem_ok(mem, shared->size, true))
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    bool active = running();
    for (unsigned i = 0;; i++) {
        if (off >= client->limit || off % 32 || i >= client->limit / 32)
            return ctr_unsupported(k, "bad sound command link 0x%x", off);
        uint32_t header = ctr_read32(mem + off);
        const char *error = command(client, mem, mem + off, header >> 16);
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
