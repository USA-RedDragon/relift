enum { AUDIO2_PORTS = 4, AUDIO2_FRAMES = 256 };
#define AUDIO2_INVALID UINT32_C(0x80268001)
#define AUDIO2_BUSY UINT32_C(0x80268007)

typedef struct {
    uint64_t handle, owner;
    uint32_t format;
    float gain;
    bool pending;
    double samples[AUDIO2_FRAMES * 2];
} audio2_port;

static struct {
    rl_audio_out *out;
    rl_audio_clock clock;
    uint64_t users[2], speaker, submitted, next_port;
    bool waiting, silent;
    audio2_port ports[AUDIO2_PORTS];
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
    rl_audio_out *out = audio2.out;
    memset(&audio2, 0, sizeof audio2);
    audio2_frames = 0;
    atomic_store(&audio2_initialized, false);
    pthread_mutex_unlock(&audio2_lock);
    rl_audio_close(out);
}

uint64_t h_sceAudioOut2ContextSetAttributes(rl_orbis_call *k)
{
    AUDIO2_CONTROL();
    uint32_t count = (uint32_t)k->a[2];
    pthread_mutex_lock(&audio2_lock);
    if (k->a[0] || !audio2_frames || count > 64)
        audio2_refuse_locked(k, api, "unsupported context or count");
    uint64_t rows[64][3];
    if (!audio2_load(k->a[1], rows, count ? count * sizeof *rows : 1))
        return audio2_unlock(AUDIO2_INVALID);
    bool invalid = false;
    for (unsigned i = 0; i < count; ++i) {
        const uint64_t id = rows[i][0], ptr = rows[i][1], size = rows[i][2];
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

static uint64_t audio2_speaker_create(rl_orbis_call *k)
{
    const char *api = "sceAudioOut2SpeakerArrayCreate";
    static atomic_bool warned;
    audio2_require(k, api, &warned);
    uint64_t p[8];
    if (!audio2_load(k->a[1], p, sizeof p) || p[0] || p[1] != 2 || p[3] != 0xad40 ||
        p[4] || p[5] || p[6] || p[7] || !audio2_access(p[2], p[3], RL_VM_RW))
        audio2_refuse(k, api, "unsupported two-speaker descriptor");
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

uint64_t h_sceAudioOut2PortCreate(rl_orbis_call *k)
{
    AUDIO2_CONTROL();
    uint32_t p[16], type;
    if (!audio2_load(k->a[1], &type, sizeof type))
        audio2_refuse(k, api, "unreadable port type");
    if (type == 0x100)
        audio2_refuse(k, api, "object and ambisonic ports are not modeled");
    if (type == 3 || type == 4 || type == 6)
        audio2_refuse(k, api, "controller speaker, personal audio and vibration ports are not modeled");
    if (!audio2_load(k->a[1], p, sizeof p) || !audio2_access(k->a[2], 8, RL_VM_W))
        audio2_refuse(k, api, "unreadable parameters or unwritable output");
    const uint32_t tail[10] = {0};
    if (p[0] || (p[1] != 0x200 && p[1] != 0x201 && p[1] != 0x800) || p[2] != AUDIO_RATE || p[3] != 2 ||
        memcmp(p + 6, tail, sizeof tail))
        audio2_refuse(k, api, "unsupported main port type, format, rate, flags or reserved fields");
    uint64_t user = p[4] | (uint64_t)p[5] << 32;
    pthread_mutex_lock(&audio2_lock);
    if (k->a[0] || !audio2_frames || !audio2_is_user(user))
        audio2_refuse_locked(k, api, "unsupported context or user handle");
    if (audio2.waiting)
        return audio2_unlock(AUDIO2_BUSY);
    audio2_port *port = NULL;
    for (unsigned i = 0; i < AUDIO2_PORTS; ++i)
        if (!audio2.ports[i].owner) {
            port = &audio2.ports[i];
            break;
        }
    if (!port || audio2.next_port >= UINT32_C(0x7fffffff))
        audio2_refuse_locked(k, api, "main port capacity reached");
    rl_audio_out *out = audio2.out;
    if (!out) {
        const uint64_t epoch = audio2_epoch;
        audio2.waiting = true;
        pthread_mutex_unlock(&audio2_lock);
        out = rl_audio_open(AUDIO_RATE, 2);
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
    if (!audio2_store(k->a[2], &audio2.next_port, sizeof audio2.next_port)) {
        bool close_out = !audio2.out;
        pthread_mutex_unlock(&audio2_lock);
        if (close_out)
            rl_audio_close(out);
        audio2_refuse(k, api, "unwritable port handle");
    }
    if (!audio2.out) {
        audio2.out = out;
        audio2.clock = (rl_audio_clock){.rate = AUDIO_RATE, .device = MAX_FRAMES};
        audio2.silent = false;
    }
    port->handle = audio2.next_port++;
    port->owner = user;
    port->format = p[1];
    port->gain = 1.0f;
    return audio2_unlock(0);
}

uint64_t h_sceAudioOut2PortGetState(rl_orbis_call *k)
{
    AUDIO2_CONTROL();
    const uint8_t state[64] = {0x81, 0, 2, 0, 255, 255, 5};
    pthread_mutex_lock(&audio2_lock);
    if (!audio2_find(k->a[0]) || !audio2_store(k->a[1], state, sizeof state))
        audio2_refuse_locked(k, api, "unknown port or unwritable state");
    return audio2_unlock(0);
}

static bool audio2_read_pcm(audio2_port *port, uint64_t addr)
{
    union { float f[AUDIO2_FRAMES * 8]; int16_t s[AUDIO2_FRAMES * 2]; } in;
    const unsigned stride = port->format == 0x800 ? 32 : port->format == 0x200 ? 8 : 4;
    if (!audio2_load(addr, &in, AUDIO2_FRAMES * stride))
        return false;
    for (unsigned i = 0; i < AUDIO2_FRAMES; ++i)
        for (unsigned ch = 0; ch < 2; ++ch) {
            double value;
            if (stride == 32) {
                const float *v = in.f + 8 * i;
                value = ((double)v[ch] + 0.5 * ((double)v[2] + v[4 + ch] + v[6 + ch])) * UNITY;
            } else if (stride == 8) {
                value = (double)in.f[2 * i + ch] * UNITY;
            } else {
                value = in.s[2 * i + ch];
            }
            port->samples[2 * i + ch] = isfinite(value) ? value : 0;
        }
    return true;
}

uint64_t h_sceAudioOut2PortSetAttributes(rl_orbis_call *k)
{
    AUDIO2_CONTROL();
    uint64_t attr[16][3], pcm = 0;
    uint32_t count = (uint32_t)k->a[2];
    if (!count || count > 16 || !audio2_load(k->a[1], attr, count * sizeof *attr))
        audio2_refuse(k, api, "empty, oversized or unreadable attribute list");
    pthread_mutex_lock(&audio2_lock);
    audio2_port *port = audio2_find(k->a[0]);
    if (!port)
        audio2_refuse_locked(k, api, "unknown port");
    if (audio2.waiting)
        return audio2_unlock(AUDIO2_BUSY);
    float gain = port->gain;
    for (unsigned i = 0; i < count; ++i) {
        uint64_t id = attr[i][0], ptr = attr[i][1], size = attr[i][2];
        if (id == 0 && size == 8 && !pcm && audio2_load(ptr, &pcm, 8)) {
            if (!pcm)
                return audio2_unlock(AUDIO2_INVALID);
            continue;
        }
        if (id == 1 && size == 4 && audio2_load(ptr, &gain, 4) && isfinite(gain) && gain >= 0 && gain <= 1)
            continue;
        if (id == 8)
            audio2_refuse_locked(k, api, "ambisonic attributes are not modeled");
        audio2_refuse_locked(k, api, "unsupported port attribute id, width or value");
    }
    if (pcm) {
        if (port->pending || !audio2_read_pcm(port, pcm))
            audio2_refuse_locked(k, api, "unsubmitted grain or unreadable PCM");
        port->pending = true;
    }
    port->gain = gain;
    return audio2_unlock(0);
}

static void audio2_wait(const rl_orbis_call *k, const char *api, uint32_t lead)
{
    const uint64_t epoch = audio2_epoch, start = rl_menu_game_clock_ns();
    const uint64_t budget = audio2.silent ? 0 : rl_pacing_audio_drain_budget(audio2.out, AUDIO_RATE, 0);
    for (;;) {
        uint32_t queued = audio2.silent ? 0 : rl_audio_queued(audio2.out);
        uint64_t now = rl_menu_game_clock_ns();
        uint64_t consumed = queued < audio2.submitted ? audio2.submitted - queued : 0;
        uint64_t played = rl_audio_clock_played(&audio2.clock, consumed, now);
        if (audio2.submitted - played <= lead)
            return;
        if (!audio2.silent && now - start >= budget) {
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

static uint64_t audio2_push(rl_orbis_call *k)
{
    const char *api = "sceAudioOut2ContextPush";
    static atomic_bool warned;
    audio2_require(k, api, &warned);
    pthread_mutex_lock(&audio2_lock);
    if (audio2.waiting)
        return audio2_unlock(AUDIO2_BUSY);
    if (k->a[0] || !audio2_frames || !audio2.out || (uint32_t)k->a[1] > 1)
        audio2_refuse_locked(k, api, "unknown context, missing stream or invalid blocking flag");
    audio2_wait(k, api, AUDIO2_FRAMES);
    double mix[AUDIO2_FRAMES * 2] = {0};
    for (unsigned i = 0; i < AUDIO2_PORTS; ++i) {
        audio2_port *port = &audio2.ports[i];
        if (!port->owner || !port->pending)
            continue;
        for (unsigned j = 0; j < AUDIO2_FRAMES * 2; ++j)
            mix[j] += port->samples[j] * port->gain;
        port->pending = false;
    }
    int16_t pcm[AUDIO2_FRAMES * 2];
    for (unsigned i = 0; i < AUDIO2_FRAMES * 2; ++i)
        pcm[i] = pcm_sample(mix[i], UNITY);
    if (!audio2.silent)
        rl_audio_write(audio2.out, pcm, AUDIO2_FRAMES);
    if (!audio2.submitted) {
        rl_audio_pause(audio2.out, false);
        rl_audio_clock_run(&audio2.clock, true, 0, rl_menu_game_clock_ns());
    }
    audio2.submitted += AUDIO2_FRAMES;
    return audio2_unlock(0);
}

uint64_t h_sceAudioOut2ContextAdvance(rl_orbis_call *k)
{
    AUDIO2_CONTROL();
    pthread_mutex_lock(&audio2_lock);
    if (audio2.waiting)
        return audio2_unlock(AUDIO2_BUSY);
    if (k->a[0] || !audio2_frames || !audio2.out)
        audio2_refuse_locked(k, api, "unknown context or missing stream");
    audio2_wait(k, api, 0);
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
    if (!port || port->pending)
        audio2_refuse_locked(k, api, "unknown port or unsubmitted PCM");
    for (unsigned i = 0; i < AUDIO2_PORTS; ++i)
        if (&audio2.ports[i] != port && audio2.ports[i].owner) {
            port->owner = 0;
            return audio2_unlock(0);
        }
    audio2_wait(k, api, 0);
    port->owner = 0;
    rl_audio_out *out = audio2.out;
    audio2.out = NULL;
    audio2.submitted = 0;
    pthread_mutex_unlock(&audio2_lock);
    rl_audio_close(out);
    return 0;
}

uint64_t h_sceAudioOut2ContextDestroy(rl_orbis_call *k)
{
    AUDIO2_CONTROL();
    pthread_mutex_lock(&audio2_lock);
    if (audio2.waiting)
        return audio2_unlock(AUDIO2_BUSY);
    if (k->a[0] || !audio2_frames || audio2.out)
        audio2_refuse_locked(k, api, "unknown or busy context");
    audio2_frames = 0;
    return audio2_unlock(0);
}

#undef AUDIO2_CONTROL
