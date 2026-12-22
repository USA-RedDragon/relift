//! The `zig cc -target wasm32-wasi` link of a lifted program with the runtime
//! sources of its guest and the WASI host layer.

use std::path::{Path, PathBuf};

use crate::build::tool;
use crate::import::BoxError;
use crate::settings::Settings;

pub(crate) fn save_marker(guest: &str, rom: &[u8]) -> String {
    let digest = relift_gba_formats::checksum::hex(&relift_switch_formats::sha256(rom));
    format!(
        "__attribute__((export_name(\"relift_save_v1_{guest}_{digest}\"))) void rl_wasm_save_id(void) {{}}\n"
    )
}

pub(crate) fn write_settings(
    dir: &Path,
    settings: &[relift_info::Setting],
) -> Result<PathBuf, BoxError> {
    let path = dir.join("game_settings.c");
    relift_cache::write_if_changed(&path, crate::game_settings::generate_c(settings).as_bytes())?;
    Ok(path)
}

pub(crate) fn console_sources(runtime: &Path) -> impl Iterator<Item = PathBuf> {
    include_str!("../../runtime/host/wasm/console-sources.txt")
        .lines()
        .map(|source| runtime.join(source))
}

pub(crate) enum Host {
    /// Single stack with shared settings, menu, input and audio services.
    Console,
    /// Ordered CPU fibers with full core services and launcher stack switching.
    Jspi,
}

pub(crate) struct RuntimePlan<'a> {
    pub include: &'a [&'a str],
    pub sources: &'a [&'a str],
    pub globs: &'a [&'a str],
}

impl RuntimePlan<'_> {
    pub(crate) fn files(&self, runtime: &Path) -> Result<Vec<PathBuf>, BoxError> {
        let mut files: Vec<_> = self.sources.iter().map(|src| runtime.join(src)).collect();
        for pattern in self.globs {
            files.extend(expand(runtime, pattern)?);
        }
        Ok(files)
    }
}

pub(crate) fn browser_shared(runtime: &Path) -> impl Iterator<Item = PathBuf> {
    console_sources(runtime).chain(
        [
            "host/wasm/support.c",
            "host/wasm/fiber.c",
            "host/wasm/channel.c",
        ]
        .map(|src| runtime.join(src)),
    )
}

/// What one wasm32-wasip1 program is made of.
pub(crate) struct Program<'a> {
    pub host: Host,
    /// The directory the lifted C is compiled from (the include root of the prelude).
    pub out: &'a Path,
    /// The module to write.
    pub exe: &'a Path,
    /// The lifted units' C files or compiled objects.
    pub lifted: &'a [PathBuf],
    /// The program's own C files (ROM bytes, entry).
    pub prog: &'a [PathBuf],
    pub runtime: &'a RuntimePlan<'a>,
}

fn expand(runtime: &Path, pattern: &str) -> Result<Vec<PathBuf>, BoxError> {
    let (dir, name) = pattern
        .rsplit_once('/')
        .ok_or("a source pattern has a directory")?;
    let (head, tail) = name
        .split_once('*')
        .ok_or("a source pattern has one star")?;
    let mut files: Vec<PathBuf> = std::fs::read_dir(runtime.join(dir))?
        .filter_map(Result::ok)
        .map(|e| e.path())
        .filter(|p| {
            p.file_name()
                .and_then(|n| n.to_str())
                .is_some_and(|n| n.starts_with(head) && n.ends_with(tail))
        })
        .collect();
    files.sort();
    Ok(files)
}

/// Whether this build of relift can start a C compiler. WebAssembly cannot
/// start processes: there relift stops once the C is written and says so.
pub(crate) fn can_compile() -> bool {
    !cfg!(target_os = "wasi")
}

/// The line a build prints where it stopped with the C written.
pub(crate) fn stopped_at_c(out: &Path) -> String {
    format!(
        "C written to {}; compile it with zig cc on a host that can run one",
        out.join("c").display()
    )
}

