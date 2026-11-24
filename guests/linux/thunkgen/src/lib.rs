//! relift-linux-thunkgen: generates the thunks that let a lifted i386 Linux
//! program call the host's own 64-bit libraries.
//!
//! The generator reads a library's interface twice, once as the guest's
//! compiler sees it (i386) and once as the host's (x86-64), from its
//! headers through clang ([`cparse`]) or from an API registry, computes both
//! data layouts ([`abi`]) and emits C: one thunk per function with the
//! lifted-code signature, converters for every structure whose layout
//! differs, and layout checks compiled for both targets. What the C types
//! cannot say (buffer lengths, directions, callbacks, ownership) comes from
//! the library's annotation file. Design: `.work/design/017-thunkgen.md`.

pub mod abi;
pub mod check;
pub mod config;
pub mod cparse;
pub mod ctype;
pub mod emit;
pub mod glxml;
pub mod model;
pub mod verify;

use std::fmt;

use sha2::{Digest, Sha256};

/// A generator error: a message for the user.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Error(pub String);

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for Error {}

/// One output file: its name inside the library's output directory and its text.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct File {
    /// File name.
    pub name: String,
    /// Contents.
    pub text: String,
}

/// Checks the headers against the annotation file's sha256 pins.
///
/// # Errors
///
/// A pinned header is missing or has other contents.
pub fn check_pins(cfg: &config::Config, env: &Env) -> Result<(), Error> {
    for (h, want) in &cfg.library.sha256 {
        let path = std::path::Path::new(&env.include).join(h);
        let bytes = std::fs::read(&path).map_err(|e| Error(format!("{}: {e}", path.display())))?;
        let got: String = Sha256::digest(&bytes)
            .iter()
            .map(|b| format!("{b:02x}"))
            .collect();
        if &got != want {
            return Err(Error(format!(
                "{} has sha256 {got}; the annotations pin {want} ({})",
                path.display(),
                cfg.library.package
            )));
        }
    }
    if !cfg.library.tree_sha256.is_empty() {
        let got = tree_sha256(cfg, env)?;
        if got != cfg.library.tree_sha256 {
            return Err(Error(format!(
                "the headers under {} hash to {got}; the annotations pin {} ({})",
                env.include, cfg.library.tree_sha256, cfg.library.package
            )));
        }
    }
    Ok(())
}

/// The sha256 of every file under the library's own header paths: of the
/// lines `<sha256 of the file>  <path under the include directory>`, sorted.
///
/// # Errors
///
/// A path cannot be read.
pub fn tree_sha256(cfg: &config::Config, env: &Env) -> Result<String, Error> {
    let root = std::path::Path::new(&env.include);
    let mut lines = Vec::new();
    let mut stack: Vec<std::path::PathBuf> = cfg.library.own.iter().map(|o| root.join(o)).collect();
    while let Some(p) = stack.pop() {
        if p.is_dir() {
            let rd = std::fs::read_dir(&p).map_err(|e| Error(format!("{}: {e}", p.display())))?;
            for e in rd {
                stack.push(
                    e.map_err(|e| Error(format!("{}: {e}", p.display())))?
                        .path(),
                );
            }
        } else {
            let bytes = std::fs::read(&p).map_err(|e| Error(format!("{}: {e}", p.display())))?;
            let rel = p
                .strip_prefix(root)
                .unwrap_or(&p)
                .to_string_lossy()
                .into_owned();
            lines.push(format!("{}  {rel}\n", sha256_hex(&bytes)));
        }
    }
    lines.sort();
    Ok(sha256_hex(lines.concat().as_bytes()))
}

fn sha256_hex(b: &[u8]) -> String {
    Sha256::digest(b)
        .iter()
        .map(|x| format!("{x:02x}"))
        .collect()
}

/// Where to find the tools and headers.
#[derive(Clone, Debug)]
pub struct Env {
    /// The zig executable.
    pub zig: std::path::PathBuf,
    /// The include directory the library's headers are in.
    pub include: String,
    /// A scratch directory for clang's probe sources.
    pub work: std::path::PathBuf,
}

