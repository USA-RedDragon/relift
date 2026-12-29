#include "hle_handlers.h"
#include "orbis_int.h"
#include <stdlib.h>
#include <string.h>

/** @brief PS5 offline voice control plane. obSCEne de5efc40 GT02/07/13/14 establishes the
 * startup and topology probes. AnyPS5 7d93647d documents the remaining ABI shapes.
 * No audio device, codec, host thread or peer is created. */
enum {
    VOICE_PORTS = 128,
    VOICE_NOT_INIT = 0x804e0801u, VOICE_INITIALIZED = 0x804e0802u,
    VOICE_BAD_PORT = 0x804e0804u, VOICE_BAD_ARG = 0x804e0805u,
    VOICE_BAD_ARENA = 0x804e0806u, VOICE_NOT_FOUND = 0x804e0807u,
    VOICE_EXHAUSTED = 0x804e0808u, VOICE_NEVER_STARTED = 0x804e080au,
    VOICE_RUNNING = 0x804e080bu,
};

typedef struct voice_port {
    bool used;
    uint32_t type, bitrate, frame, capacity;
    uint64_t edges[2];
} voice_port;

typedef struct voice_service {
    uint32_t application, next;
    bool initialized, started, ever_started, warned_start, warned_callback;
    voice_port ports[VOICE_PORTS];
} voice_service;

static pthread_mutex_t voice_lock = PTHREAD_MUTEX_INITIALIZER;
static voice_service voice;

void rl_orbis_voice_reset(void)
{
    pthread_mutex_lock(&voice_lock);
    voice = (voice_service){ 0 };
    pthread_mutex_unlock(&voice_lock);
}

static bool offline_assumption(void)
{
    static const char token[] = "voice-offline";
    const char *p = getenv("RELIFT_ORBIS_ASSUME");
    while (p && *p) {
        const char *end = strchr(p, ',');
        const size_t n = end ? (size_t)(end - p) : strlen(p);
        if (n == sizeof token - 1 && !memcmp(p, token, n))
            return true;
        p = end ? end + 1 : NULL;
    }
    return false;
}

static bool voice_read(uint64_t addr, void *out, size_t size)
{
    return rl_orbis_guest_accessible(addr, size, RL_VM_R) && rl_orbis_read(addr, out, size);
}

static bool voice_write(uint64_t addr, const void *value, size_t size)
{
    return rl_orbis_guest_accessible(addr, size, RL_VM_W) && rl_orbis_write(addr, value, size);
}

static uint32_t voice_init(const rl_orbis_call *k, const char *name)
{
    struct { uint32_t app, pad; uint64_t callback, user, reserved[2]; } arg;
    if (voice.initialized)
        return VOICE_INITIALIZED;
    if ((uint32_t)k->a[1] != 100 || !voice_read(k->a[0], &arg, sizeof arg))
        return VOICE_BAD_ARG;
    if (arg.app != 4 && arg.app != 0x08000000 && arg.app != 0x10000000 && arg.app != 0x20000000)
        return VOICE_BAD_ARG;
    if (arg.callback) {
        if (!offline_assumption())
            rl_orbis_stop("orbis-voice", "%s: callbacks are not supported offline (RELIFT_ORBIS_ASSUME=voice-offline)", name);
        if (!voice.warned_callback) {
            rl_log(RL_LOG_WARN, "orbis-voice", "%s: assuming offline Init with callback delivery disabled", name);
            voice.warned_callback = true;
        }
    }
    voice.application = arg.app;
    voice.initialized = true;
    return 0;
}

static uint32_t voice_start(const rl_orbis_call *k)
{
    struct { uint64_t arena; uint32_t size, reserved[5]; } arg;
    if (!voice.initialized && !offline_assumption())
        return VOICE_NOT_INIT;
    if (!voice_read(k->a[0], &arg, sizeof arg) || !arg.arena)
        return VOICE_BAD_ARG;
    if (voice.started)
        return 0;
    uint32_t expected = voice.application >= 0x10000000 ? 0x40000 : 0xc0000;
    if (voice.initialized ? arg.size != expected : arg.size != 0x40000 && arg.size != 0xc0000)
        return VOICE_BAD_ARENA;
    if (!rl_orbis_guest_accessible(arg.arena, arg.size, RL_VM_R | RL_VM_W))
        return VOICE_BAD_ARG;
    if (!offline_assumption())
        rl_orbis_stop("orbis-voice", "sceVoiceStart: valid-arena startup is not verified (RELIFT_ORBIS_ASSUME=voice-offline)");
    if (!voice.initialized && !voice.warned_start) {
        rl_log(RL_LOG_WARN, "orbis-voice", "sceVoiceStart: assuming offline startup without observed Init");
        voice.warned_start = true;
    }
    voice.started = voice.ever_started = true;
    return 0;
}

