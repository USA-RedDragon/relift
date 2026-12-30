enum { AUDIO2_PORTS = 64, AUDIO2_PAD_SPEAKER = 3, AUDIO2_OBJECT = 0x100 };
#define AUDIO2_INVALID UINT32_C(0x80268001)
#define AUDIO2_BUSY UINT32_C(0x80268007)

typedef struct {
    uint64_t handle, owner;
    uint32_t type, format;
    float gain;
    double projection[2];
    bool pending;
    double *samples;
} audio2_port;

static struct {
    rl_audio_out *out, *pad;
    rl_audio_clock clock;
    uint64_t users[2], speaker, submitted, peripheral_until;
    uint32_t next[2], count[2];
    bool waiting, silent;
    audio2_port ports[AUDIO2_PORTS];
    double mix[2 * MAX_FRAMES];
    int16_t pcm[2 * MAX_FRAMES];
} audio2;
static uint64_t audio2_epoch;

static bool audio2_load(uint64_t addr, void *dst, size_t size)
{
    return audio2_access(addr, size, RL_VM_R) && rl_orbis_read(addr, dst, size);
}

static _Noreturn void audio2_refuse(const rl_orbis_call *k, const char *api, const char *reason)
{
    rl_orbis_stop_import_args(k->a, "orbis-audioout2", api, reason);
}

static _Noreturn void audio2_refuse_locked(const rl_orbis_call *k, const char *api, const char *reason)
{
    pthread_mutex_unlock(&audio2_lock);
    audio2_refuse(k, api, reason);
}

