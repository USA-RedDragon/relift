/**
 * @file pad_audio.h
 * @brief A controller's own sound output: the speaker (or headphones in its jack) and, for a pad with voice coils, HD
 * haptics.
 *
 * A game declares kinds of sounds (classes) and a function that says which class a wave the game plays belongs to
 * (rl_pad_audio_classes; a mod does it with RL_SOUND_CLASSES in relift/mod.h). Each class has a setting of the game's
 * with the choices `tv` (the game's output alone), `controller` (the pad only) and `both`. The guest layer's mixer
 * asks rl_pad_audio_classify for each wave a voice starts and keeps the voices routed to the pad out of the main mix
 * (controller) or in both (both), mixing them into one stereo pad stream it hands to rl_pad_audio_write. The core
 * scales that stream by `audio.pad_volume`, delays it or the game's own output by `audio.pad_sync`
 * (rl_pad_audio_tv_delay) and passes it to the host's backend, which plays it on the pad's sound card.
 *
 * The game's vibration (a low and a high band, an amplitude and a frequency each, per side) reaches the host through
 * rl_pad_haptics. A backend that plays voice coils is given the two bands as a sine each, rendered by
 * rl_haptic_render; a pad without them keeps the motors.
 *
 * `audio.source_trace` logs each classified sound when a voice starts it: `pad audio: voice N plays <id>: <class>`.
 */
#ifndef RELIFT_PAD_AUDIO_H
#define RELIFT_PAD_AUDIO_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief A kind of sound a game routes. */
typedef struct rl_sound_class {
    /** @brief The game setting (an enum with the choices tv, controller, both) that routes it. */
    const char *setting;
    /** @brief The class's name for logs. */
    const char *name;
} rl_sound_class;

/** @brief Reads len bytes of guest memory at addr into bytes; false when they are not all mapped. */
typedef bool rl_sound_read_fn(uint64_t addr, void *bytes, uint64_t len);

/**
 * @brief Which class the wave buffer of a voice belongs to: a reader of guest memory, the guest address and size of
 * the buffer's samples and the voice's sample format; returns the index into the declared classes, or -1 for a sound that stays on the game's
 * output. Called on the audio thread once per wave buffer a voice starts: it must be quick and not block. *id, when
 * not NULL, receives a number that names the sound for the trace (a checksum of it).
 */
typedef int32_t rl_sound_classify_fn(void *user, rl_sound_read_fn *read, uint64_t addr, uint64_t size, uint32_t format, uint32_t *id);

/** @brief Where a class plays. */
typedef enum rl_pad_route {
    /** @brief The game's output alone. */
    RL_PAD_ROUTE_TV = 0,
    /** @brief The controller only. */
    RL_PAD_ROUTE_PAD = 1,
    /** @brief Both. */
    RL_PAD_ROUTE_BOTH = 2
} rl_pad_route;

/**
 * @brief Declares the classes and the function that classes a wave. With mod 0 or more they count only while that
 * bundled mod is on (rl_mod_on); with -1 always. A second declaration replaces the first. Returns 0, or -1 when
 * classify is NULL or a class has no setting.
 */
RL_RUNTIME_API int rl_pad_audio_classes(const rl_sound_class *classes, uint32_t n, rl_sound_classify_fn *classify,
                                        void *user, int32_t mod);

/** @brief Whether classes are declared and their mod is on (cheap: the mixer asks before it classes a wave). */
RL_RUNTIME_API bool rl_pad_audio_wanted(void);

/** @brief The class of a wave a voice starts (-1: none), logging it when audio.source_trace is on. */
RL_RUNTIME_API int32_t rl_pad_audio_classify(uint32_t voice, rl_sound_read_fn *read, uint64_t addr, uint64_t size, uint32_t format);

/** @brief The route of a class from its setting; RL_PAD_ROUTE_TV for -1 or an unknown class. */
RL_RUNTIME_API rl_pad_route rl_pad_audio_route(int32_t cls);

/** @brief An open stream on a pad's sound card. */
typedef struct rl_pad_out rl_pad_out;

/** @brief What the host gives: a pad's sound card and its voice coils. */
typedef struct rl_pad_audio_backend {
    /** @brief The name for logs. */
    const char *name;
    /**
     * @brief Opens the speaker stream (interleaved 16-bit stereo at rate, or four channels when the card has voice
     * coils: stereo in channels 1 and 2, coils in 3 and 4); NULL when no pad has a sound card. channels receives 2 or
     * 4. device is the setting `audio.pad_output` (empty: the first pad found).
     */
    rl_pad_out *(*open)(uint32_t rate, const char *device, uint32_t *channels);
    /** @brief Closes the stream. */
    void (*close)(rl_pad_out *o);
    /** @brief Queues frames (interleaved, the channels open gave). */
    void (*write)(rl_pad_out *o, const int16_t *pcm, uint32_t frames);
    /** @brief Frames queued and not yet played. */
    uint32_t (*queued)(rl_pad_out *o);
} rl_pad_audio_backend;

/** @brief What the window layer does to a pad itself (its controller handle is there, not in the sound card's backend). */
typedef enum rl_pad_output_kind {
    RL_PAD_OUTPUT_RUMBLE,
    RL_PAD_OUTPUT_LED,
    RL_PAD_OUTPUT_EFFECT,
    RL_PAD_OUTPUT_CLEAR,
} rl_pad_output_kind;

