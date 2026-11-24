/**
 * @file android.h
 * @brief What an Android program needs besides the runtime's layers: its stdio in logcat and its private files
 * directory. Implemented by host/android_sdl3.c; only on Android.
 */
#ifndef RELIFT_ANDROID_H
#define RELIFT_ANDROID_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>

#ifdef __ANDROID__

/**
 * @brief Sends stdout and stderr to logcat (tag "relift", one entry per line) and points HOME at the app's private
 * files directory, so settings and saves land in app storage. Call once, first thing in SDL_main.
 */
RL_RUNTIME_API void rl_android_init(void);

/** @brief Waits until everything the program printed has reached logcat. Call before SDL_main returns: the app dies with it. */
RL_RUNTIME_API void rl_android_flush(void);

/** @brief The app's private files directory (no trailing slash), or NULL when SDL cannot tell. */
RL_RUNTIME_API const char *rl_android_files_dir(void);

/** @brief The app's external files directory (no trailing slash; the one a user can copy data into), or NULL. */
RL_RUNTIME_API const char *rl_android_external_dir(void);

/**
 * @brief Tells the app the result of the game data check at start: "ok", or "bad", the count of bad files and the
 * first one, tab-separated. On "bad" the app opens its game data import and ends the process. Returns false when the
 * app has no such page (the caller shows its own message).
 */
RL_RUNTIME_API bool rl_android_data_checked(const char *report);

/** @brief A short haptic tick (the system's virtual key feedback). */
RL_RUNTIME_API void rl_android_haptic(void);

/**
 * @brief Shows the app's settings page over the paused game (the pause sheet's Settings); the page calls
 * rl_touchpad_host_settings_done when the player leaves it.
 */
RL_RUNTIME_API void rl_android_settings(void);

#endif

/** @brief Calls the activity's method with no argument or one string (on the calling thread); false when absent. */
RL_RUNTIME_API bool rl_android_call(const char *method, const char *arg);
/** @brief Calls the activity's String method() and writes its result into out; false when absent. */
RL_RUNTIME_API bool rl_android_call_str(const char *method, char *out, size_t size);

#endif