static void audio2_require(const rl_orbis_call *k, const char *api, atomic_bool *warned)
{
    if (!rl_orbis_local_control(api))
        rl_orbis_stop_import_args(k->a, "orbis-import-abi", api, "import is not implemented without the exact local control");
    if (!atomic_load(&audio2_initialized) || RL_HOST_BE)
        audio2_refuse(k, api, "uninitialized or unsupported host byte order");
    if (!atomic_exchange(warned, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: LOCAL ONLY; stereo host model, no spatial rendering", api);
}

#define AUDIO2_CONTROL()                         \
    const char *api = &__func__[2];              \
    static atomic_bool warned;                   \
    audio2_require(k, api, &warned)

static uint64_t audio2_unlock(uint32_t result)
{
    pthread_mutex_unlock(&audio2_lock);
    return result;
}

static audio2_port *audio2_find(uint64_t handle)
{
    for (unsigned i = 0; i < AUDIO2_PORTS; ++i)
        if (audio2.ports[i].owner && audio2.ports[i].handle == handle)
            return &audio2.ports[i];
    return NULL;
}

static bool audio2_is_user(uint64_t handle)
{
    return handle && (handle == audio2.users[0] || handle == audio2.users[1]);
}

static void audio2_reset_locked(void)
{
    ++audio2_epoch;
    rl_audio_out *out = audio2.out, *pad = audio2.pad;
    for (unsigned i = 0; i < AUDIO2_PORTS; ++i)
        free(audio2.ports[i].samples);
    memset(&audio2, 0, sizeof audio2);
    audio2_frames = 0;
    audio2_measured = false;
    audio2_limit[0] = audio2_limit[1] = 0;
    atomic_store(&audio2_initialized, false);
    pthread_mutex_unlock(&audio2_lock);
    rl_audio_close(out);
    rl_audio_close(pad);
}

typedef struct {
    uint32_t id, padding;
    uint64_t value, size;
} audio2_attribute;

_Static_assert(sizeof(audio2_attribute) == 24, "AudioOut2 attribute stride");

uint64_t h_sceAudioOut2ContextSetAttributes(rl_orbis_call *k)
{
    AUDIO2_CONTROL();
    uint32_t count = (uint32_t)k->a[2];
    pthread_mutex_lock(&audio2_lock);
    if (k->a[0] || !audio2_frames || count > 64)
        audio2_refuse_locked(k, api, "unsupported context or count");
    audio2_attribute rows[64];
    if (!audio2_load(k->a[1], rows, count ? count * sizeof *rows : 1))
        return audio2_unlock(AUDIO2_INVALID);
    bool invalid = false;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t id = rows[i].id;
        const uint64_t ptr = rows[i].value, size = rows[i].size;
        if (!id || id == 3 || id == 4 || id == 0x100 || id == UINT32_MAX || (id == 2 && (!ptr || !size))) {
            invalid = true;
            continue;
        }
        if (id == 1 && !ptr && !size)
            continue;
        if ((id == 1 || id == 2) && (size == 1 || size == 4 || size == 8) && audio2_access(ptr, size, RL_VM_R))
            continue;
        audio2_refuse_locked(k, api, "unsupported context attribute id, width or value pointer");
    }
    return audio2_unlock(invalid ? AUDIO2_INVALID : 0);
}

uint64_t h_sceAudioOut2UserCreate(rl_orbis_call *k)
{
    if (!k->a[0] && !k->a[1] && rl_orbis_is_ps5() && atomic_load(&audio2_initialized))
        return AUDIO2_INVALID;
    AUDIO2_CONTROL();
    uint32_t user = (uint32_t)k->a[0];
    if (user != 1 && user != 255)
        audio2_refuse(k, api, "unsupported user selector");
    pthread_mutex_lock(&audio2_lock);
    uint64_t *slot = &audio2.users[user == 255];
    if (*slot || !audio2_access(k->a[1], sizeof *slot, RL_VM_W))
        audio2_refuse_locked(k, api, "duplicate user or unwritable output");
    uint64_t handle = rl_orbis_kernel_alloc(64);
    const uint64_t object[8] = {handle, 0, handle};
    if (!handle || !audio2_store(handle, object, sizeof object) || !audio2_store(k->a[1], &handle, sizeof handle))
        audio2_refuse_locked(k, api, "user handle unavailable");
    *slot = handle;
    return audio2_unlock(0);
}

uint64_t h_sceAudioOut2UserDestroy(rl_orbis_call *k)
{
    if (!k->a[0] && rl_orbis_is_ps5() && atomic_load(&audio2_initialized))
        return UINT32_C(0x80268010);
    AUDIO2_CONTROL();
    pthread_mutex_lock(&audio2_lock);
    uint64_t handle = k->a[0];
    if (!audio2_is_user(handle))
        audio2_refuse_locked(k, api, "unknown user handle");
    if (audio2.waiting)
        return audio2_unlock(AUDIO2_BUSY);
    for (unsigned i = 0; i < AUDIO2_PORTS; ++i)
        if (audio2.ports[i].owner == handle)
            return audio2_unlock(AUDIO2_BUSY);
    audio2.users[handle == audio2.users[1]] = 0;
    return audio2_unlock(0);
}

uint64_t h_sceAudioOut2GetSpeakerInfo(rl_orbis_call *k)
{
    AUDIO2_CONTROL();
    const uint32_t info[20] = {0, 3, 0, 0, 30, 65506};
    if ((uint32_t)k->a[1] > 1 || !audio2_store(k->a[0], info, sizeof info))
        audio2_refuse(k, api, "unsupported flag or output");
    return 0;
}

static _Noreturn void audio2_speaker_field(const char *field, const char *kind)
{
    rl_orbis_stop("orbis-audioout2", "sceAudioOut2SpeakerArrayCreate: field=%s class=%s", field, kind);
}

static const char *audio2_scalar_class(uint64_t value)
{
    return !value ? "zero" : value <= UINT16_MAX ? "small" : "large";
}

static uint64_t audio2_speaker_create(rl_orbis_call *k)
{
    const char *api = "sceAudioOut2SpeakerArrayCreate";
    static atomic_bool warned;
    audio2_require(k, api, &warned);
    uint64_t p[8];
    if (!audio2_load(k->a[1], p, sizeof p))
        audio2_speaker_field("descriptor", k->a[1] ? "unreadable" : "null");
    uint32_t count = (uint32_t)p[1], padding = (uint32_t)(p[1] >> 40);
    uint8_t spatial = (uint8_t)(p[1] >> 32);
    if (count != 2)
        audio2_speaker_field("count", audio2_scalar_class(count));
    if (spatial)
        audio2_speaker_field("spatial", audio2_scalar_class(spatial));
    if (padding)
        audio2_speaker_field("padding", audio2_scalar_class(padding));
    if (p[3] != 0xad40)
        audio2_speaker_field("size", audio2_scalar_class(p[3]));
    if (!audio2_access(p[2], p[3], RL_VM_RW))
        audio2_speaker_field("work", p[2] ? "not-writable" : "null");
    if ((uint32_t)p[4])
        audio2_speaker_field("correction", audio2_scalar_class((uint32_t)p[4]));
    bool payload = (p[4] >> 32) || p[5] || p[6] || p[7];
    if ((p[0] || payload) && !audio2_access(p[0], count * 3 * sizeof(float), RL_VM_R))
        audio2_speaker_field("positions", p[0] ? "unreadable" : "null");
    static atomic_bool payload_warned;
    if (payload && !atomic_exchange(&payload_warned, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: nonzero type 0 correction payload ignored by local stereo model", api);
    pthread_mutex_lock(&audio2_lock);
    uint64_t handle = p[2];
    const uint64_t out = k->a[0];
    if (!audio2_frames || audio2.speaker || (out < handle ? handle - out < 8 : out - handle < p[3]) ||
        !audio2_store(out, &handle, sizeof handle))
        audio2_refuse_locked(k, api, "context is absent, array already exists or handle overlaps its work buffer");
    audio2.speaker = handle;
    return audio2_unlock(0);
}

uint64_t h_sceAudioOut2SpeakerArrayDestroy(rl_orbis_call *k)
{
    AUDIO2_CONTROL();
    pthread_mutex_lock(&audio2_lock);
    if (!audio2.speaker || audio2.speaker != k->a[0])
        audio2_refuse_locked(k, api, "unknown speaker array");
    audio2.speaker = 0;
    return audio2_unlock(0);
}

uint64_t h_sceAudioOut2Set3DLatency(rl_orbis_call *k)
{
    AUDIO2_CONTROL();
    uint64_t user = k->a[0], output = k->a[1];
    if ((user != 0 && user != 1 && user != 255) || output > UINT32_MAX || (user == 1 && k->a[2] > 1000000))
        audio2_refuse(k, api, "unsupported user, output or latency selector");
    return output > 2 || (user == 255 && !output) ? AUDIO2_INVALID : 0;
}

static bool audio2_peripheral(uint32_t type)
{
    return type == AUDIO2_PAD_SPEAKER || type == 4 || type == 6;
}

uint64_t h_sceAudioOut2PortCreate(rl_orbis_call *k)
{
    AUDIO2_CONTROL();
    uint32_t p[16] = {0};
    uint32_t type;
    if (!audio2_load(k->a[1], &type, sizeof type))
        audio2_refuse(k, api, "unreadable port type");
    const bool object = type == AUDIO2_OBJECT;
    if (!audio2_load(k->a[1], p, object ? 56 : sizeof p) || p[0] != type || !audio2_access(k->a[2], 8, RL_VM_W))
        audio2_refuse(k, api, "unreadable or changed parameters, or unwritable output");
    const uint32_t tail[10] = {0};
    const bool stereo = !type && (p[1] == 0x200 || p[1] == 0x201 || p[1] == 0x800) && p[3] == 2;
    const bool extended = ((object || audio2_peripheral(type)) && p[1] == 0x100 && !p[3]) ||
                          (type == 6 && p[1] == 0x200 && !p[3]);
    if ((!stereo && !extended) || p[2] != AUDIO_RATE || memcmp(p + 6, tail, sizeof tail))
        audio2_refuse(k, api, "unsupported port type, format, rate, flags or reserved fields");
    uint64_t user = p[4] | (uint64_t)p[5] << 32;
    pthread_mutex_lock(&audio2_lock);
    if (k->a[0] || !audio2_frames || !audio2_is_user(user))
        audio2_refuse_locked(k, api, "unsupported context or user handle");
    if (audio2_measured && object && user != audio2.users[1])
        audio2_refuse_locked(k, api, "object and ambisonic ports require the measured user selector");
    if (audio2_measured && audio2_peripheral(type))
        audio2_refuse_locked(k, api, "controller speaker, personal audio and vibration ports are not modeled");
    if (audio2.waiting)
        return audio2_unlock(AUDIO2_BUSY);
    audio2_port *port = NULL;
    for (unsigned i = 0; i < AUDIO2_PORTS; ++i)
        if (!audio2.ports[i].owner) {
            port = &audio2.ports[i];
            break;
        }
    if (!port || audio2.count[object] >= audio2_limit[object] || audio2.next[object] >= UINT32_C(0x7fffffff))
        audio2_refuse_locked(k, api, "context port capacity reached");
    uint64_t handle = audio2.next[object] | (object ? UINT32_C(0x80000000) : 0);
    const bool strict = !audio2_measured && !audio2_peripheral(type);
    rl_audio_out *out = audio2.out;
    if (!out && !audio2_peripheral(type)) {
        const uint64_t epoch = audio2_epoch;
        audio2.waiting = true;
        pthread_mutex_unlock(&audio2_lock);
        pthread_once(&g_once, setup_ports);
        out = !strict && rl_audio_backend_current() == rl_audio_null_backend() ? rl_audio_open(AUDIO_RATE, 2) :
              sink_open(false, 2, strict);
        pthread_mutex_lock(&audio2_lock);
        if (audio2_epoch != epoch) {
            pthread_mutex_unlock(&audio2_lock);
            rl_audio_close(out);
            audio2_refuse(k, api, "audio reset during open");
        }
        audio2.waiting = false;
        if (!out)
            audio2_refuse_locked(k, api, "could not allocate host audio stream");
    }
    double *samples = calloc(2 * audio2_frames, sizeof *samples);
    if (!samples || !audio2_store(k->a[2], &handle, sizeof handle)) {
        bool close_out = !audio2.out;
        pthread_mutex_unlock(&audio2_lock);
        free(samples);
        if (close_out)
            rl_audio_close(out);
        audio2_refuse(k, api, "unavailable PCM queue or unwritable port handle");
    }
    if (out && !audio2.out) {
        audio2.out = out;
        audio2.clock = (rl_audio_clock){.rate = AUDIO_RATE, .device = MAX_FRAMES};
        audio2.silent = false;
    }
    *port = (audio2_port){ .handle = handle, .owner = user, .type = type, .format = p[1],
                           .gain = 1.0f, .projection = {1.0, 1.0}, .samples = samples };
    ++audio2.next[object];
    ++audio2.count[object];
    return audio2_unlock(0);
}

uint64_t h_sceAudioOut2PortGetState(rl_orbis_call *k)
{
    AUDIO2_CONTROL();
    uint8_t state[64] = {0x81, 0, 2, 0, 255, 255, 5};
    pthread_mutex_lock(&audio2_lock);
    const audio2_port *port = audio2_find(k->a[0]);
    if (port && audio2_peripheral(port->type))
        memset(state, 0, sizeof state);
    if (!port || !audio2_store(k->a[1], state, sizeof state))
        audio2_refuse_locked(k, api, "unknown port or unwritable state");
    return audio2_unlock(0);
}

static bool audio2_read_pcm(audio2_port *port, uint64_t addr)
{
    const unsigned stride = port->format == 0x800 ? 32 : port->format == 0x200 ? 8 : 4;
    if (!audio2_access(addr, (size_t)audio2_frames * stride, RL_VM_R))
        return false;
    for (unsigned base = 0; base < audio2_frames; base += 64) {
        union { float f[64 * 8]; int16_t s[64 * 2]; } in;
        const unsigned frames = audio2_frames - base < 64 ? audio2_frames - base : 64;
        if (!audio2_load(addr + base * stride, &in, frames * stride))
            return false;
        for (unsigned i = 0; i < frames; ++i) {
            for (unsigned ch = 0; ch < 2; ++ch) {
                double value;
                if (port->format == 0x100) {
                    value = (double)in.f[i] * UNITY;
                } else if (stride == 32) {
                    const float *v = in.f + 8 * i;
                    value = ((double)v[ch] + 0.5 * ((double)v[2] + v[4 + ch] + v[6 + ch])) * UNITY;
                } else {
                    value = stride == 8 ? (double)in.f[2 * i + ch] * UNITY : in.s[2 * i + ch];
                }
                port->samples[2 * (base + i) + ch] = isfinite(value) ? value : 0;
            }
        }
    }
    return true;
}

uint64_t h_sceAudioOut2PortSetAttributes(rl_orbis_call *k)
{
    AUDIO2_CONTROL();
    audio2_attribute attr[16];
    uint64_t pcm = 0;
    uint32_t count = (uint32_t)k->a[2];
    if (count > 16 || !audio2_load(k->a[1], attr, count ? count * sizeof *attr : 1))
        audio2_refuse(k, api, "oversized or unreadable attribute list");
    pthread_mutex_lock(&audio2_lock);
    audio2_port *port = audio2_find(k->a[0]);
    if (!count && port && audio2_measured && port->format == 0x800 && !port->pending && !audio2.waiting)
        return audio2_unlock(AUDIO2_INVALID);
    if (k->a[0] == UINT64_MAX && count == 1 && !attr[0].id && attr[0].size == 8 &&
        audio2_load(attr[0].value, &pcm, sizeof pcm) && !pcm)
        return audio2_unlock(AUDIO2_INVALID);
    if (!count)
        audio2_refuse_locked(k, api, "unverified empty attribute list");
    if (!port)
        audio2_refuse_locked(k, api, "unknown port");
    if (audio2.waiting)
        return audio2_unlock(AUDIO2_BUSY);
    float gain = port->gain;
    double projection[2] = {port->projection[0], port->projection[1]};
    bool selected = false, spread_set = false;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t id = attr[i].id;
        const uint64_t ptr = attr[i].value, size = attr[i].size;
        if (id == 0 && size == 8 && !pcm && audio2_load(ptr, &pcm, 8)) {
            if (!pcm)
                return audio2_unlock(AUDIO2_INVALID);
            continue;
        }
        if (id == 1 && size == 4 && audio2_load(ptr, &gain, 4) && isfinite(gain) && gain >= 0 && gain <= 1)
            continue;
        float spread;
        if (id == 4 && port->type == AUDIO2_OBJECT && !spread_set && size == 4 && audio2_load(ptr, &spread, 4) && spread == 0) {
            spread_set = true;
            continue;
        }
        if (id == 8) {
            uint32_t component;
            if (port->type != AUDIO2_OBJECT || selected || size != 4 || !audio2_load(ptr, &component, 4))
                audio2_refuse_locked(k, api, "ambisonic attributes are not modeled for this port or shape");
            if (component == UINT32_MAX) {
                projection[0] = projection[1] = 1.0;
            } else {
                const bool fuma = component < 64;
                if (!rl_audio_ambisonic_stereo(fuma ? component : component - 64, fuma, projection))
                    audio2_refuse_locked(k, api, "ambisonic component cannot be projected");
            }
            selected = true;
            continue;
        }
        audio2_refuse_locked(k, api, "unsupported port attribute id, width or value");
    }
    if (pcm) {
        if (port->pending || !audio2_read_pcm(port, pcm))
            audio2_refuse_locked(k, api, "unsubmitted grain or unreadable PCM");
        port->pending = true;
    }
    memcpy(port->projection, projection, sizeof projection);
    port->gain = gain;
    return audio2_unlock(0);
}

static void audio2_wait(const rl_orbis_call *k, const char *api, uint32_t lead, bool wait_peripheral)
{
    const uint64_t epoch = audio2_epoch, start = rl_menu_game_clock_ns();
    const uint64_t budget = audio2.out && !audio2.silent ? rl_pacing_audio_drain_budget(audio2.out, AUDIO_RATE, 0) : 0;
    for (;;) {
        uint32_t queued = audio2.silent ? 0 : rl_audio_queued(audio2.out);
        uint64_t now = rl_menu_game_clock_ns();
        uint64_t consumed = queued < audio2.submitted ? audio2.submitted - queued : 0;
        uint64_t played = rl_audio_clock_played(&audio2.clock, consumed, now);
        bool drained = played >= audio2.submitted || audio2.submitted - played <= lead;
        if (drained && (!wait_peripheral || now >= audio2.peripheral_until))
            return;
        if (!drained && !audio2.silent && now - start >= budget) {
            audio2.silent = true;
            rl_log(RL_LOG_WARN, "orbis-audioout2", "host PCM queue did not drain; pacing silently until the stream reopens");
        }
        audio2.waiting = true;
        pthread_mutex_unlock(&audio2_lock);
        rl_sleep_ns(250000);
        pthread_mutex_lock(&audio2_lock);
        if (audio2_epoch != epoch)
            audio2_refuse_locked(k, api, "audio reset during wait");
        audio2.waiting = false;
    }
}

static void audio2_write_pad(const rl_orbis_call *k, const char *api, bool allow_discard)
{
    static atomic_bool warned;
    if (!atomic_exchange(&warned, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "AudioOut2PadSpeaker: LOCAL ONLY; routing port type 3 to the controller speaker");
    if (!audio2.pad) {
        pthread_once(&g_once, setup_ports);
        audio2.pad = sink_open(true, 2, false);
        if (!audio2.pad)
            audio2_refuse_locked(k, api, "cannot allocate controller speaker worker");
    }
    memset(audio2.mix, 0, audio2_frames * sizeof *audio2.mix);
    for (unsigned i = 0; i < AUDIO2_PORTS; ++i) {
        const audio2_port *port = &audio2.ports[i];
        if (port->pending && port->type == AUDIO2_PAD_SPEAKER)
            for (unsigned j = 0; j < audio2_frames; ++j)
                audio2.mix[j] += port->samples[2 * j] * port->gain;
    }
    for (unsigned j = 0; j < audio2_frames; ++j)
        audio2.pcm[2 * j] = audio2.pcm[2 * j + 1] = pcm_sample(audio2.mix[j], UNITY);
    if (!sink_request(audio2.pad, SINK_WRITE, audio2.pcm, audio2_frames) && !allow_discard)
        audio2_refuse_locked(k, api, "port type 3 controller speaker unavailable or stalled");
}

static uint64_t audio2_push(rl_orbis_call *k)
{
    const char *api = "sceAudioOut2ContextPush";
    static atomic_bool warned;
    audio2_require(k, api, &warned);
    pthread_mutex_lock(&audio2_lock);
    if (audio2.waiting)
        return audio2_unlock(AUDIO2_BUSY);
    if (k->a[0] || !audio2_frames || !(audio2.count[0] || audio2.count[1]) || (uint32_t)k->a[1] > 1)
        audio2_refuse_locked(k, api, "unknown context, missing port or invalid blocking flag");
    bool peripheral = false, audible = false, speaker = false;
    const char *discard = "AudioOut2DiscardPeripheral";
    static atomic_bool warned_type[7];
    for (unsigned i = 0; i < AUDIO2_PORTS; ++i) {
        const audio2_port *port = &audio2.ports[i];
        if (!port->owner || !port->pending)
            continue;
        if (!audio2_peripheral(port->type)) {
            audible = true;
            continue;
        }
        peripheral = true;
        if (port->type == AUDIO2_PAD_SPEAKER && rl_orbis_local_control("AudioOut2PadSpeaker")) {
            speaker = true;
            continue;
        }
        if (!rl_orbis_local_control(discard)) {
            const uint32_t type = port->type;
            pthread_mutex_unlock(&audio2_lock);
            rl_orbis_stop("orbis-audioout2", "%s: no output device for port type %u (RELIFT_ORBIS_ASSUME=%s)", api, type, discard);
        }
        if (!atomic_exchange(&warned_type[port->type], true))
            rl_log(RL_LOG_WARN, "orbis-assume", "%s: PCM for port type %u is clock-paced and discarded, not played", discard, port->type);
    }
    audio2_wait(k, api, audio2_frames, peripheral);
    if (peripheral) {
        const uint64_t duration = (UINT64_C(1000000000) * audio2_frames + AUDIO_RATE - 1) / AUDIO_RATE;
        audio2.peripheral_until = rl_menu_game_clock_ns() + duration;
    }
    if (speaker)
        audio2_write_pad(k, api, rl_orbis_local_control(discard));
    memset(audio2.mix, 0, 2 * audio2_frames * sizeof *audio2.mix);
    for (unsigned i = 0; i < AUDIO2_PORTS; ++i) {
        audio2_port *port = &audio2.ports[i];
        if (!port->owner || !port->pending)
            continue;
        if (!audio2_peripheral(port->type))
            for (unsigned j = 0; j < 2 * audio2_frames; ++j)
                audio2.mix[j] += port->samples[j] * port->gain * port->projection[j % 2];
        port->pending = false;
    }
    if (audio2.out && (audible || !peripheral)) {
        for (unsigned i = 0; i < 2 * audio2_frames; ++i)
            audio2.pcm[i] = pcm_sample(audio2.mix[i], UNITY);
        if (!audio2.silent)
            rl_audio_write(audio2.out, audio2.pcm, audio2_frames);
        if (!audio2.submitted) {
            rl_audio_pause(audio2.out, false);
            rl_audio_clock_run(&audio2.clock, true, 0, rl_menu_game_clock_ns());
        }
        audio2.submitted += audio2_frames;
    }
    if (peripheral)
        audio2_wait(k, api, audio2_frames, true);
    return audio2_unlock(0);
}

uint64_t h_sceAudioOut2ContextAdvance(rl_orbis_call *k)
{
    AUDIO2_CONTROL();
    pthread_mutex_lock(&audio2_lock);
    if (audio2.waiting)
        return audio2_unlock(AUDIO2_BUSY);
    if (k->a[0] || !audio2_frames || !(audio2.count[0] || audio2.count[1]))
        audio2_refuse_locked(k, api, "unknown context or missing port");
    audio2_wait(k, api, 0, true);
    return audio2_unlock(0);
}

uint64_t h_sceAudioOut2PortDestroy(rl_orbis_call *k)
{
    AUDIO2_CONTROL();
    pthread_mutex_lock(&audio2_lock);
    if (audio2.waiting)
        return audio2_unlock(AUDIO2_BUSY);
    audio2_port *port = audio2_find(k->a[0]);
    if (!port && k->a[0] == UINT64_MAX)
        return audio2_unlock(AUDIO2_INVALID);
    if (!port && k->a[0] >= UINT32_C(0x80000000) && k->a[0] - UINT32_C(0x80000000) < audio2.next[1])
        return audio2_unlock(UINT32_C(0x80268009));
    if (!port || port->pending)
        audio2_refuse_locked(k, api, "unknown port or unsubmitted PCM");
    const bool last = audio2.count[0] + audio2.count[1] == 1;
    if (last)
        audio2_wait(k, api, 0, true);
    --audio2.count[port->type == AUDIO2_OBJECT];
    free(port->samples);
    *port = (audio2_port){0};
    if (!last)
        return audio2_unlock(0);
    rl_audio_out *out = audio2.out, *pad = audio2.pad;
    audio2.out = audio2.pad = NULL;
    audio2.submitted = 0;
    audio2.peripheral_until = 0;
    pthread_mutex_unlock(&audio2_lock);
    rl_audio_close(out);
    rl_audio_close(pad);
    return 0;
}

uint64_t h_sceAudioOut2ContextDestroy(rl_orbis_call *k)
{
    AUDIO2_CONTROL();
    pthread_mutex_lock(&audio2_lock);
    if (audio2.waiting)
        return audio2_unlock(AUDIO2_BUSY);
    if (k->a[0] || !audio2_frames || audio2.count[0] || audio2.count[1])
        audio2_refuse_locked(k, api, "unknown or busy context");
    audio2_frames = 0;
    audio2_measured = false;
    audio2_limit[0] = audio2_limit[1] = 0;
    return audio2_unlock(0);
}

#undef AUDIO2_CONTROL
