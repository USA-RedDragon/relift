/**
 * @file window.h
 * @brief Host windows in the core's own terms: a backend that opens windows,
 * makes Vulkan surfaces for them and runs the host event loop, and the
 * events a guest layer listens to. It knows no guest display model; a guest
 * layer maps its own display objects to windows.
 *
 * Event loops of most windowing systems must run on the process's first
 * thread. rl_window_main therefore runs the program on a second host thread
 * and the backend's loop on the calling one; backends run window work from
 * other threads on the loop thread.
 */
#ifndef RELIFT_WINDOW_H
#define RELIFT_WINDOW_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stdint.h>

#if !defined(__wasm__)
/** @brief The Vulkan presenter can expand SDR to HDR10 when the surface advertises it. */
#define RL_HAS_HDR10 1
#endif

typedef struct rl_window_backend rl_window_backend;

/** @brief Side-by-side layout of window overlays; the caller supplies the game picture. */
typedef enum rl_window_stereo {
    RL_STEREO_OFF = 0,
    RL_STEREO_FULL = 1,
    RL_STEREO_HALF = 2,
} rl_window_stereo;

/** @brief An open host window. A backend embeds this as the first member of its window. */
typedef struct rl_window {
    /** @brief The backend that opened the window (set by the backend). */
    const rl_window_backend *b;
    /** @brief Bumped by the backend each time the drawable size changes. */
    uint64_t generation;
#ifdef __ANDROID__
    bool background;
#endif
    /** @brief True for a window on a display besides the first (rl_window_open_display): no on-screen controller, no pause. */
    bool extra;
    bool close_requested;
    /** @brief The window was opened for software pictures and can prepare their transfers during startup. */
    bool prepare_rgb;
} rl_window;

/** @brief A finger on a window, at a pixel of the last frame shown there. */
typedef struct rl_window_touch {
    uint64_t id;
    uint32_t x, y;
} rl_window_touch;

/** @brief Window events (rl_window_event_fn kind). */
enum rl_window_event {
    /** @brief The user asked to close the window (window NULL: to quit the program). */
    RL_WINDOW_CLOSE = 1,
    /** @brief The window got keyboard focus. */
    RL_WINDOW_FOCUS_GAINED = 2,
    /** @brief The window lost keyboard focus. */
    RL_WINDOW_FOCUS_LOST = 3,
    /** @brief The drawable size changed (generation was bumped). */
    RL_WINDOW_RESIZED = 4,
    /** @brief The system is about to suspend or end the app (mobile hosts; window NULL): save now. */
    RL_WINDOW_BACKGROUND = 5
};

/** @brief Receives window events, on the backend's loop thread. */
typedef void rl_window_event_fn(void *user, rl_window *w, int event);