/// Compiles and links the program; `false` when this host cannot run a C
/// compiler and nothing was built.
pub(crate) fn compile(
    settings: &Settings,
    runtime: &Path,
    p: &Program<'_>,
) -> Result<bool, BoxError> {
    if !can_compile() {
        return Ok(false);
    }
    let zig = tool(&settings.toolchain.zig, "zig").ok_or("wasm32-wasip1 needs zig cc")?;
    let mut cc = relift_proc::command(zig);
    cc.args([
        "cc",
        "-target",
        "wasm32-wasi",
        "-mcpu=generic",
        "-mtail-call",
        "-std=gnu11",
        "-O2",
        "-ffp-contract=off",
        "-I.",
    ]);
    for inc in p.runtime.include {
        cc.arg("-I").arg(runtime.join(inc));
    }
    let mut inputs = Vec::new();
    match p.host {
        Host::Console => {
            cc.args([
                "-D_GNU_SOURCE",
                "-D_WASI_EMULATED_MMAN",
                "-D_WASI_EMULATED_SIGNAL",
                "-D_WASI_EMULATED_GETPID",
                "-lwasi-emulated-getpid",
                "-lwasi-emulated-mman",
                "-lwasi-emulated-signal",
            ]);
            inputs.extend(browser_shared(runtime));
            &mut cc
        }
        // JSPI preserves Wasm continuations; the launcher also swaps C stacks.
        Host::Jspi => cc.args(["-DRL_WASM_JSPI", "-Wl,--export=__stack_pointer"]),
    };
    inputs.extend(p.runtime.files(runtime)?);
    inputs.extend(p.lifted.iter().chain(p.prog).cloned());
    cc.current_dir(p.out);
    link(&mut cc, p.out, &inputs, &[], p.exe)?;
    Ok(true)
}

pub(crate) fn link(
    cc: &mut std::process::Command,
    work: &Path,
    inputs: &[PathBuf],
    extras: &[PathBuf],
    exe: &Path,
) -> Result<(), BoxError> {
    let lock = relift_cache::lock_file(&work.join("wasi-objects.lock"))?;
    lock.lock()?;
    let object_dir = work.join("obj");
    std::fs::create_dir_all(&object_dir)?;
    let object_dir = object_dir.canonicalize()?;
    let mut objects = Vec::with_capacity(inputs.len());
    for (i, source) in inputs.iter().enumerate() {
        if source.extension().is_some_and(|ext| ext == "o") {
            objects.push(source.canonicalize()?);
            continue;
        }
        let object = object_dir.join(format!("{i}.o"));
        let mut compile = relift_proc::command(cc.get_program());
        compile.args(cc.get_args());
        if let Some(dir) = cc.get_current_dir() {
            compile.current_dir(dir);
        }
        let status = compile
            .arg("-c")
            .arg(source)
            .arg("-o")
            .arg(&object)
            .status()?;
        if !status.success() {
            return Err(format!("zig cc for {} failed: {status}", source.display()).into());
        }
        objects.push(object);
    }
    let work = work.canonicalize()?;
    let archive = work.join("librelift_wasi_objects.a");
    let rsp = work.join("wasi-objects.rsp");
    let response = relift_build::response_file(objects.iter().map(PathBuf::as_path));
    relift_cache::write_if_changed(&rsp, response.as_bytes())?;
    match std::fs::remove_file(&archive) {
        Err(e) if e.kind() != std::io::ErrorKind::NotFound => return Err(e.into()),
        _ => {}
    }
    let mut at = std::ffi::OsString::from("@");
    at.push(&rsp);
    let status = relift_proc::command(cc.get_program())
        .args(["ar", "qcs"])
        .arg(&archive)
        .arg(at)
        .status()?;
    if !status.success() {
        return Err(format!("zig ar for wasm32-wasip1 failed: {status}").into());
    }
    let status = cc
        .arg("-Wl,--whole-archive")
        .arg(&archive)
        .arg("-Wl,--no-whole-archive")
        .args(extras)
        .arg("-o")
        .arg(exe)
        .status()?;
    if !status.success() {
        return Err(format!("zig cc for wasm32-wasip1 failed: {status}").into());
    }
    Ok(())
}
