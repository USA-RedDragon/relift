//! The identity of the code that decides what an analysis or an emit makes
//! of a module: the sources of the analyzer, the lifter, the CPU and guest
//! crates they link, and the relift glue that feeds them.
//!
//! Shared by `build.rs` (which bakes the hash into the binary) and the tests
//! that prove which changes move it. A change to anything else (settings,
//! the shader translator, packaging, the runtime) leaves it alone, so the
//! caches keyed on it survive.

use std::collections::BTreeSet;
use std::fs;
use std::io;
use std::path::{Path, PathBuf};

/// Bump when the meaning of a cache entry changes without a source change
/// (2: Rust comments are left out).
pub const FORMAT: u32 = 2;

/// The crates whose whole folder is hashed, relative to the workspace root:
/// the transitive closure of `relift-analyze`, `relift-emit`, `relift-guest`
/// and every CPU, guest, analyzer and format crate.
pub const CRATES: &[&str] = &[
    "core/analyze",
    "core/cache",
    "core/emit",
    "core/guest",
    "core/ir",
    "core/liftcache",
    "core/names",
    "core/native",
    "core/objfile",
    "core/proc",
    "core/rtables",
    "cpus/arm32",
    "cpus/arm32/analyze",
    "cpus/arm64",
    "cpus/mips",
    "cpus/ppc",
    "cpus/rsp",
    "cpus/sm83",
    "cpus/x86",
    "cpus/x86/rt",
    "cpus/x86/templates/32-base-0",
    "cpus/x86/templates/32-base-1",
    "cpus/x86/templates/32-base-2",
    "cpus/x86/templates/32-m0f-0",
    "cpus/x86/templates/32-m0f-1",
    "cpus/x86/templates/32-m0f-2",
    "cpus/x86/templates/32-m0f38-0",
    "cpus/x86/templates/32-m0f3a-0",
    "cpus/x86/templates/32-shared",
    "cpus/x86/templates/32-sys",
    "cpus/x86/templates/32-v0f-0",
    "cpus/x86/templates/32-v0f-1",
    "cpus/x86/templates/32-v0f-2",
    "cpus/x86/templates/32-v0f38-0",
    "cpus/x86/templates/32-v0f38-1",
    "cpus/x86/templates/32-v0f3a-0",
    "cpus/x86/templates/64-base-0",
    "cpus/x86/templates/64-base-1",
    "cpus/x86/templates/64-base-2",
    "cpus/x86/templates/64-base-3",
    "cpus/x86/templates/64-m0f-0",
    "cpus/x86/templates/64-m0f-1",
    "cpus/x86/templates/64-m0f-2",
    "cpus/x86/templates/64-m0f-3",
    "cpus/x86/templates/64-m0f38-0",
    "cpus/x86/templates/64-m0f3a-0",
    "cpus/x86/templates/64-shared",
    "cpus/x86/templates/64-v0f-0",
    "cpus/x86/templates/64-v0f-1",
    "cpus/x86/templates/64-v0f-2",
    "cpus/x86/templates/64-v0f38-0",
    "cpus/x86/templates/64-v0f38-1",
    "cpus/x86/templates/64-v0f3a-0",
    "cpus/z80",
    "cpus/tlcs900h",
    "guests/gb/analyze",
    "guests/gb/formats",
    "guests/gb/guest",
    "guests/gba/analyze",
    "guests/gba/formats",
    "guests/gba/guest",
    "guests/linux/guest",
    "guests/n64/analyze",
    "guests/n64/formats",
    "guests/n64/guest",
    "guests/nds/analyze",
    "guests/nds/formats",
    "guests/nds/guest",
    "guests/ngp/analyze",
    "guests/ngp/formats",
    "guests/ngp/guest",
    "guests/sms/formats",
    "guests/sms/guest",
    "guests/switch/formats",
    "guests/switch/guest",
];

/// Folders of the `relift` crate itself that shape what is lifted.
pub const GLUE: &[&str] = &["relift/src/a64", "relift/src/mods"];

