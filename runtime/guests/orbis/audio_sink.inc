typedef enum { SINK_IDLE, SINK_WRITE, SINK_PAUSE, SINK_QUEUE, SINK_CLOSE } sink_action;

typedef struct {
    rl_audio_out stream;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    rl_audio_out *device;
    sink_action action;
    bool busy, claimed, stalled, closing, pad, paused;
    uint32_t frames, channels, result;
    int16_t pcm[MAX_FRAMES * 2];
} audio_sink;

static audio_sink sinks[PORTS];

static void *sink_main(void *arg)
{
    audio_sink *s = arg;
    bool warned = false;
    pthread_mutex_lock(&s->lock);
    for (;;) {
        while (!s->closing && s->action == SINK_IDLE)
            pthread_cond_wait(&s->changed, &s->lock);
        if (s->closing)
            break;
        sink_action action = s->action;
        pthread_mutex_unlock(&s->lock);
        uint32_t result = 0;
        if (action == SINK_QUEUE) {
            result = rl_audio_queued(s->device);
        } else if (action == SINK_PAUSE) {
            rl_audio_pause(s->device, s->paused);
        } else if (s->pad) {
            result = rl_pad_audio_write_direct(s->pcm, s->frames, AUDIO_RATE);
            if (!result && !warned) {
                rl_log(RL_LOG_WARN, "orbis-audioout", "controller speaker unavailable; dropping its PCM");
                warned = true;
            }
        } else {
            rl_audio_write(s->device, s->pcm, s->frames);
        }
        pthread_mutex_lock(&s->lock);
        s->result = result;
        s->action = SINK_IDLE;
        pthread_cond_signal(&s->changed);
    }
    pthread_mutex_unlock(&s->lock);
    rl_audio_close(s->device);
    pthread_mutex_lock(&s->lock);
    s->busy = false;
    pthread_cond_broadcast(&s->changed);
    pthread_mutex_unlock(&s->lock);
    return NULL;
}

static uint32_t sink_request(rl_audio_out *out, sink_action action, const int16_t *pcm, uint32_t frames)
{
    audio_sink *s = (audio_sink *)out;
    pthread_mutex_lock(&s->lock);
    if (action == SINK_CLOSE) {
        s->closing = true;
    } else if (!s->stalled) {
        if (action == SINK_PAUSE)
            s->paused = frames != 0;
        if (action == SINK_WRITE) {
            s->frames = frames;
            memcpy(s->pcm, pcm, frames * s->channels * sizeof *pcm);
        }
        s->action = action;
    }
    pthread_cond_signal(&s->changed);
    struct timespec until;
    if (!s->stalled && timespec_get(&until, TIME_UTC) == TIME_UTC) {
        until.tv_nsec += 250000000L;
        if (until.tv_nsec >= 1000000000L) {
            until.tv_nsec -= 1000000000L;
            ++until.tv_sec;
        }
        while ((s->closing ? s->busy : s->action != SINK_IDLE) &&
               !pthread_cond_timedwait(&s->changed, &s->lock, &until))
            ;
    }
    if (!s->stalled && (s->closing ? s->busy : s->action != SINK_IDLE)) {
        s->stalled = true;
        rl_log(RL_LOG_WARN, "orbis-audioout", "host audio stalled; pacing without the device");
    }
    if (action == SINK_CLOSE)
        s->claimed = false;
    uint32_t result = s->stalled ? 0 : s->result;
    pthread_mutex_unlock(&s->lock);
    return result;
}

static void sink_close(rl_audio_out *out) { sink_request(out, SINK_CLOSE, NULL, 0); }
static uint32_t sink_queued(rl_audio_out *out) { return sink_request(out, SINK_QUEUE, NULL, 0); }
static void sink_write(rl_audio_out *out, const int16_t *pcm, uint32_t frames)
{
    sink_request(out, SINK_WRITE, pcm, frames);
}

static void sink_pause(rl_audio_out *out, bool paused) { sink_request(out, SINK_PAUSE, NULL, paused); }

static const rl_audio_backend sink_backend = {
    .name = "orbis-pcm", .close = sink_close, .queued = sink_queued, .write = sink_write, .pause = sink_pause,
};

static rl_audio_out *sink_open(bool pad, uint32_t channels, bool strict)
{
    for (size_t i = 0; i < PORTS; ++i) {
        audio_sink *s = &sinks[i];
        pthread_mutex_lock(&s->lock);
        if (s->busy || s->claimed) {
            pthread_mutex_unlock(&s->lock);
            continue;
        }
        s->stream.b = &sink_backend;
        s->pad = pad;
        s->channels = pad ? 2 : channels;
        s->device = NULL;
        s->action = SINK_IDLE;
        s->stalled = s->closing = false;
        s->busy = true;
        pthread_t thread;
        if (pthread_create(&thread, NULL, sink_main, s)) {
            s->busy = false;
            pthread_mutex_unlock(&s->lock);
            return NULL;
        }
        s->claimed = true;
        pthread_detach(thread);
        pthread_mutex_unlock(&s->lock);
        if (!pad) {
            rl_audio_out *device = strict ? rl_audio_open_strict(AUDIO_RATE, channels) : rl_audio_open(AUDIO_RATE, channels);
            if (!device) {
                sink_close(&s->stream);
                return NULL;
            }
            pthread_mutex_lock(&s->lock);
            s->device = device;
            pthread_mutex_unlock(&s->lock);
        }
        return &s->stream;
    }
    return NULL;
}
