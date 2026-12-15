//! Builds lifted modules with the wasm runtime layer into programs.

use std::path::{Path, PathBuf};

use relift_wasm::Built;

/// A fresh scratch folder under the test target folder.
pub fn scratch(name: &str) -> PathBuf {
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("{name}-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch folder is creatable");
    dir
}

/// Whether clang is on `PATH`.
pub fn have_clang() -> bool {
    relift_proc::command("clang")
        .arg("--version")
        .output()
        .is_ok_and(|o| o.status.success())
}

/// libuv's sources for Linux, as its CMakeLists.txt lists them.
const UV_LINUX: &[&str] = &[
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
    "unix/linux",
    "unix/procfs-exepath",
    "unix/random-getrandom",
    "unix/random-sysctl-linux",
];

const UVWASI: &[&str] = &[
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

static WASI_LIB: std::sync::OnceLock<PathBuf> = std::sync::OnceLock::new();

/// uvwasi and libuv compiled once per test process into an archive.
fn wasi_lib() -> PathBuf {
    WASI_LIB
        .get_or_init(|| {
            let tp = runtime().join("third_party");
            let dir = scratch("wasm-uvwasi");
            let mut jobs: Vec<(PathBuf, Vec<String>)> = Vec::new();
            let uv_inc = format!("-I{}", tp.join("libuv/include").display());
            for s in UV_LINUX {
                jobs.push((
                    tp.join(format!("libuv/src/{s}.c")),
                    vec![
                        uv_inc.clone(),
                        format!("-I{}", tp.join("libuv/src").display()),
                        "-D_GNU_SOURCE".into(),
                        "-D_POSIX_C_SOURCE=200112".into(),
                        "-D_FILE_OFFSET_BITS=64".into(),
                        "-D_LARGEFILE_SOURCE".into(),
                    ],
                ));
            }
            for s in UVWASI {
                jobs.push((
                    tp.join(format!("uvwasi/src/{s}.c")),
                    vec![
                        uv_inc.clone(),
                        format!("-I{}", tp.join("uvwasi/include").display()),
                    ],
                ));
            }
            let objs: Vec<PathBuf> = (0..jobs.len())
                .map(|i| dir.join(format!("u{i}.o")))
                .collect();
            let next = std::sync::atomic::AtomicUsize::new(0);
            std::thread::scope(|sc| {
                for _ in 0..8 {
                    sc.spawn(|| {
                        loop {
                            let i = next.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                            let Some((src, flags)) = jobs.get(i) else {
                                break;
                            };
                            let out = relift_proc::command("clang")
                                .args(["-std=gnu11", "-O2", "-w", "-fno-strict-aliasing", "-c"])
                                .args(flags)
                                .arg(src)
                                .arg("-o")
                                .arg(&objs[i])
                                .output()
                                .expect("clang runs");
                            assert!(
                                out.status.success(),
                                "{}: {}",
                                src.display(),
                                String::from_utf8_lossy(&out.stderr)
                            );
                        }
                    });
                }
            });
            let lib = dir.join("libuvwasi.a");
            let out = relift_proc::command("ar")
                .arg("rcs")
                .arg(&lib)
                .args(&objs)
                .output()
                .expect("ar runs");
            assert!(out.status.success(), "ar failed");
            lib
        })
        .clone()
}

fn runtime() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../runtime")
}

/// Writes `built` and `main` (the C of `main.c`) into `dir`, compiles them
/// with the wasm layer at `RELIFT_WASM_OPT` (default `-O1`) and links
/// `dir/prog`. Panics with clang's output when a compile fails.
pub fn build(dir: &Path, built: &Built, main: &str) -> PathBuf {
    build_with(dir, built, &[], main)
}

/// As [`build`], with more lifted modules in the program, each in a folder
/// of its own named by its prefix.
pub fn build_with(dir: &Path, built: &Built, extra: &[(&str, &Built)], main: &str) -> PathBuf {
    let rt = runtime();
    let mut sources = Vec::new();
    for (prefix, b) in extra {
        let sub = dir.join(prefix);
        std::fs::create_dir_all(&sub).expect("makes the module folder");
        for f in b
            .files
            .iter()
            .map(|f| (f.name.as_str(), f.text.as_str()))
            .chain([("module.c", b.module_c.as_str())])
        {
            let p = sub.join(f.0);
            relift_cache::write_if_changed(&p, f.1.as_bytes()).expect("writes");
            if f.0.ends_with(".c") {
                sources.push(p);
            }
        }
    }
    for f in &built.files {
        let p = dir.join(&f.name);
        relift_cache::write_if_changed(&p, f.text.as_bytes()).expect("writes");
        if f.name.ends_with(".c") {
            sources.push(p);
        }
    }
    for (name, text) in [("module.c", built.module_c.as_str()), ("main.c", main)] {
        let p = dir.join(name);
        relift_cache::write_if_changed(&p, text.as_bytes()).expect("writes");
        sources.push(p);
    }
    sources.push(rt.join("cpus/wasm/wasm.c"));
    sources.push(rt.join("cpus/wasm/wasi.c"));
    let exe = dir.join("prog");
    let mut cmd = relift_proc::command("clang");
    let opt = std::env::var("RELIFT_WASM_OPT").unwrap_or_else(|_| "-O1".into());
    cmd.arg(opt);
    cmd.args([
        "-std=gnu11",
        "-w",
        "-ffp-contract=off",
        "-fno-fast-math",
        "-D_GNU_SOURCE",
    ]);
    cmd.arg(format!("-I{}", rt.join("core/include").display()));
    cmd.arg(format!("-I{}", rt.join("cpus/wasm/include").display()));
    cmd.arg(format!("-I{}", rt.join("cpus/wasm").display()));
    cmd.arg(format!(
        "-I{}",
        rt.join("third_party/uvwasi/include").display()
    ));
    cmd.arg(format!("-I{}", dir.display()));
    cmd.args(&sources);
    cmd.arg(wasi_lib());
    cmd.args(["-lm", "-lpthread", "-ldl", "-o"]).arg(&exe);
    let out = cmd.output().expect("clang runs");
    assert!(
        out.status.success(),
        "clang failed:\n{}",
        String::from_utf8_lossy(&out.stderr)
    );
    exe
}