/// The crates that decide what the Linux guest's analysis and emit make:
/// the transitive closure of `relift-linux` (the test
/// `every_crate_the_linux_guest_links_is_in_its_hash` keeps it so). A
/// change to another guest or CPU leaves the Linux caches alone.
pub const LINUX_CRATES: &[&str] = &[
    "core/analyze",
    "core/cache",
    "core/emit",
    "core/guest",
    "core/ir",
    "core/liftcache",
    "core/native",
    "core/objfile",
    "core/proc",
    "core/rtables",
    "cpus/arm32",
    "cpus/arm64",
    "cpus/ppc",
    "cpus/x86",
    "cpus/x86/rt",
    "cpus/x86/templates/32-base-0",
    "cpus/x86/templates/32-base-1",
    "cpus/x86/templates/32-base-2",
    "cpus/x86/templates/32-m0f-0",
    "cpus/x86/templates/32-m0f-1",
    "cpus/x86/templates/32-m0f-2",
    "cpus/x86/templates/32-m0f38-0",
    "cpus/x86/templates/32-m0f3a-0",
    "cpus/x86/templates/32-shared",
    "cpus/x86/templates/32-sys",
    "cpus/x86/templates/32-v0f-0",
    "cpus/x86/templates/32-v0f-1",
    "cpus/x86/templates/32-v0f-2",
    "cpus/x86/templates/32-v0f38-0",
    "cpus/x86/templates/32-v0f38-1",
    "cpus/x86/templates/32-v0f3a-0",
    "cpus/x86/templates/64-base-0",
    "cpus/x86/templates/64-base-1",
    "cpus/x86/templates/64-base-2",
    "cpus/x86/templates/64-base-3",
    "cpus/x86/templates/64-m0f-0",
    "cpus/x86/templates/64-m0f-1",
    "cpus/x86/templates/64-m0f-2",
    "cpus/x86/templates/64-m0f-3",
    "cpus/x86/templates/64-m0f38-0",
    "cpus/x86/templates/64-m0f3a-0",
    "cpus/x86/templates/64-shared",
    "cpus/x86/templates/64-v0f-0",
    "cpus/x86/templates/64-v0f-1",
    "cpus/x86/templates/64-v0f-2",
    "cpus/x86/templates/64-v0f38-0",
    "cpus/x86/templates/64-v0f38-1",
    "cpus/x86/templates/64-v0f3a-0",
    "guests/linux/guest",
];

/// The files beside its crates that feed the Linux guest's lifting: its
/// driver (emit options, the cold copy).
pub const LINUX_GLUE_FILES: &[&str] = &["guests/linux/stage/src/lib.rs"];

/// The crates whose dependency closure decides what the Switch guest's
/// analysis and emit make. The closure, not a list, is hashed
/// ([`switch_crates`]): a change to the shared core (`core/emit`, `core/ir`)
/// moves it, one to another CPU or guest (ppc, n64, linux) does not.
pub const SWITCH_ROOTS: &[&str] = &[
    "core/analyze",
    "core/emit",
    "core/liftcache",
    "core/patch",
    "cpus/arm64",
    "guests/switch/guest",
];

fn workspace_path(root: &Path, name: &str) -> io::Result<String> {
    let ws = fs::read_to_string(root.join("Cargo.toml"))?;
    ws.lines()
        .find(|l| l.starts_with(&format!("{name} = ")))
        .and_then(|l| l.split("path = \"").nth(1))
        .and_then(|r| r.split('"').next())
        .map(String::from)
        .ok_or_else(|| io::Error::other(format!("{name} has no path in the workspace manifest")))
}

/// The relift crates `krate` links (not its dev-dependencies): the folder of
/// each, relative to `root`.
fn deps_of(root: &Path, krate: &str) -> io::Result<BTreeSet<String>> {
    let t = fs::read_to_string(root.join(krate).join("Cargo.toml"))?;
    let mut out = BTreeSet::new();
    let mut on = false;
    for line in t.lines() {
        if line.starts_with('[') {
            on = line.contains("dependencies") && !line.contains("dev-dependencies");
        } else if on
            && line.starts_with("relift-")
            && let Some(n) = line.split(['=', ' ']).next()
        {
            let own = line
                .split("path = \"")
                .nth(1)
                .and_then(|r| r.split('"').next());
            out.insert(match own {
                Some(rel) => normal(&Path::new(krate).join(rel)),
                None => workspace_path(root, n)?,
            });
        }
    }
    Ok(out)
}

fn normal(p: &Path) -> String {
    let mut parts: Vec<String> = Vec::new();
    for c in p.components() {
        match c.as_os_str().to_string_lossy().as_ref() {
            "." => {}
            ".." => {
                parts.pop();
            }
            o => parts.push(o.to_string()),
        }
    }
    parts.join("/")
}

/// `roots` and every relift crate they link, transitively, sorted: the
/// folders under `root`.
///
/// # Errors
///
/// A manifest cannot be read.
pub fn closure(root: &Path, roots: &[&str]) -> io::Result<Vec<String>> {
    let mut seen = BTreeSet::new();
    let mut todo: Vec<String> = roots.iter().map(|r| (*r).to_string()).collect();
    while let Some(c) = todo.pop() {
        if seen.insert(c.clone()) {
            todo.extend(deps_of(root, &c)?);
        }
    }
    Ok(seen.into_iter().collect())
}

/// The crates [`switch_hash`] reads: the closure of [`SWITCH_ROOTS`].
///
/// # Errors
///
/// A manifest cannot be read.
pub fn switch_crates(root: &Path) -> io::Result<Vec<String>> {
    closure(root, SWITCH_ROOTS)
}