static uint32_t codec_frame(uint32_t bitrate, uint32_t *period)
{
    static const struct { uint16_t bitrate, bytes, ms; } codec[] = {
        { 3850, 20, 40 }, { 4650, 24, 40 }, { 5700, 15, 20 }, { 7300, 19, 20 },
        { 11800, 15, 10 }, { 12200, 16, 10 }, { 14400, 27, 15 }, { 16000, 20, 10 }, { 22533, 43, 15 },
    };
    for (size_t i = 0; i < sizeof codec / sizeof *codec; ++i)
        if (bitrate == codec[i].bitrate) {
            *period = codec[i].ms;
            return codec[i].bytes;
        }
    return 0;
}

static uint32_t voice_create(const rl_orbis_call *k)
{
    uint32_t id = 255;
    if (!k->a[1] || !voice_write(k->a[0], &id, sizeof id))
        return VOICE_BAD_ARG;
    struct { uint32_t type; uint16_t threshold, mute; uint32_t gain, format[3]; } arg;
    if (!voice_read(k->a[1], &arg, sizeof arg) || arg.type > 5)
        return VOICE_BAD_ARG;
    voice_port port = { .used = true, .type = arg.type };
    bool pcm = arg.type == 1 || arg.type == 3;
    bool encoded = arg.type == 2 || arg.type == 4;
    if (pcm) {
        if (arg.format[1] || arg.format[2] != 16000 || arg.format[0] < 1024 || arg.format[0] > 64512)
            return VOICE_BAD_ARG;
        port.capacity = arg.format[0] & ~511u;
        if (arg.type == 1 && arg.threshold > port.capacity / 32)
            return VOICE_EXHAUSTED;
    } else if (encoded) {
        uint32_t period;
        port.bitrate = arg.format[0];
        port.frame = codec_frame(port.bitrate, &period);
        if (!port.frame)
            return VOICE_BAD_ARG;
        if (arg.type == 2 && arg.threshold > (2048 / port.frame) * period)
            return VOICE_EXHAUSTED;
    } else if (arg.type == 0 ? arg.format[1] != 0 : arg.format[1] != 2 && arg.format[1] != 14) {
        return VOICE_BAD_ARG;
    }
    unsigned same = 0, pcm_ports = 0, pcm_bytes = 0;
    for (unsigned i = 0; i < VOICE_PORTS; ++i) {
        const voice_port *other = &voice.ports[i];
        if (!other->used)
            continue;
        same += other->type == arg.type;
        if (other->type == 1 || other->type == 3) {
            ++pcm_ports;
            pcm_bytes += other->capacity * 2;
        }
    }
    if (pcm) {
        unsigned limit = voice.application == 4 ? 128 : voice.application == 0x08000000 ? 30 : 14;
        unsigned capacity = voice.application < 0x10000000 ? 0x80000 : voice.application == 0x10000000 ? 0x5000 : 0x10000;
        if (pcm_ports >= limit || pcm_bytes + port.capacity * 2 > capacity)
            return VOICE_EXHAUSTED;
    } else {
        unsigned limit = encoded ? (voice.application == 4 ? 0 : arg.type == 4 ? 4 : voice.application == 0x20000000 ? 7 : 15) :
                                   (arg.type == 5 && voice.application == 4 ? 5 : 4);
        if (same >= limit)
            return VOICE_EXHAUSTED;
    }
    for (unsigned n = 0; n < VOICE_PORTS; ++n) {
        id = (voice.next + n) % VOICE_PORTS;
        if (voice.ports[id].used)
            continue;
        if (!voice_write(k->a[0], &id, sizeof id))
            return VOICE_BAD_ARG;
        voice.ports[id] = port;
        voice.next = (id + 1) % VOICE_PORTS;
        return 0;
    }
    return VOICE_EXHAUSTED;
}

static uint32_t voice_info(const rl_orbis_call *k, const voice_port *port)
{
    uint64_t addr = k->a[1];
    if (!addr || addr > UINT64_MAX - 32)
        return VOICE_BAD_ARG;
    if (!voice.ever_started) {
        const uint8_t zero[32] = { 0 };
        return voice_write(addr, zero, sizeof zero) ? VOICE_NEVER_STARTED : VOICE_BAD_ARG;
    }
    uint32_t head[] = { port->type, 1 };
    uint32_t sizes[] = { 0, port->bitrate ? port->frame : 2 };
    if (!rl_orbis_guest_accessible(addr, sizeof head, RL_VM_W) ||
        !rl_orbis_guest_accessible(addr + 16, sizeof sizes, RL_VM_W))
        return VOICE_BAD_ARG;
    return voice_write(addr, head, sizeof head) && voice_write(addr + 16, sizes, sizeof sizes) ? 0 : VOICE_BAD_ARG;
}

typedef enum voice_op {
    INIT, INIT_HQ, START, STOP, END, THREADS, CREATE, CONNECT, DISCONNECT, DELETE, BITRATE, INFO, READ, WRITE,
} voice_op;