typedef enum rl_pad_output_result {
    RL_PAD_OUTPUT_ACCEPTED,
    RL_PAD_OUTPUT_NO_DEVICE,
    RL_PAD_OUTPUT_UNSUPPORTED,
    RL_PAD_OUTPUT_FAILED,
} rl_pad_output_result;

typedef struct rl_pad_hw {
    /** @brief Sets the two motors of player's pad (0 to 1 each); NULL: none. */
    void (*rumble)(uint32_t player, float low, float high);
    /** @brief Routes the pad's sound to its speaker at volume (0 to 1; 0 off); NULL: nothing to set. */
    void (*speaker)(float volume);
    /** @brief Device acknowledgement; bytes are rumble low/high, LED RGB, or an effect payload. */
    rl_pad_output_result (*output)(uint32_t player, rl_pad_output_kind kind, const uint8_t *value, size_t bytes);
} rl_pad_hw;

/** @brief Requests host output and returns the backend acknowledgement. */
RL_RUNTIME_API rl_pad_output_result rl_pad_output(uint32_t player, rl_pad_output_kind kind, const uint8_t *value, size_t bytes);

/** @brief Sets the window layer's pad controls (at start); NULL: none. */
RL_RUNTIME_API void rl_pad_hw_set(const rl_pad_hw *hw);

/** @brief The host's backend when built in (SDL3), NULL otherwise. */
RL_RUNTIME_API const rl_pad_audio_backend *rl_host_pad_audio_backend(void);

/** @brief Sets the backend; NULL selects the host's when built in, else none (the pad stream is dropped). */
RL_RUNTIME_API void rl_pad_audio_set_backend(const rl_pad_audio_backend *b);

/**
 * @brief Queues n frames of the pad's stereo mix at rate (interleaved 16-bit): scaled by audio.pad_volume and delayed by
 * a positive audio.pad_sync. Opens the stream on the first call.
 */
RL_RUNTIME_API void rl_pad_audio_write(const int16_t *stereo, uint32_t frames, uint32_t rate);

/** @brief Queues a dedicated guest speaker port without requiring a sound-class declaration. False when it could not be queued. */
RL_RUNTIME_API bool rl_pad_audio_write_direct(const int16_t *stereo, uint32_t frames, uint32_t rate);

/** @brief Whether the pad stream is open and playing. */
RL_RUNTIME_API bool rl_pad_audio_active(void);

/** @brief Milliseconds the game's own output waits for the pad (a negative audio.pad_sync), 0 when none. */
RL_RUNTIME_API uint32_t rl_pad_audio_tv_delay(void);

/** @brief A sample delay line over interleaved 16-bit frames. */
typedef struct rl_delay {
    /** @brief The ring (frames times channels samples). */
    int16_t *ring;
    /** @brief Ring size in frames. */
    uint32_t cap;
    /** @brief Channels. */
    uint32_t channels;
    /** @brief Frames the output lags the input. */
    uint32_t lag;
    /** @brief Write position in frames. */
    uint32_t at;
} rl_delay;

/** @brief Sets the lag to lag frames of channels channels (the ring grows; the held sound is kept). */
RL_RUNTIME_API void rl_delay_set(rl_delay *d, uint32_t lag, uint32_t channels);
/** @brief Passes n frames through: out receives the frames that were written lag frames ago (silence at first). */
RL_RUNTIME_API void rl_delay_run(rl_delay *d, const int16_t *in, int16_t *out, uint32_t n);
/** @brief Frees the ring. */
RL_RUNTIME_API void rl_delay_free(rl_delay *d);

/** @brief The game's vibration of one side: a low and a high band. */
typedef struct rl_haptic {
    /** @brief Low band amplitude, 0 to 1. */
    float low_amp;
    /** @brief Low band frequency in Hz. */
    float low_freq;
    /** @brief High band amplitude, 0 to 1. */
    float high_amp;
    /** @brief High band frequency in Hz. */
    float high_freq;
} rl_haptic;

/** @brief The phase of a rendered haptic signal, kept across calls so the sine is continuous. */
typedef struct rl_haptic_phase {
    /** @brief Low and high band phases, turns. */
    double low, high;
} rl_haptic_phase;

/**
 * @brief Renders n samples of h at rate into out as one voice coil's signal: the two bands' sines summed, each scaled
 * by its amplitude and by gain, clipped to 16 bits. Frequencies are limited to 20 Hz to 1 kHz.
 */
RL_RUNTIME_API void rl_haptic_render(rl_haptic_phase *ph, const rl_haptic *h, float gain, uint32_t rate, int16_t *out,
                                     uint32_t n);

/**
 * @brief The game's vibration of side (0 left, 1 right) of player: kept, and played by the host: through the voice
 * coils when the pad stream has them (the coils' signal is rendered into the stream's channels 3 and 4 as the stream
 * is written), else through the motors (the heavy band on the low motor, the light one on the high motor, scaled by
 * `input.rumble_strength`).
 */
RL_RUNTIME_API void rl_pad_haptics(uint32_t player, uint32_t side, const rl_haptic *h);

/** @brief The last vibration given for side of player (zero when none). */
RL_RUNTIME_API rl_haptic rl_pad_haptics_get(uint32_t player, uint32_t side);

/** @brief Forgets the classes, the stream, the delays and the vibration (tests). */
RL_RUNTIME_API void rl_pad_audio_reset(void);

#ifdef __cplusplus
}
#endif

#endif
