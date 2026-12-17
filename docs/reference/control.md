# Control bridge

A local socket in the game's process that tools, tests and coding agents read the game's published values from. A guest
layer or a bundled mod publishes named values; a client reads them once or subscribes to them. It is off unless the
setting `control.socket` (`RELIFT_CONTROL`) names where to listen; the log then says `control: listening on <path>`, or
`control: off (<reason>)`.

## Where it listens

| Host | `control.socket` | Rules |
|---|---|---|
| Linux, macOS, Android | A Unix socket path | The socket is mode 0600. Its folder must be yours and closed to group and others (not a shared `/tmp`). A client of another user is refused. A file that is not a socket is never replaced, nor is a socket a live process answers on; a stale socket is removed |
| Windows | A pipe name (`\\.\pipe\<name>`, a bare name gets the prefix) | The pipe refuses remote clients, claims its name first, and its security descriptor gives the creating user and the system access and no one else |
| PlayStation 4 | Not available | The experimental GameCube host does not build the control bridge |

The game never waits for a client: all socket work is on the bridge's own thread. At most 8 clients; a request line is at
most 64 KB (`too_long`); a client that does not read for a second is dropped.

## Publishing (mods and guest layers)

```c
if (relift_control_wants())
    relift_publish("demo.state", "{\"map\":\"Workshop\",\"life\":12}");
```

`relift_publish(name, json)` takes one JSON value of at most 4096 bytes with no line break; names are letters, digits,
`_`, `.` and `-` (63 at most); 256 names at most. It returns false when the bridge is off or the name or value is not
accepted. `relift_control_wants()` is one load: true while a subscription is due or a `get` or `status` found nothing
newer, so a sample nobody asked for costs nothing. Both are in `relift/control.h` and in `relift/mod.h`.

## Protocol

Newline-delimited JSON: one request object a line, one reply a line with the request's `id` (any JSON value, `null` when
absent), `ok` and `frame` (the game's presents so far). Lines with an `event` key and no `ok` are subscription events.
Replies and events may interleave: match replies by `id`.

| `cmd` | Arguments | Reply fields |
|---|---|---|
| `status` | none | `protocol` (1), `fps`, `uptime`, `clients`, `values` (every published value) |
| `get` | `name` | `name`, `at` (the frame it was published), `value`; `not_found` |
| `list` | none | `names` |
| `subscribe` | `every` (presents, 1 to 216000, default 60), `watch` (a list of at most 32 names; none: every value), `changed` (default false) | `every`, `changed`, `watch` |
| `unsubscribe` | none | none |

A subscription sends `{"event":"values","frame":N,"values":{...}}` at most every `every` presents, once a watched value
was published since the last event. With `changed`, the first event carries every watched value (the baseline) and later
events only those whose value changed, and none when nothing did. A new `subscribe` replaces the old one.

Errors: `{"id":7,"ok":false,"frame":5400,"error":"bad_request","message":"..."}` with `bad_json` (not JSON, `id` null),
`too_long`, `bad_request` (not an object, no `cmd`, `id` over 200 characters, a bad argument), `unknown_cmd`,
`not_found` and `busy` (too many clients).

Tests: `runtime/core/tests/test_control.c` drives the protocol on plain lines and a client over the real socket; the
Windows pipe (`core/control_win.c`) is compiled for x86_64 and aarch64 with `zig cc -target <arch>-windows-gnu`.
