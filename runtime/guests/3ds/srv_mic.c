/**
 * @file srv_mic.c
 * @brief 3dbrew MIC Services and MIC Shared Memory. Sample time is in
 * ARM11 ticks (16 times the MIC clock), delivered at display boundaries.
 * Capture requires explicit host opt-in. The disconnected input is silent;
 * power off returns all ones. Gain and clamp read back without codec effects.
 */
#include "ctrsvc.h"
#include "services.h"
#include <relift/audio.h>
#include <stdlib.h>
#include <string.h>

typedef struct microphone {
    ctr_session *owner;
    ctr_memblock *block;
    ctr_event *event;
    rl_audio_input *input;
    uint32_t size, base, end, cursor, period, remainder;
    uint8_t format, gain;
    bool power, clamp, running, loop;
} microphone;

static microphone m;

static void stop(void)
{
    rl_audio_input_close(m.input);
    m.input = NULL;
    m.running = false;
}

static void unmap(void)
{
    stop();
    if (m.block)
        ctr_obj_unref(&m.block->o);
    m.block = NULL;
}

void ctr_mic_close(void)
{
    unmap();
    if (m.event)
        ctr_obj_unref(&m.event->o);
    m = (microphone){0};
}

static void drop(ctr_obj *o)
{
    if ((ctr_session *)o == m.owner)
        ctr_mic_close();
}

bool ctr_mic_attach(ctr_session *s)
{
    if (m.owner)
        return false;
    m.owner = s;
    s->o.drop = drop;
    return true;
}

static void capture(void)
{
    if (!m.power) {
        rl_audio_input_close(m.input);
        m.input = NULL;
    } else if (m.running && !m.input) {
        const char *opt = getenv("RELIFT_3DS_MIC");
        if (opt && !strcmp(opt, "true"))
            m.input = rl_audio_input_open();
    }
}

static bool store(uint32_t offset, const void *bytes, uint32_t n)
{
    ctr_memblock *owner = m.block->has_shm ? m.block : m.block->backing;
    if (!owner || !owner->has_shm || offset > m.size || n > m.size - offset ||
        m.block->backing_offset > owner->size || m.size > owner->size - m.block->backing_offset)
        return false;
    uint32_t pos = m.block->backing_offset + offset;
    if (owner->private_map)
        return owner->mapped && rl_vm_kernel_write_checked(&ctr_p.vm, owner->mapped + pos, bytes, n) == 0;
    memcpy(owner->shm.host + pos, bytes, n);
    return true;
}

static bool publish(void)
{
    uint32_t le = rl_guest_order32(m.cursor);
    return store(m.size - 4, &le, 4);
}

void ctr_mic_tick(uint64_t ticks)
{
    if (ctr_p.exiting || !m.running)
        return;
    ticks += m.remainder;
    uint64_t samples = ticks / m.period;
    m.remainder = ticks % m.period;
    if (!samples)
        return;
    unsigned width = 1 + (m.format & 1);
    while (samples) {
        uint32_t count = (m.end - m.cursor) / width;
        if (count > 256)
            count = 256;
        if (count > samples)
            count = (uint32_t)samples;
        int16_t pcm[256] = {0};
        uint8_t data[512];
        if (m.input)
            rl_audio_input_read(m.input, (uint32_t)(CTR_TICK_HZ / m.period), pcm, count);
        for (uint32_t i = 0; i < count; i++) {
            uint16_t v = m.power ? (uint16_t)pcm[i] ^ (m.format < 2 ? 0x8000 : 0) : 0xffff;
            if (width == 2)
                data[2 * i] = (uint8_t)v;
            data[width * i + width - 1] = (uint8_t)(v >> 8);
        }
        if (!store(m.cursor, data, count * width))
            goto fault;
        m.cursor += count * width;
        samples -= count;
        if (m.cursor == m.end) {
            if (!m.loop) {
                stop();
                break;
            }
            m.cursor = m.base;
        }
    }
    if (!publish())
        goto fault;
    if (m.event)
        ctr_event_signal(m.event);
    return;
fault:
    stop();
    ctr_process_exit(rl_stop_code(NULL, "3ds", "mic:u: recording window no longer writable"));
}

