//! The AltirraOS and Altirra BASIC build: check the vendored sources
//! (`guests/a8/tools/altirraos`) against their pinned digests and their
//! all-permissive notice, then assemble the XL/XE OS, the 400/800 OS and the
//! BASIC cartridge with MADS. Built images are never committed; they go to a
//! cache folder whose paths the build returns.

use std::ffi::OsString;
use std::path::{Path, PathBuf};
use std::process::Stdio;

use sha2::{Digest, Sha256};

/// The Altirra release the vendored sources come from.
pub const VERSION: &str = "4.40";

/// The upstream source archive.
pub const ARCHIVE_URL: &str = "https://www.virtualdub.org/downloads/Altirra-4.40-src.7z";

/// SHA-256 of [`ARCHIVE_URL`].
pub const ARCHIVE_SHA256: &str = "77ff8057e92c17127cc1f5b70084f11ac13d56d6c896d2439b52574deec961ca";

/// The notice every vendored source file carries, with its comment markers
/// and line breaks folded to single spaces.
pub const NOTICE: &str = "Copying and distribution of this file, with or without modification, \
are permitted in any medium without royalty provided the copyright notice and this notice are \
preserved. This file is offered as-is, without any warranty.";

/// Vendored files that carry no notice of their own, each included only by a
/// file that does: the two 1 KiB font images (inserted by `atarifont.inc` and
/// `atariifont.inc`) and the boot screen's drive bitmap, generated from an
/// image and included by `bootscreen.s`.
pub const UNMARKED: [&str; 3] = [
    "Kernel/source/Shared/atarifont.bin",
    "Kernel/source/Shared/atariifont.bin",
    "Kernel/source/Shared/driveimage.inc",
];

/// The environment variable naming the MADS executable.
pub const MADS_ENV: &str = "RELIFT_MADS";

/// The error text when MADS cannot be found.
pub const MADS_MISSING: &str = "MADS (the mad-assembler 6502 cross-assembler) was not found, \
so AltirraOS and Altirra BASIC cannot be built. relift does not install it. Put `mads` on PATH, \
set RELIFT_MADS to the MADS executable, or pass --mads <path>.";

/// One image the build makes.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Image {
    /// The output file name.
    pub name: &'static str,
    /// What the image is.
    pub what: &'static str,
    /// The folder under the source tree MADS runs in.
    pub dir: &'static str,
    /// The MADS arguments before the output options, from the upstream
    /// makefiles, without the `autobuild` include folders a release build
    /// generates (the vendored `version.inc` is used instead).
    pub args: &'static [&'static str],
    /// The source file, relative to `dir`.
    pub source: &'static str,
    /// The exact size in bytes.
    pub size: u64,
}

/// The images, in build order.
pub const IMAGES: [Image; 3] = [
    Image {
        name: "altirraos-xl.rom",
        what: "AltirraOS for the XL/XE/XEGS, $C000-$FFFF",
        dir: "Kernel",
        args: &[
            "-d:_KERNEL_XLXE=1",
            "-s",
            "-p",
            "-i:source/Shared",
            "-b:$c000",
        ],
        source: "source/main.xasm",
        size: 16384,
    },
    Image {
        name: "altirraos-800.rom",
        what: "AltirraOS for the 400/800, $D800-$FFFF",
        dir: "Kernel",
        args: &[
            "-d:_KERNEL_XLXE=0",
            "-s",
            "-p",
            "-i:source/Shared",
            "-b:$d800",
        ],
        source: "source/main.xasm",
        size: 10240,
    },
    Image {
        name: "atbasic.rom",
        what: "Altirra BASIC cartridge, $A000-$BFFF",
        dir: "ATBasic",
        args: &["-c", "-s", "-d:CART=1", "-b:$a000"],
        source: "source/atbasic.s",
        size: 8192,
    },
];

/// The error type of this module.
pub type Error = Box<dyn std::error::Error + Send + Sync>;

/// The vendored source tree of this checkout.
#[must_use]
pub fn vendored() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("altirraos")
}