/// [`hash`] of the Switch guest's lifting sources only: the dependency
/// closure of [`SWITCH_ROOTS`] and the same glue.
///
/// # Errors
///
/// A manifest, folder or file cannot be read.
pub fn switch_hash(root: &Path) -> io::Result<[u8; 32]> {
    let crates = switch_crates(root)?;
    let dirs: Vec<&str> = crates
        .iter()
        .map(String::as_str)
        .chain(GLUE.iter().copied())
        .collect();
    hash_files(root, &files_of(root, dirs.iter(), &[])?)
}

pub fn orbis_crates(root: &Path) -> io::Result<Vec<String>> {
    closure(root, &["guests/orbis/guest"])
}

pub fn orbis_hash(root: &Path) -> io::Result<[u8; 32]> {
    let crates = orbis_crates(root)?;
    let dirs: Vec<&str> = crates.iter().map(String::as_str).collect();
    hash_files_with(
        root,
        &files_of(
            root,
            dirs.iter(),
            &[
                "Cargo.toml",
                "Cargo.lock",
                "guests/orbis/stage/src/modules.rs",
            ],
        )?,
        false,
    )
}

fn skip(rel: &str) -> bool {
    rel.split('/')
        .any(|c| matches!(c, "target" | "tests" | "benches" | ".git"))
        || Path::new(rel).extension().is_some_and(|e| e == "md")
}

fn walk(
    root: &Path,
    dir: &Path,
    out: &mut BTreeSet<PathBuf>,
    nested: &BTreeSet<PathBuf>,
) -> io::Result<()> {
    for e in fs::read_dir(dir)? {
        let e = e?;
        let p = e.path();
        let rel = p
            .strip_prefix(root)
            .unwrap_or(&p)
            .to_string_lossy()
            .replace('\\', "/");
        if skip(&rel) {
            continue;
        }
        if e.file_type()?.is_dir() {
            if p.join("Cargo.toml").exists() && !nested.contains(&p) {
                continue;
            }
            walk(root, &p, out, nested)?;
        } else {
            out.insert(p);
        }
    }
    Ok(())
}

/// The files [`hash`] reads under the workspace `root`, sorted.
///
/// # Errors
///
/// A listed folder cannot be read.
pub fn files(root: &Path) -> io::Result<Vec<PathBuf>> {
    files_of(root, CRATES.iter().chain(GLUE), &[])
}

/// The files of the folders `dirs` (a nested crate not among them left out)
/// and the single files `single` under `root`, sorted.
fn files_of<'a>(
    root: &Path,
    dirs: impl Iterator<Item = &'a &'a str>,
    single: &[&str],
) -> io::Result<Vec<PathBuf>> {
    let listed: BTreeSet<PathBuf> = dirs.map(|c| root.join(c)).collect();
    let mut out = BTreeSet::new();
    for c in &listed {
        walk(root, c, &mut out, &listed)?;
    }
    out.extend(single.iter().map(|f| root.join(f)));
    Ok(out.into_iter().collect())
}

/// The SHA-256 of [`FORMAT`] and every file of [`files`], by relative name
/// and content (a Rust file's without its comments, [`strip_comments`]).
///
/// # Errors
///
/// A listed folder or file cannot be read.
pub fn hash(root: &Path) -> io::Result<[u8; 32]> {
    hash_files(root, &files(root)?)
}

/// [`hash`] of the Linux guest's lifting sources only: [`LINUX_CRATES`]
/// and [`LINUX_GLUE_FILES`].
///
/// # Errors
///
/// A listed folder or file cannot be read.
pub fn linux_hash(root: &Path) -> io::Result<[u8; 32]> {
    hash_files(
        root,
        &files_of(root, LINUX_CRATES.iter(), LINUX_GLUE_FILES)?,
    )
}

/// Additional lifting inputs for the GameCube guest, including the GPU
/// front end used by the boot trace.
pub const GC_CRATES: &[&str] = &[
    "guests/gc/guest",
    "guests/gc/formats",
    "gpus/flipper",
    "gpus/nv",
];

/// Hash the GameCube-specific inputs alongside the shared lifting hash.
///
/// # Errors
/// A lifting source cannot be read.
pub fn gc_hash(root: &Path) -> io::Result<[u8; 32]> {
    hash_files(root, &files_of(root, GC_CRATES.iter(), &[])?)
}

fn hash_files(root: &Path, files: &[PathBuf]) -> io::Result<[u8; 32]> {
    hash_files_with(root, files, true)
}