static int map(ctr_call *k)
{
    if (k->cmd[0] != 0x10042 || k->cmd[2] || k->r.handle_count != 1 || k->r.handles[0]->kind != CTR_K_MEMBLOCK)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    if (m.block)
        return ctr_reply(k, CTR_INVALID_COMBINATION, 1);
    ctr_memblock *b = (ctr_memblock *)k->r.handles[0];
    uint32_t size = k->cmd[1];
    if (size <= 4 || size > b->size)
        return ctr_reply(k, CTR_INVALID_SIZE, 1);
    if (!(b->other_perm & CTR_PERM_W) || (!b->has_shm && !b->backing))
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    m.size = size;
    m.block = b;
    ctr_obj_ref(&b->o);
    m.cursor = 0;
    if (!publish()) {
        unmap();
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    }
    return ctr_reply(k, CTR_OK, 1);
}

static int start(ctr_call *k)
{
    uint32_t *p = k->cmd;
    if (p[0] != 0x30140 || !m.block || m.running)
        return ctr_reply(k, CTR_INVALID_COMBINATION, 1);
    uint8_t format = (uint8_t)p[1], rate = (uint8_t)p[2];
    if (format > 3 || rate > 3)
        return ctr_reply(k, CTR_INVALID_ENUM, 1);
    if (!p[4] || (p[4] & format & 1) || p[3] > m.size - 4 || p[4] > m.size - 4 - p[3])
        return ctr_reply(k, CTR_INVALID_SIZE, 1);
    m.format = format;
    m.period = 8192 * (1u + rate);
    m.base = m.cursor = p[3];
    m.end = m.base + p[4];
    m.loop = (uint8_t)p[5] != 0;
    m.remainder = 0;
    if (!publish())
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    m.running = true;
    capture();
    return ctr_reply(k, CTR_OK, 1);
}

static int control(ctr_call *k)
{
    unsigned id = k->r.id;
    bool set = id == 4 || id == 8 || id == 10 || id == 13;
    if (k->cmd[0] != ((id << 16) | (set ? 64u : 0u)))
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    uint8_t v = (uint8_t)k->cmd[1];
    switch (id) {
    case 2: unmap(); break;
    case 4:
        if (v > 3)
            return ctr_reply(k, CTR_INVALID_ENUM, 1);
        m.period = 8192 * (1u + v);
        m.remainder = 0;
        break;
    case 5: stop(); break;
    case 6: k->cmd[2] = m.running; break;
    case 7: {
        if (!m.event)
            m.event = ctr_event_new(CTR_RESET_ONESHOT);
        if (!m.event)
            return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
        ctr_obj *o = &m.event->o;
        return ctr_reply_handles(k, CTR_OK, 1, &o, 1);
    }
    case 8: m.gain = v; break;
    case 9: k->cmd[2] = m.gain; break;
    case 10: m.power = v != 0; capture(); break;
    case 11: k->cmd[2] = m.power; break;
    case 13: m.clamp = v != 0; break;
    case 14: k->cmd[2] = m.clamp; break;
    default: return ctr_reply(k, CTR_WRONG_ARG, 1);
    }
    return ctr_reply(k, CTR_OK, set || id == 2 || id == 5 ? 1 : 2);
}

/// coverage:region 3ds/ipc kind=entries prefix=mic:u:
static const ctr_cmd commands[] = {
    { 0x0001, "MapSharedMem", map },
    { 0x0002, "UnmapSharedMem", control },
    { 0x0003, "StartSampling", start },
    { 0x0004, "AdjustSampling", control },
    { 0x0005, "StopSampling", control },
    { 0x0006, "IsSampling", control },
    { 0x0007, "GetEventHandle", control },
    { 0x0008, "SetGain", control },
    { 0x0009, "GetGain", control },
    { 0x000A, "SetPower", control },
    { 0x000B, "GetPower", control },
    { 0x000D, "SetClamp", control },
    { 0x000E, "GetClamp", control },
};
/// coverage:end

CTR_SERVICE_TABLE(mic, commands)

/// coverage: 3ds/ipc mic:u:*
const ctr_service ctr_srv_mic = { "mic:u", mic_handle, mic_name };