/// The default output folder: `$XDG_CACHE_HOME/relift/a8/altirraos-4.40`,
/// else `~/.cache/relift/a8/altirraos-4.40`, else under the system temp
/// folder.
#[must_use]
pub fn default_out() -> PathBuf {
    let base = std::env::var_os("XDG_CACHE_HOME")
        .filter(|v| !v.is_empty())
        .map(PathBuf::from)
        .or_else(|| {
            std::env::var_os("HOME")
                .filter(|v| !v.is_empty())
                .map(|h| PathBuf::from(h).join(".cache"))
        })
        .unwrap_or_else(std::env::temp_dir);
    base.join("relift")
        .join("a8")
        .join(format!("altirraos-{VERSION}"))
}

fn folded(text: &str) -> String {
    let mut out = String::new();
    for line in text.lines().take(40) {
        let body = line.trim_start_matches(|c: char| c.is_whitespace() || c == ';' || c == '*');
        out.push(' ');
        out.push_str(body);
    }
    out.split_whitespace().collect::<Vec<_>>().join(" ")
}

/// Whether `bytes` carries [`NOTICE`] in its leading comment block, with an
/// Avery Lee copyright line, and names no GNU license.
#[must_use]
pub fn has_notice(bytes: &[u8]) -> bool {
    let text = String::from_utf8_lossy(bytes);
    let head = folded(&text);
    head.contains(NOTICE)
        && head.contains("Copyright (C)")
        && head.contains("Avery Lee")
        && !text.contains("GNU General Public License")
        && !text.contains("GNU Lesser General Public License")
}

/// The files listed in `SHA256SUMS` of `src`, as (digest, path).
///
/// # Errors
///
/// `SHA256SUMS` is missing or a line is malformed.
pub fn listed(src: &Path) -> Result<Vec<(String, String)>, Error> {
    let sums = std::fs::read_to_string(src.join("SHA256SUMS"))
        .map_err(|e| format!("{}: {e}", src.join("SHA256SUMS").display()))?;
    let mut out = Vec::new();
    for line in sums.lines() {
        let (digest, path) = line
            .split_once("  ")
            .ok_or_else(|| format!("SHA256SUMS: malformed line {line:?}"))?;
        if digest.len() != 64
            || path.starts_with('/')
            || path.split('/').any(|p| p == ".." || p.is_empty())
        {
            return Err(format!("SHA256SUMS: malformed line {line:?}").into());
        }
        out.push((digest.to_string(), path.to_string()));
    }
    if out.is_empty() {
        return Err("SHA256SUMS lists no file".into());
    }
    Ok(out)
}

/// Check every file of `src`: each one listed in `SHA256SUMS` carries the
/// notice (or is one of [`UNMARKED`]) and matches its digest, and the tree
/// holds no other file.
///
/// # Errors
///
/// The first file that lacks the notice, names a GNU license, differs from
/// its digest, is missing, or is not listed.
pub fn check(src: &Path) -> Result<usize, Error> {
    let files = listed(src)?;
    for (_, path) in &files {
        let bytes = std::fs::read(src.join(path)).map_err(|e| format!("{path}: {e}"))?;
        if !UNMARKED.contains(&path.as_str()) && !has_notice(&bytes) {
            return Err(format!(
                "{path}: the all-permissive notice is missing or altered; \
                 only files that carry it may be vendored"
            )
            .into());
        }
    }
    for (digest, path) in &files {
        let bytes = std::fs::read(src.join(path)).map_err(|e| format!("{path}: {e}"))?;
        let got = hex(&Sha256::digest(&bytes));
        if &got != digest {
            return Err(format!("{path}: sha256 {got}, pinned {digest}").into());
        }
    }
    let mut found = Vec::new();
    walk(src, "", &mut found)?;
    for path in found {
        if path != "SHA256SUMS" && path != "NOTICE" && !files.iter().any(|(_, p)| *p == path) {
            return Err(format!("{path}: not listed in SHA256SUMS").into());
        }
    }
    Ok(files.len())
}