/** @brief Operations of a window backend. */
struct rl_window_backend {
    /** @brief Name for logs. */
    const char *name;
    /** @brief Brings the backend up on the calling (first) thread; -1 when no display is available. */
    int (*init)(void);
    /** @brief Runs the event loop on the init thread until done(user) returns true; wake makes it check again. */
    void (*run)(bool (*done)(void *user), void *user);
    /** @brief Makes a running loop look at done again; any thread. */
    void (*wake)(void);
    /** @brief Opens a resizable window with a drawable of width by height pixels; any thread. NULL on failure. */
    rl_window *(*open)(const char *title, uint32_t width, uint32_t height);
    /** @brief Closes a window; any thread. */
    void (*close)(rl_window *w);
    /** @brief Current drawable size in pixels; any thread. */
    void (*size)(rl_window *w, uint32_t *width, uint32_t *height);
    /** @brief Host Vulkan instance extensions a surface needs, NULL-terminated. */
    const char *const *(*vulkan_extensions)(void);
    /** @brief The host vkGetInstanceProcAddr the backend loaded, or NULL. */
    void *(*vulkan_gipa)(void);
    /** @brief Creates a VkSurfaceKHR for w on host instance; returns a VkResult. */
    int32_t (*vulkan_surface)(rl_window *w, void *instance, uint64_t *surface);
    /**
     * @brief Optional. Shows a frame of width by height RGB888 pixels (rows packed) in w, stretched to a picture of
     * shown_width by shown_height square pixels and scaled to fit; any thread, the pixels are copied before it
     * returns. NULL for a backend that only makes Vulkan surfaces.
     */
    void (*present_rgb)(rl_window *w, const uint8_t *rgb, uint32_t width, uint32_t height, uint32_t shown_width,
                        uint32_t shown_height);
    /**
     * @brief Optional. The window's GPU presenter (core present.h), made on the first ask; NULL when the window draws
     * frames itself through present_rgb. A window with a presenter runs the picture options (post.h) on the GPU
     * and takes present_rgb's frames through it too.
     */
    struct rl_present *(*presenter)(rl_window *w);
    /** @brief Optional. The size in pixels of the screen w is on; any thread. Zeros when unknown. */
    void (*screen)(rl_window *w, uint32_t *width, uint32_t *height);
    /**
     * @brief Optional. Maps a pointer position in w (rl_input_pointer's x and y) to a pixel of the last frame
     * present_rgb showed there; false when the position lies outside that frame or no frame was shown. Any thread.
     */
    bool (*frame_point)(rl_window *w, int32_t x, int32_t y, uint32_t *frame_x, uint32_t *frame_y);
    /** @brief Optional. Scales the frames present_rgb shows to fill w (fit true) instead of by whole multiples. Any thread. */
    void (*set_fit)(rl_window *w, bool fit);
    /** @brief Optional. The number of displays besides the first that can hold a window now; any thread. */
    uint32_t (*display_count)(void);
    /** @brief Optional. Opens a window on display index (0 is the first display besides the main one); any thread. NULL when it cannot. */
    rl_window *(*open_display)(uint32_t index);
    /** @brief Optional. Opens a desktop auxiliary window with extra set, or returns NULL on failure. */
    rl_window *(*open_secondary)(const char *title, uint32_t width, uint32_t height);
    /**
     * @brief Optional. The fingers on w, each at the pixel of the last frame present_rgb showed there (a finger
     * outside the frame is clamped to its edge); returns the count, at most max. Any thread.
     */
    uint32_t (*touches)(rl_window *w, rl_window_touch *out, uint32_t max);
    /** @brief Optional. The size in pixels of the main display, before any window is open; any thread. Zeros when
     * unknown. */
    void (*desktop)(uint32_t *width, uint32_t *height);
    /** @brief Optional. The refresh rate of the screen w is on, in millihertz; 0 when unknown. Any thread. */
    uint32_t (*refresh_mhz)(rl_window *w);
#ifdef __ANDROID__
    /** @brief Optional. Create an owned ASurfaceControl child of this window on its UI thread. */
    struct ASurfaceControl *(*create_layer)(rl_window *w);
    /** @brief Optional fixed source rate hint. Zero withdraws the hint. */
    void (*source_rate)(rl_window *w, uint32_t hz);
#endif
    /** @brief Optional. The display names, primary first, into names (at most max); any thread. */
    uint32_t (*display_names)(char (*names)[128], uint32_t max);
    /** @brief Optional. Sets the overlay layout and its input mapping; any thread. */
    void (*set_stereo)(rl_window *w, rl_window_stereo mode);
};

/**
 * @brief Environment variable that picks the backend: "headless" (or "none")
 * opens no window, "sdl3" forces the SDL3 backend even without a display
 * variable (it still falls back to headless when SDL cannot start),
 * "offscreen" opens a window on a virtual display (no desktop window); an unknown value ends rl_window_main with an
 * error naming the allowed ones; unset or "auto" chooses automatically: the SDL3 backend when built in and a
 * display exists (WAYLAND_DISPLAY or DISPLAY on Linux, always elsewhere),
 * headless otherwise.
 */
#define RL_WINDOW_ENV "RELIFT_VIDEO"

/**
 * @brief Open a software picture window. Apple hosts prepare the presenter before play starts.
 * Clients that still need to register device requirements must use the backend's deferred open instead.
 */
static inline rl_window *rl_window_open_rgb(const rl_window_backend *b, const char *title, uint32_t width, uint32_t height)
{
    rl_window *w = b->open(title, width, height);
#if defined(__APPLE__) || defined(RL_SDL_PREPARE_PRESENT)
    if (w && b->presenter) {
        w->prepare_rgb = true;
        (void)b->presenter(w);
    }
#endif
    return w;
}

/** @brief Sets the backend rl_window_main brings up; NULL selects the default. */
RL_RUNTIME_API void rl_window_set_backend(const rl_window_backend *b);
/** @brief The backend that is up, or NULL when the run is headless. */
RL_RUNTIME_API const rl_window_backend *rl_window_backend_current(void);
/** @brief Sets the function that receives window events (NULL removes it).
 * Unregistering prevents future snapshots, but does not revoke a snapshot
 * already taken. Keep its user data alive until in-flight delivery finishes. */
RL_RUNTIME_API void rl_window_set_events(rl_window_event_fn *fn, void *user);
/** @brief Delivers an event to the listener; backends call it. */
RL_RUNTIME_API void rl_window_emit(rl_window *w, int event);
/**
 * @brief Deliver SIGTERM and SIGINT as RL_WINDOW_CLOSE, or start exit cleanup
 * without a listener. Overlapping requests coalesce; a later request asks
 * again without restarting the first deadline. The watchdog bounds both
 * paths by the grace set with rl_window_set_quit_grace.
 * Blocks both signals in the calling thread and the threads it starts afterwards,
 * so call it before them; rl_window_main does. Once per process. On Windows it
 * handles the console's Ctrl+C, Ctrl+Break and close instead.
 */