fn hash_files_with(root: &Path, files: &[PathBuf], strip: bool) -> io::Result<[u8; 32]> {
    use sha2::{Digest as _, Sha256};
    let mut h = Sha256::new();
    h.update(FORMAT.to_le_bytes());
    for f in files {
        let rel = f
            .strip_prefix(root)
            .unwrap_or(f)
            .to_string_lossy()
            .replace('\\', "/");
        h.update((rel.len() as u64).to_le_bytes());
        h.update(rel.as_bytes());
        let mut b = fs::read(f)?;
        if strip
            && f.extension().is_some_and(|e| e == "rs")
            && let Ok(text) = std::str::from_utf8(&b)
        {
            b = strip_comments(text).into_bytes();
        }
        h.update((b.len() as u64).to_le_bytes());
        h.update(&b);
    }
    Ok(h.finalize().into())
}

/// `text` (Rust source) without its comments, doc comments included, and
/// without the blank lines and trailing spaces they leave: what the compiler
/// reads, so a comment-only change keeps the hash. Strings, raw strings,
/// byte strings and character literals are kept whole, so a `//` or `/*`
/// inside one is not taken for a comment.
pub fn strip_comments(text: &str) -> String {
    let b = text.as_bytes();
    let mut out = Vec::with_capacity(b.len());
    let mut i = 0;
    while i < b.len() {
        let c = b[i];
        if c == b'/' && b.get(i + 1) == Some(&b'/') {
            while i < b.len() && b[i] != b'\n' {
                i += 1;
            }
        } else if c == b'/' && b.get(i + 1) == Some(&b'*') {
            let mut depth = 0;
            while i < b.len() {
                if b[i] == b'/' && b.get(i + 1) == Some(&b'*') {
                    depth += 1;
                    i += 2;
                } else if b[i] == b'*' && b.get(i + 1) == Some(&b'/') {
                    depth -= 1;
                    i += 2;
                    if depth == 0 {
                        break;
                    }
                } else {
                    i += 1;
                }
            }
            out.push(b' ');
        } else if c == b'r' && raw_start(b, i).is_some() && !ident_before(b, i) {
            let (hashes, body) = raw_start(b, i).unwrap_or((0, i));
            let mut j = body;
            loop {
                if j >= b.len() {
                    break;
                }
                if b[j] == b'"'
                    && b[j + 1..]
                        .iter()
                        .take(hashes)
                        .filter(|&&h| h == b'#')
                        .count()
                        == hashes
                    && b.len() >= j + 1 + hashes
                {
                    j += 1 + hashes;
                    break;
                }
                j += 1;
            }
            out.extend_from_slice(&b[i..j]);
            i = j;
        } else if c == b'"' {
            let mut j = i + 1;
            while j < b.len() && b[j] != b'"' {
                j += if b[j] == b'\\' { 2 } else { 1 };
            }
            j = (j + 1).min(b.len());
            out.extend_from_slice(&b[i..j]);
            i = j;
        } else if c == b'\'' {
            // A character literal ('a', '\n', '"', '\u{1F600}', a multibyte
            // character) or a lifetime ('a), which has no closing quote.
            let j = if b.get(i + 1) == Some(&b'\\') {
                let mut j = i + 2;
                while j < b.len() && b[j] != b'\'' {
                    j += 1;
                }
                j + 1
            } else {
                let len = text[i + 1..].chars().next().map_or(1, char::len_utf8);
                if b.get(i + 1 + len) == Some(&b'\'') {
                    i + 2 + len
                } else {
                    i + 1
                }
            };
            let j = j.min(b.len());
            out.extend_from_slice(&b[i..j]);
            i = j;
        } else {
            out.push(c);
            i += 1;
        }
    }
    let s = String::from_utf8_lossy(&out);
    let mut t = String::with_capacity(s.len());
    for line in s.lines() {
        let line = line.trim_end();
        if !line.is_empty() {
            t.push_str(line);
            t.push('\n');
        }
    }
    t
}

/// At `i`, the start of a raw string (`r"`, `r#"`, `br"`): the number of
/// `#` and where its body starts.
fn raw_start(b: &[u8], i: usize) -> Option<(usize, usize)> {
    let mut j = i + 1;
    let mut hashes = 0;
    while b.get(j) == Some(&b'#') {
        hashes += 1;
        j += 1;
    }
    (b.get(j) == Some(&b'"')).then_some((hashes, j + 1))
}

/// Whether the byte before `i` continues an identifier (so the `r` at `i`
/// is part of a name such as `bar"`... or `br`'s `b`, which is fine).
fn ident_before(b: &[u8], i: usize) -> bool {
    i > 0 && {
        let p = b[i - 1];
        (p.is_ascii_alphanumeric() || p == b'_')
            && !(p == b'b' && (i < 2 || !(b[i - 2].is_ascii_alphanumeric() || b[i - 2] == b'_')))
    }
}