fn walk(root: &Path, rel: &str, out: &mut Vec<String>) -> Result<(), Error> {
    for e in std::fs::read_dir(root.join(rel))? {
        let e = e?;
        let name = e.file_name().to_string_lossy().into_owned();
        let path = if rel.is_empty() {
            name
        } else {
            format!("{rel}/{name}")
        };
        if e.file_type()?.is_dir() {
            walk(root, &path, out)?;
        } else {
            out.push(path);
        }
    }
    Ok(())
}

fn hex(bytes: &[u8]) -> String {
    use std::fmt::Write;
    bytes.iter().fold(String::new(), |mut s, b| {
        let _ = write!(s, "{b:02x}");
        s
    })
}

fn on_path(name: &str, path: Option<OsString>) -> Option<PathBuf> {
    let exe = if cfg!(windows) {
        format!("{name}.exe")
    } else {
        name.to_string()
    };
    std::env::split_paths(&path?)
        .map(|d| d.join(&exe))
        .find(|p| p.is_file())
}

/// Find MADS: `explicit` (from `--mads`), else [`MADS_ENV`], else `mads` on
/// `PATH`.
///
/// # Errors
///
/// [`MADS_MISSING`], with the path that was tried when one was named.
pub fn find_mads(explicit: Option<&Path>) -> Result<PathBuf, Error> {
    let named = explicit.map(Path::to_path_buf).or_else(|| {
        std::env::var_os(MADS_ENV)
            .filter(|v| !v.is_empty())
            .map(PathBuf::from)
    });
    if let Some(p) = named {
        if p.is_file() {
            return Ok(p);
        }
        if p.components().count() == 1
            && let Some(found) = on_path(&p.to_string_lossy(), std::env::var_os("PATH"))
        {
            return Ok(found);
        }
        return Err(format!("{MADS_MISSING} (tried {})", p.display()).into());
    }
    on_path("mads", std::env::var_os("PATH")).ok_or_else(|| MADS_MISSING.into())
}

/// One built image.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Built {
    /// Which image.
    pub image: Image,
    /// Where it is.
    pub path: PathBuf,
    /// Its SHA-256.
    pub sha256: String,
}

/// Check `src`, find MADS, and assemble every image of [`IMAGES`] into `out`,
/// each checked for its exact size. MADS's listing and label files go beside
/// the images.
///
/// # Errors
///
/// MADS is missing ([`MADS_MISSING`]), the source check fails, MADS fails, or
/// an image has the wrong size.
pub fn build(src: &Path, out: &Path, mads: Option<&Path>) -> Result<Vec<Built>, Error> {
    let mads = find_mads(mads)?;
    check(src)?;
    std::fs::create_dir_all(out).map_err(|e| format!("{}: {e}", out.display()))?;
    let out = std::fs::canonicalize(out)?;
    let src = std::fs::canonicalize(src)?;
    let mut built = Vec::new();
    for image in IMAGES {
        let path = out.join(image.name);
        let stem = path.with_extension("");
        let _ = std::fs::remove_file(&path);
        let output = relift_proc::command(&mads)
            .current_dir(src.join(image.dir))
            .args(image.args)
            .arg(format!("-l:{}", stem.with_extension("lst").display()))
            .arg(format!("-t:{}", stem.with_extension("lab").display()))
            .arg(format!("-o:{}", path.display()))
            .arg(src.join(image.dir).join(image.source))
            .stdin(Stdio::null())
            .output()
            .map_err(|e| format!("{}: {e}", mads.display()))?;
        if !output.status.success() {
            return Err(format!(
                "MADS failed on {} ({}):\n{}{}",
                image.name,
                output.status,
                String::from_utf8_lossy(&output.stdout),
                String::from_utf8_lossy(&output.stderr)
            )
            .into());
        }
        let bytes = std::fs::read(&path).map_err(|e| format!("{}: {e}", path.display()))?;
        if bytes.len() as u64 != image.size {
            return Err(format!(
                "{}: {} bytes, expected {}",
                path.display(),
                bytes.len(),
                image.size
            )
            .into());
        }
        built.push(Built {
            image,
            path,
            sha256: hex(&Sha256::digest(&bytes)),
        });
    }
    Ok(built)
}
