//! Source sets for the vendored WASI preview 1 backend.

/// Source groups from libuv CMakeLists.txt.
const COMMON: &[&str] = &[
    "fs-poll",
    "idna",
    "inet",
    "random",
    "strscpy",
    "strtok",
    "thread-common",
    "threadpool",
    "timer",
    "uv-common",
    "uv-data-getter-setters",
    "version",
];
const UNIX: &[&str] = &[
    "unix/async",
    "unix/core",
    "unix/dl",
    "unix/fs",
    "unix/getaddrinfo",
    "unix/getnameinfo",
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
    "unix/proctitle",
];
const LINUX: &[&str] = &[
    "unix/linux",
    "unix/procfs-exepath",
    "unix/random-getrandom",
    "unix/random-sysctl-linux",
];

const DARWIN: &[&str] = &[
    "unix/darwin-proctitle",
    "unix/darwin",
    "unix/fsevents",
    "unix/bsd-ifaddrs",
    "unix/kqueue",
    "unix/random-getentropy",
];
const WINDOWS: &[&str] = &[
    "win/async",
    "win/core",
    "win/detect-wakeup",
    "win/dl",
    "win/error",
    "win/fs",
    "win/fs-event",
    "win/getaddrinfo",
    "win/getnameinfo",
    "win/handle",
    "win/loop-watcher",
    "win/pipe",
    "win/thread",
    "win/poll",
    "win/process",
    "win/process-stdio",
    "win/signal",
    "win/snprintf",
    "win/stream",
    "win/tcp",
    "win/tty",
    "win/udp",
    "win/util",
    "win/winapi",
    "win/winsock",
];

/// Files for the destination OS, independent of the build machine.
#[must_use]
pub fn uv(os: &str) -> Option<Vec<&'static str>> {
    let mut files = COMMON.to_vec();
    if os != "windows" {
        files.extend_from_slice(UNIX);
    }
    match os {
        "windows" => files.extend_from_slice(WINDOWS),
        "macos" => files.extend_from_slice(DARWIN),
        "android" | "linux" => {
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
