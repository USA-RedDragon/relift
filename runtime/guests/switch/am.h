/**
 * @file am.h
 * @brief Host-facing API of the applet manager: the message queue the guest
 * reads through ICommonStateGetter, focus and operation mode, and the few
 * values other services must agree on.
 */
#ifndef RELIFT_AM_H
#define RELIFT_AM_H

#include <relift/window.h>
#include "hos.h"

#include <relift/settings.h>

/** @brief Applet messages (nn::am::AppletMessage). */
enum {
    RL_AM_MSG_CHANGE_INTO_FOREGROUND = 1,
    RL_AM_MSG_CHANGE_INTO_BACKGROUND = 2,
    RL_AM_MSG_EXIT = 4,
    RL_AM_MSG_APPLICATION_EXITED = 6,
    RL_AM_MSG_FOCUS_STATE_CHANGED = 15,
    RL_AM_MSG_RESUME = 16,
    RL_AM_MSG_OPERATION_MODE_CHANGED = 30,
    RL_AM_MSG_PERFORMANCE_MODE_CHANGED = 31
};

/** @brief Focus states (nn::am::FocusState). */
enum { RL_AM_FOCUS_IN = 1, RL_AM_FOCUS_OUT = 2 };

/** @brief Language code "en-US" as the 8 byte settings code read little-endian: the default desired language. */
#define RL_AM_LANGUAGE_CODE_EN_US 0x00000053552D6E65ull

/** @brief Queues msg for the guest and signals the message event. */
RL_RUNTIME_API void rl_am_push_message(uint32_t msg);
/** @brief Changes the focus state and queues FocusStateChanged (and ChangeIntoForeground when focused). */
RL_RUNTIME_API void rl_am_set_focus(bool in_focus);
/**
 * @brief Switches docked or handheld while the game runs, as docking or undocking a console does: when the mode changes,
 * queues OperationModeChanged and PerformanceModeChanged once and signals the display resolution event. Every service
 * answer that depends on the mode (am, apm, vi, gsv, audio) follows the new mode at once. The mode a run starts in is
 * the system.console_mode setting.
 */
RL_RUNTIME_API void rl_am_set_operation_mode(bool docked);
/** @brief True while docked. */
RL_RUNTIME_API bool rl_am_is_docked(void);
/**
 * @brief The tallest display the console reports, in lines: the offered size the video.render_resolution setting picks
 * for this game and console mode (the largest at or below it), 0 for the console's own display and for a game with no
 * list of sizes (render_sizes.c).
 */
RL_RUNTIME_API uint32_t rl_am_display_cap(void);
/** @brief The lines the game renders at in this mode: the chosen offered size, 0 for a game with no list. */
RL_RUNTIME_API uint32_t rl_am_render_lines(void);
/** @brief The sizes the running game offers in the current mode (rl_render_sizes_fn); registered at declare time. */
RL_RUNTIME_API size_t rl_switch_render_sizes(rl_render_size *out, size_t max);
/** @brief Logs "rendering N lines (how); this game offers ..." for a game with a list; how names the call that selects it. */
void am_log_render_size(const char *how);
/**
 * @brief A display size the console reports, w by h, cut to the video.render_resolution setting: a display taller than
 * the cap becomes the cap's height at the same shape, as a console on a smaller TV reports.
 */
RL_RUNTIME_API void rl_am_cap_display(uint32_t *w, uint32_t *h);
/**
 * @brief The user closed the application. As on the console, a program that is inside an exit request handling section
 * (it called ISelfController LockExit, nn::oe::EnterExitRequestHandlingSection) is asked: the exit request message
 * (RL_AM_MSG_EXIT) is queued, the call returns true, and the program is expected to end itself (the caller bounds the
 * wait). Any other program is ended at once with exit code 0 and the call does not return.
 */
RL_RUNTIME_API bool rl_am_request_exit(void);
/** @brief Sets how long a program that locked exit has after a request before it is ended (default 15000 ms, the console's). */
RL_RUNTIME_API void rl_am_set_exit_timeout_ms(uint32_t ms);
/** @brief The window event listener every Switch program gets (installed with the am service, whatever the graphics path): close and focus. */
RL_RUNTIME_API void rl_am_on_window(void *user, rl_window *w, int event);
/** @brief A guest frame ended: delivers the host window focus change a fixed-step run held for it (nothing in real time). */
RL_RUNTIME_API void rl_am_guest_tick(void);
/**
 * @brief ISelfController LockExit (lock) and UnlockExit: enter and leave the exit request handling section. With an exit
 * already requested, entering it, or leaving it, ends the process at once, as the console does.
 */
RL_RUNTIME_API void rl_am_lock_exit(bool lock);
/** @brief Sets the language code GetDesiredLanguage returns (default RL_AM_LANGUAGE_CODE_EN_US). */
RL_RUNTIME_API void rl_am_set_desired_language(uint64_t code);
/**
 * @brief Sets the display version GetDisplayVersion returns: the program's display version string (the NACP's 16-byte
 * field, at most 15 characters kept), or NULL when the program's control data does not hold one. With none set the
 * command answers 16 zero bytes, as the console does for an empty field, and logs once that the version is unknown.
 */
RL_RUNTIME_API void rl_am_set_display_version(const char *version);
/** @brief Sets the user id (high, low halves) the launch parameter preselects. Default 1, 0. */
RL_RUNTIME_API void rl_am_set_preselected_user(uint64_t high, uint64_t low);

#endif
