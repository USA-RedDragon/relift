//! The `zig cc -target wasm32-wasi` link of a lifted program with the runtime
//! sources of its guest and the single-thread WASI host layer.

use std::path::{Path, PathBuf};

use crate::build::tool;
use crate::import::BoxError;
use crate::settings::Settings;

/// What one wasm32-wasip1 program is made of.
pub(crate) struct Program<'a> {
    /// The directory the lifted C is compiled from (the include root of the prelude).
    pub out: &'a Path,
    /// The module to write.
    pub exe: &'a Path,
    /// The lifted units' C files.
    pub lifted: &'a [PathBuf],
    /// The program's own C files (ROM bytes, entry).
    pub prog: &'a [PathBuf],
    /// Include directories, relative to the runtime.
    pub include: &'a [&'a str],
    /// Runtime sources, relative to the runtime.
    pub sources: &'a [&'a str],
    /// Runtime source patterns (one `*` in the file name), relative to the runtime.
    pub globs: &'a [&'a str],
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
        "-mtail-call",
        "-std=gnu11",
        "-O2",
        "-ffp-contract=off",
        "-I.",
    ]);
    for inc in p.include {
        cc.arg("-I").arg(runtime.join(inc));
    }
    for src in [
        "host/wasm/support.c",
        "host/wasm/fiber.c",
        "host/wasm/channel.c",
    ] {
        cc.arg(runtime.join(src));
    }
    for src in p.sources {
        cc.arg(runtime.join(src));
    }
    for pattern in p.globs {
        cc.args(expand(runtime, pattern)?);
    }
    let status = cc
        .current_dir(p.out)
        .args(p.lifted)
        .args(p.prog)
        .arg("-o")
        .arg(p.exe)
        .status()?;
    if !status.success() {
        return Err(format!("zig cc for wasm32-wasip1 failed: {status}").into());
    }
    Ok(true)
}