static uint32_t voice_dispatch(voice_op op, const rl_orbis_call *k)
{
    if (op == INIT || op == INIT_HQ)
        return voice_init(k, op == INIT ? "sceVoiceInit" : "sceVoiceInitHQ");
    if (op == START)
        return voice_start(k);
    if (!voice.initialized && !((op == STOP || op == END) && voice.ever_started))
        return VOICE_NOT_INIT;
    if (op == STOP) {
        voice.started = false;
        return 0;
    }
    if (op == END) {
        voice = (voice_service){ .warned_start = voice.warned_start, .warned_callback = voice.warned_callback };
        return 0;
    }
    if (op == THREADS) {
        uint32_t arg[12];
        if (!k->a[0])
            return VOICE_BAD_ARG;
        if (voice.started)
            return VOICE_RUNNING;
        if (!voice_read(k->a[0], arg, sizeof arg) || arg[0] > 1)
            return VOICE_BAD_ARG;
        if (arg[0])
            rl_orbis_stop("orbis-voice", "sceVoiceSetThreadsParams: explicit scheduling is not implemented");
        return 0;
    }
    if (op == CREATE)
        return voice_create(k);
    uint32_t id = (uint32_t)k->a[0];
    if (id >= VOICE_PORTS)
        return VOICE_BAD_PORT;
    voice_port *port = &voice.ports[id];
    if (!port->used)
        return VOICE_NOT_FOUND;
    if (op == DELETE) {
        uint64_t bit = UINT64_C(1) << (id % 64);
        for (unsigned i = 0; i < VOICE_PORTS; ++i)
            voice.ports[i].edges[id / 64] &= ~bit;
        *port = (voice_port){ 0 };
        return 0;
    }
    if (op == CONNECT || op == DISCONNECT) {
        uint32_t other = (uint32_t)k->a[1];
        if (other >= VOICE_PORTS)
            rl_orbis_stop("orbis-voice", "%s: output ID outside the documented range",
                          op == CONNECT ? "sceVoiceConnectIPortToOPort" : "sceVoiceDisconnectIPortFromOPort");
        uint64_t bit = UINT64_C(1) << (other % 64), *edges = &port->edges[other / 64];
        if (op == DISCONNECT) {
            if (!(*edges & bit))
                return VOICE_NOT_FOUND;
            *edges &= ~bit;
        } else {
            if (!voice.ports[other].used || port->type >= 3 || voice.ports[other].type < 3)
                rl_orbis_stop("orbis-voice", "sceVoiceConnectIPortToOPort: expected an existing input and output");
            *edges |= bit;
        }
        return 0;
    }
    if (op == BITRATE) {
        if (!k->a[1])
            return VOICE_BAD_ARG;
        if (!port->bitrate)
            return VOICE_NOT_FOUND;
        return voice_write(k->a[1], &port->bitrate, 4) ? 0 : VOICE_BAD_ARG;
    }
    if (op == INFO)
        return voice_info(k, port);
    if (!k->a[1] || !k->a[2])
        return VOICE_BAD_ARG;
    if ((op == READ) == (port->type < 3))
        rl_orbis_stop("orbis-voice", "%s: wrong port direction", op == READ ? "sceVoiceReadFromOPort" : "sceVoiceWriteToIPort");
    if (!offline_assumption())
        rl_orbis_stop("orbis-voice", "%s: audio transfer is not implemented (RELIFT_ORBIS_ASSUME=voice-offline)",
                      op == READ ? "sceVoiceReadFromOPort" : "sceVoiceWriteToIPort");
    const uint32_t zero = 0;
    return voice_write(k->a[2], &zero, sizeof zero) ? 0 : VOICE_BAD_ARG;
}

#define VOICE_HANDLER(name, op) \
    uint64_t h_sceVoice##name(rl_orbis_call *k) \
    { \
        pthread_mutex_lock(&voice_lock); \
        uint32_t rc = voice_dispatch(op, k); \
        pthread_mutex_unlock(&voice_lock); \
        return rc; \
    }
VOICE_HANDLER(Init, INIT)
VOICE_HANDLER(InitHQ, INIT_HQ)
VOICE_HANDLER(Start, START)
VOICE_HANDLER(Stop, STOP)
VOICE_HANDLER(End, END)
VOICE_HANDLER(SetThreadsParams, THREADS)
VOICE_HANDLER(CreatePort, CREATE)
VOICE_HANDLER(ConnectIPortToOPort, CONNECT)
VOICE_HANDLER(DisconnectIPortFromOPort, DISCONNECT)
VOICE_HANDLER(DeletePort, DELETE)
VOICE_HANDLER(GetBitRate, BITRATE)
VOICE_HANDLER(GetPortInfo, INFO)
VOICE_HANDLER(ReadFromOPort, READ)
VOICE_HANDLER(WriteToIPort, WRITE)
#undef VOICE_HANDLER
