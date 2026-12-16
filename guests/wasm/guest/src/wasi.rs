//! Source sets for the vendored WASI preview 1 backend.

/// The libuv sources the WASI backend links, per host, relative to
/// `runtime/third_party/libuv/src`. This is the closure of the libuv
/// functions uvwasi calls, so the shipped tree holds these and nothing
/// else: no dlopen, no file-system events, no process title on macOS
/// (upstream's `no-proctitle` and a relift stub stand in), no Windows sources yet.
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

/// Files for the destination OS, independent of the build machine. Windows
/// has none: libuv's Windows sources load libraries by name, which a release
/// build may not do.
#[must_use]
pub fn uv(os: &str) -> Option<Vec<&'static str>> {
    let mut files = COMMON.to_vec();
    files.extend_from_slice(UNIX);
    match os {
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