RL_RUNTIME_API void rl_window_quit_on_signals(void);
/**
 * @brief Milliseconds allowed for the process to exit after a quit signal (default 3000).
 * On expiry the watchdog skips guest cleanup, giving remaining runtime outputs at most
 * 100 ms to drain. It preserves a committed status; otherwise the first signal wins
 * (128 plus the signal). UINT32_MAX selects the default instead of an infinite wait.
 * On Windows the console's Ctrl+C, Ctrl+Break and close use the same watchdog.
 */
RL_RUNTIME_API void rl_window_set_quit_grace(uint32_t ms);
/**
 * @brief Runs body(arg) and returns its result. With a backend (built in and
 * chosen as RL_WINDOW_ENV describes) that comes up, body runs on a new host
 * thread while the calling thread runs the backend's event loop; otherwise
 * body runs on the calling thread and rl_window_backend_current is NULL.
 */
RL_RUNTIME_API int rl_window_main(int (*body)(void *arg), void *arg);
/** @brief Like rl_window_main, but read ahead the image containing code instead of body; 0 skips read-ahead. */
RL_RUNTIME_API int rl_window_main_with_code(int (*body)(void *arg), void *arg, uintptr_t code);

/**
 * @brief Shows an RGB888 frame in w through the backend's present_rgb; returns false when the backend has none.
 * While the on-screen controller pauses the game (touchpad.h), it shows the frame again with each change of the
 * overlay and returns only once the game runs again.
 */
RL_RUNTIME_API bool rl_window_present_rgb(rl_window *w, const uint8_t *rgb, uint32_t width, uint32_t height);
/**
 * @brief rl_window_present_rgb for a frame whose pixels are not square: it shows as shown_width by shown_height
 * square pixels (a TV picture's 4:3, say), with the window's letterboxing.
 */
RL_RUNTIME_API bool rl_window_present_rgb_shown(rl_window *w, const uint8_t *rgb, uint32_t width, uint32_t height,
                                                uint32_t shown_width, uint32_t shown_height);

/**
 * @brief The pixel of the last frame shown in w under the pointer position (x, y) of rl_input_pointer; false when
 * the position lies outside it, nothing was shown, or the backend cannot tell.
 */
RL_RUNTIME_API bool rl_window_frame_point(rl_window *w, int32_t x, int32_t y, uint32_t *frame_x, uint32_t *frame_y);
/**
 * @brief How w scales frames: by the largest whole multiple that fits (fit false, the default) or to fill it with
 * the frame's shape kept (fit true). Nothing on a backend that has only one way.
 */
RL_RUNTIME_API void rl_window_set_fit(rl_window *w, bool fit);
/** @brief Sets the overlay layout on backends that support side-by-side output. */
RL_RUNTIME_API void rl_window_set_stereo(rl_window *w, rl_window_stereo mode);

/** @brief The number of displays besides the first that can hold a window now (0 headless or on a host with one display). */
RL_RUNTIME_API uint32_t rl_window_display_count(void);
/** @brief Returns the backend display names, primary first, or 0 when unavailable. */
RL_RUNTIME_API uint32_t rl_window_display_names(char (*names)[128], uint32_t max);
/** @brief Opens a window on display index (0 is the first display besides the main one); NULL when it cannot. Its extra field is true. */
RL_RUNTIME_API rl_window *rl_window_open_display(uint32_t index);
/** @brief Opens a second desktop window through main's backend. Returns NULL if unavailable, otherwise a window with extra set. */
RL_RUNTIME_API rl_window *rl_window_open_secondary(rl_window *main, const char *title, uint32_t width, uint32_t height);
/** @brief Closes a window opened by rl_window_open_display or rl_window_open_secondary. */
RL_RUNTIME_API void rl_window_close_display(rl_window *w);
/** @brief The window's drawable size in pixels (0 when the backend cannot tell). */
RL_RUNTIME_API void rl_window_size(rl_window *w, uint32_t *width, uint32_t *height);
/** @brief The fingers on w at pixels of its last frame (rl_window_backend.touches); returns the count. */
RL_RUNTIME_API uint32_t rl_window_touches(rl_window *w, rl_window_touch *out, uint32_t max);

/** @brief The host backend built with VIDEO=sdl3. */
RL_RUNTIME_API const rl_window_backend *rl_host_window_backend(void);

#endif
