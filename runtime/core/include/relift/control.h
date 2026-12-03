/**
 * @file control.h
 * @brief The control bridge: a local socket (a Unix socket on Linux, macOS and Android, a named pipe on Windows) in
 * the game's process that tools, tests and coding agents read the game's named values from. A guest layer or a bundled
 * mod publishes values (relift_publish); a client reads them once (`get`, `status`) or subscribes to them every n
 * presents, with a watch list and changed-only events. Off unless the setting `control.socket` (`RELIFT_CONTROL`)
 * names where to listen; then the log says `control: listening on <path>`.
 *
 * The protocol is newline-delimited JSON, one request object a line, one reply a line with the request's `id`, `ok`
 * and `frame` (the game's presents so far). docs/reference/control.md has the commands and errors.
 *
 * The bridge never makes the game wait for a client: all socket work is on the bridge's own thread, and publishing
 * copies a short text under a lock held for no I/O.
 */
#ifndef RELIFT_CONTROL_H
#define RELIFT_CONTROL_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The longest value text and the longest name relift_publish takes (bytes, without the terminator). */
#define RL_CONTROL_VALUE_MAX 4096
#define RL_CONTROL_NAME_MAX 63

/**
 * @brief Whether a client wants a fresh sample now: a subscription is due at this frame, or a `get` or `status` found
 * no value newer than the last frame. False at once (one load) with the bridge off. A mod calls it before it reads
 * the game to make a sample, so a sample nobody asked for costs nothing.
 */
RL_RUNTIME_API bool relift_control_wants(void);

/**
 * @brief Publishes the named value: json is one JSON value (a number, string, object, array, true, false or null) with
 * no line break, made by the caller. Names are letters, digits, `_`, `.` and `-`. The value replaces the one before
 * and is stamped with the current frame. Returns false when it is not taken (the bridge is off, the name or the
 * value is malformed or too long, or 256 names are held). Any thread.
 */
RL_RUNTIME_API bool relift_publish(const char *name, const char *json);

/** @brief Starts the bridge when `control.socket` names a place and it is not running; cheap when it is or is not set. */
RL_RUNTIME_API void rl_control_start(void);

/** @brief Stops the bridge and forgets every value (tests, the end of the program). */
RL_RUNTIME_API void rl_control_stop(void);

/** @brief The path the bridge listens on, "" when it is off. */
RL_RUNTIME_API const char *rl_control_path(void);

#ifdef __cplusplus
}
#endif

#endif
