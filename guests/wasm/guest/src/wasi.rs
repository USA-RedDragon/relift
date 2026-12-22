//! Source sets for the vendored WASI preview 1 backend.

pub const NATIVE_BRIDGE_SOURCE: &str = "cpus/wasm/wasi.c";

/// The shared part of the libuv source set used by uvwasi.
const COMMON: &[&str] = &[
    "fs-poll",
    "inet",
    "random",
    "strscpy",
    "strtok",
    "threadpool",
    "timer",
    "uv-common",
    "uv-data-getter-setters",
];
const UNIX: &[&str] = &[
    "unix/async",
    "unix/core",
    "unix/fs",
    "unix/loop-watcher",
    "unix/loop",
    "unix/pipe",
    "unix/poll",
    "unix/process",
    "unix/random-devurandom",
    "unix/signal",
    "unix/stream",
    "unix/tcp",
    "unix/thread",
    "unix/tty",
    "unix/udp",
];
const LINUX: &[&str] = &[
    "unix/proctitle",
    "unix/linux",
    "unix/random-getrandom",
    "unix/random-sysctl-linux",
];
const DARWIN: &[&str] = &[
    "unix/no-proctitle",
    "unix/relift-no-fsevents",
    "unix/darwin",
    "unix/kqueue",
    "unix/random-getentropy",
];

const WINDOWS_BRIDGE_SOURCE: &str = "guests/wasm/run/winapi.c";

const WINDOWS: &[&str] = &[
    "idna",
    "win/async",
    "win/core",
    "win/detect-wakeup",
    "win/error",
    "win/fs",
    "win/fs-event",
    "win/getaddrinfo",
    "win/handle",
    "win/loop-watcher",
    "win/pipe",
    "win/poll",
    "win/process",
    "win/process-stdio",
    "win/signal",
    "win/stream",
    "win/tcp",
    "win/thread",
    "win/tty",
    "win/udp",
    "win/util",
    "win/winsock",
];

/// Extra native bridge source for the destination OS.
#[must_use]
pub fn platform_bridge(os: &str) -> Option<&'static str> {
    (os == "windows").then_some(WINDOWS_BRIDGE_SOURCE)
}

/// libuv source stems for the destination OS, relative to `runtime/third_party/libuv/src`.
#[must_use]
pub fn uv(os: &str) -> Option<Vec<&'static str>> {
    let mut files = COMMON.to_vec();
    match os {
        "windows" => files.extend_from_slice(WINDOWS),
        "macos" => {
            files.extend_from_slice(UNIX);
            files.extend_from_slice(DARWIN);
        }
        "android" | "linux" => {
            files.extend_from_slice(UNIX);
            files.extend_from_slice(LINUX);
            if os == "android" {
                files.push("unix/random-getentropy");
            }
        }
        _ => return None,
    }
    Some(files)
}

/// uvwasi implementation files, relative to its src directory.
pub const UVWASI: &[&str] = &[
    "clocks",
    "fd_table",
    "path_resolver",
    "poll_oneoff",
    "sync_helpers",
    "uv_mapping",
    "uvwasi",
    "wasi_rights",
    "wasi_serdes",
];