/// Parses a library's headers for both targets and generates its files:
/// `tg_<lib>.c` (the thunks), `tg_<lib>_layout_<abi>.c` (layout checks to
/// compile for each target against the headers) and `tg_<lib>.txt` (what
/// was wrapped and what was left out, and why).
pub fn generate(cfg: &config::Config, env: &Env) -> Result<Vec<File>, Error> {
    check_pins(cfg, env)?;
    let mut cfg = cfg.clone();
    let mut own: Vec<String> = cfg
        .library
        .own
        .iter()
        .map(|o| format!("{}/{o}", env.include))
        .collect();
    let mut dirs = vec![env.include.clone()];
    let mut headers = cfg.library.headers.clone();
    if let Some(reg) = cfg.library.registry.clone() {
        let path = std::path::Path::new(&env.include).join(&reg.file);
        let xml = std::fs::read_to_string(&path)
            .map_err(|e| Error(format!("{}: {e}", path.display())))?;
        let gl = glxml::select(&xml, &reg.api, &reg.features)?;
        let dir = env.work.join(format!("{}-registry", cfg.library.name));
        let name = format!("tg_{}_registry.h", cfg.library.name);
        std::fs::create_dir_all(&dir).map_err(|e| Error(format!("{}: {e}", dir.display())))?;
        relift_cache::write_if_changed(&dir.join(&name), gl.header.as_bytes())
            .map_err(|e| Error(format!("{}: {e}", dir.display())))?;
        let d = dir.to_string_lossy().into_owned();
        own = vec![format!("{d}/{name}")];
        dirs.insert(0, d);
        headers = vec![name];
        for (f, p, l) in gl.lens {
            cfg.funcs.entry(f).or_default().len.entry(p).or_insert(l);
        }
    }
    let cfg = &cfg;
    let lib = &cfg.library;
    let mut apis = Vec::new();
    let mut files = Vec::new();
    for a in [abi::I386, abi::X86_64] {
        let inp = cparse::Input {
            zig: &env.zig,
            target: a.triple,
            include_dirs: &dirs,
            defines: &lib.defines,
            headers: &headers,
            own: &own,
            work: &env.work,
        };
        let api = cparse::parse(&cparse::dump(&inp)?, &own)?;
        let (body, _, _) = check::asserts(a, &api);
        let mut text = format!(
            "/** @file\n * @brief Generated by relift-thunkgen: {} layouts of {} (compile with -target {} against the headers). Do not edit.\n */\n",
            a.name, lib.soname, a.triple
        );
        for d in &lib.defines {
            let (n, v) = d.split_once('=').unwrap_or((d, "1"));
            text.push_str(&format!("#define {n} {v}\n"));
        }
        for h in &headers {
            text.push_str(&format!("#include <{h}>\n"));
        }
        text.push_str("#include <stddef.h>\n\n");
        text.push_str(&body);
        files.push(File {
            name: format!("tg_{}_layout_{}.c", lib.name, a.name),
            text,
        });
        apis.push(api);
    }
    let out = emit::emit(&apis[0], &apis[1], cfg)?;
    let mut report = format!("{}: {} wrapped\n", lib.soname, out.wrapped.len());
    for n in &out.wrapped {
        report.push_str(&format!("  {n}\n"));
    }
    report.push_str(&format!(
        "lifted from the guest library: {}\n",
        out.lifted.len()
    ));
    for n in &out.lifted {
        report.push_str(&format!("  {n}\n"));
    }
    report.push_str(&format!("left out: {}\n", out.left_out.len()));
    for (n, why) in &out.left_out {
        report.push_str(&format!("  {n}: {why}\n"));
    }
    files.insert(
        0,
        File {
            name: format!("tg_{}.c", lib.name),
            text: out.thunks,
        },
    );
    files.push(File {
        name: format!("tg_{}.txt", lib.name),
        text: report,
    });
    Ok(files)
}
