//! Publish a verified component as one directory rename on its download filesystem.
use super::{Component, Kind, Record, RECORD};
use std::io::{self, Read};
use std::path::{Component as Part, Path};
use std::sync::atomic::{AtomicBool, Ordering};

#[cfg(test)]
mod tests;

fn check(stop: &AtomicBool) -> io::Result<()> {
    if stop.load(Ordering::Relaxed) {
        return Err(io::ErrorKind::Interrupted.into());
    }
    Ok(())
}

fn unpack(file: &Path, dir: &Path, guest: &str, stop: &AtomicBool) -> io::Result<u64> {
    let mut decoder = zstd::Decoder::new(std::fs::File::open(file)?)?;
    decoder.window_log_max(27)?;
    let mut tar = tar::Archive::new(decoder.take(512 * 1024 * 1024));
    let mut total = 0u64;
    for (i, member) in tar.entries()?.enumerate() {
        check(stop)?;
        let mut member = member?;
        let path = member.path()?.into_owned();
        let name = path
            .to_str()
            .ok_or_else(|| io::Error::other("Non-UTF-8 archive path"))?;
        let top = name.split('/').next().unwrap_or_default();
        let kind = member.header().entry_type();
        if i >= 20000
            || member.size() > 128 * 1024 * 1024
            || member.link_name()?.is_some()
            || !(kind.is_file() || (kind.is_dir() && member.size() == 0))
            || name.contains([':', '\\'])
            || !path.components().all(|p| matches!(p, Part::Normal(_)))
            || !matches!(
                top,
                "runtime"
                    | "guests"
                    | "gpus"
                    | "cpus"
                    | "core"
                    | "relift"
                    | "override"
                    | "testguest"
                    | "Cargo.toml"
                    | "Cargo.lock"
                    | "LICENSE"
                    | "rust-toolchain.toml"
            )
        {
            return Err(io::Error::other("Unsupported runtime archive entry"));
        }
        let dest = dir.join(path);
        if kind.is_dir() {
            std::fs::create_dir_all(&dest)?;
            continue;
        }
        if dest.try_exists()? {
            return Err(io::Error::other("Duplicate runtime archive entry"));
        }
        std::fs::create_dir_all(dest.parent().unwrap())?;
        let mut bytes = Vec::new();
        member.read_to_end(&mut bytes)?;
        if bytes.len() as u64 != member.size() {
            return Err(io::ErrorKind::UnexpectedEof.into());
        }
        relift_cache::write_if_changed(&dest, &bytes)?;
        total += member.size();
    }
    let mut tail = tar.into_inner();
    let mut buf = [0; 8192];
    loop {
        let n = tail.read(&mut buf)?;
        if n == 0 {
            break;
        }
        if buf[..n].iter().any(|b| *b != 0) {
            return Err(io::Error::other("Trailing runtime data"));
        }
    }
    if tail.limit() == 0
        || !dir.join("runtime/core/core.h").is_file()
        || !dir.join("runtime/guests").join(guest).is_dir()
        || (guest == "gb" && !dir.join("guests/gb/devices/Cargo.toml").is_file())
        || (guest == "switch" && !dir.join("gpus/xlate/Cargo.toml").is_file())
        || (matches!(guest, "switch" | "linux") && !dir.join("cpus/rtcode/Cargo.toml").is_file())
    {
        return Err(io::Error::other("Incomplete runtime source layout"));
    }
    Ok(total)
}

fn windows_segment(name: &str) -> bool {
    let stem = name
        .split('.')
        .next()
        .unwrap_or_default()
        .trim_end_matches(' ');
    let stem = stem.to_ascii_uppercase();
    !name.ends_with(['.', ' '])
        && !name.contains(['<', '>', '"', '|', '?', '*'])
        && !name.bytes().any(|byte| byte < 32)
        && !matches!(
            stem.as_str(),
            "AUX" | "CON" | "NUL" | "PRN" | "CONIN$" | "CONOUT$"
        )
        && !stem
            .strip_prefix("COM")
            .or_else(|| stem.strip_prefix("LPT"))
            .is_some_and(|n| {
                matches!(
                    n,
                    "0" | "1" | "2" | "3" | "4" | "5" | "6" | "7" | "8" | "9" | "¹" | "²" | "³"
                )
            })
}

fn unpack_zig(file: &Path, dir: &Path, host: &str, stop: &AtomicBool) -> io::Result<u64> {
    use std::io::Write;
    let mut decoder = zstd::Decoder::new(std::fs::File::open(file)?)?;
    decoder.window_log_max(27)?;
    let mut tar = tar::Archive::new(decoder.take(1024 * 1024 * 1024));
    let mut total = 0;
    let mut buffer = vec![0; 65536];
    let binary = super::native::zig_binary(host);
    for (i, member) in tar.entries()?.enumerate() {
        check(stop)?;
        let mut member = member?;
        let raw = member.path_bytes();
        let name = std::str::from_utf8(&raw).map_err(io::Error::other)?;
        if i >= 40000
            || member.size() > 512 * 1024 * 1024
            || !member.header().entry_type().is_file()
            || member.link_name()?.is_some()
            || name.len() > 1024
            || name.contains([':', '\\'])
            || name.split('/').any(|part| {
                matches!(part, "" | "." | "..")
                    || (host.starts_with("windows-") && !windows_segment(part))
            })
            || !(name == binary || name.starts_with("lib/"))
        {
            return Err(io::Error::other("Unsupported Zig archive entry"));
        }
        let dest = dir.join(name);
        if dest.try_exists()? {
            return Err(io::Error::other("Duplicate Zig archive entry"));
        }
        std::fs::create_dir_all(dest.parent().unwrap())?;
        let mut output = relift_cache::StreamWriter::new(&dest)?;
        let mut left = member.size();
        while left > 0 {
            check(stop)?;
            let n = member.read(&mut buffer)?;
            if n == 0 {
                return Err(io::ErrorKind::UnexpectedEof.into());
            }
            output.write_all(&buffer[..n])?;
            left -= n as u64;
        }
        output.finish()?;
        total += member.size();
    }
    let mut tail = tar.into_inner();
    loop {
        check(stop)?;
        let n = tail.read(&mut buffer)?;
        if n == 0 {
            break;
        }
        if buffer[..n].iter().any(|b| *b != 0) {
            return Err(io::Error::other("Trailing Zig data"));
        }
    }
    if tail.limit() == 0
        || [binary, "lib/std/std.zig"].iter().any(|name| {
            !dir.join(name)
                .metadata()
                .is_ok_and(|m| m.is_file() && m.len() > 0)
        })
    {
        return Err(io::Error::other("Incomplete Zig compiler and library"));
    }
    executable(&dir.join(binary))?;
    Ok(total)
}

#[cfg(unix)]
fn executable(path: &Path) -> io::Result<()> {
    use std::os::unix::fs::PermissionsExt;
    std::fs::set_permissions(path, std::fs::Permissions::from_mode(0o755))
}
#[cfg(not(unix))]
fn executable(_: &Path) -> io::Result<()> {
    Ok(())
}

#[cfg(not(target_arch = "wasm32"))]
fn unpack_profdata(file: &Path, dir: &Path, stop: &AtomicBool) -> io::Result<u64> {
    use super::native::{PROFDATA_BINARY, PROFDATA_RUNTIME};
    const MEMBER_LIMIT: u64 = 32 * 1024 * 1024;
    let decode = flate2::read::MultiGzDecoder::new(std::fs::File::open(file)?);
    let mut tar = tar::Archive::new(decode.take(2 * MEMBER_LIMIT + 16 * 1024));
    let mut count = 0;
    let mut total = 0;
    for member in tar.entries()?.raw(true) {
        check(stop)?;
        let member = member?;
        let raw = member.path_bytes();
        let name = std::str::from_utf8(&raw).map_err(io::Error::other)?;
        let size = member.size();
        if count == 2
            || !matches!(name, PROFDATA_BINARY | PROFDATA_RUNTIME)
            || member.header().entry_type() != tar::EntryType::Regular
            || member.link_name()?.is_some()
            || size == 0
            || size > MEMBER_LIMIT
        {
            return Err(io::Error::other("Unsupported profdata archive entry"));
        }
        let dest = dir.join(name);
        match dest.symlink_metadata() {
            Err(error) if error.kind() == io::ErrorKind::NotFound => {}
            Err(error) => return Err(error),
            Ok(_) => return Err(io::ErrorKind::AlreadyExists.into()),
        }
        let mut output = relift_cache::StreamWriter::new(&dest)?;
        let mut bytes = member.take(size);
        relift_cache::copy_stream(&mut bytes, &mut output)?;
        if bytes.limit() != 0 {
            return Err(io::ErrorKind::UnexpectedEof.into());
        }
        output.finish()?;
        count += 1;
        total += size;
    }
    let mut tail = tar.into_inner();
    let mut buffer = [0u8; 8192];
    loop {
        check(stop)?;
        let n = tail.read(&mut buffer)?;
        if n == 0 {
            break;
        }
        if buffer[..n].iter().any(|b| *b != 0) {
            return Err(io::Error::other("Trailing profdata data"));
        }
    }
    if count != 2 || tail.limit() == 0 {
        return Err(io::Error::other("Incomplete profdata archive"));
    }
    executable(&dir.join(PROFDATA_BINARY))?;
    Ok(total)
}

fn unpack_rustlib(
    file: &Path,
    dir: &Path,
    pin: &super::RustLibrary,
    stop: &AtomicBool,
) -> io::Result<u64> {
    const MAX: u64 = 128 * 1024 * 1024;
    let invalid = || io::Error::other("Invalid Rust static library package");
    let mut decoder = zstd::Decoder::new(std::fs::File::open(file)?)?;
    decoder.window_log_max(27)?;
    let mut tar = tar::Archive::new(decoder.take(MAX + 2048));
    let mut members = tar.entries()?.raw(true);
    let mut member = members.next().ok_or_else(invalid)??;
    if !matches!(
        pin.archive.as_str(),
        "librelift_gpu_xlate.a"
            | "librelift_gpu_flipperc.a"
            | "librelift_rtcode_ffi.a"
            | "librelift_screenfx.a"
    ) || member.path_bytes().as_ref() != pin.archive.as_bytes()
        || !member.header().entry_type().is_file()
        || member.link_name()?.is_some()
        || !(8..=MAX).contains(&member.size())
    {
        return Err(invalid());
    }
    check(stop)?;
    let mut bytes = Vec::new();
    member.read_to_end(&mut bytes)?;
    if bytes.len() as u64 != member.size()
        || members.next().is_some()
        || !bytes.starts_with(b"!<arch>\n")
        || crate::toolchain::hex(&bytes) != pin.sha256
    {
        return Err(invalid());
    }
    check(stop)?;
    relift_cache::write_if_changed(&dir.join(&pin.archive), &bytes)?;
    Ok(bytes.len() as u64)
}

pub(crate) fn publish(
    component: &Component,
    part: &Path,
    dest: &Path,
    notice: Option<&[u8]>,
    stop: &AtomicBool,
) -> io::Result<()> {
    let stage = tempfile::Builder::new()
        .prefix(".install-")
        .tempdir_in(dest.parent().unwrap())?;
    let tool = component.native_tool();
    if let Some(tool) = tool {
        if !tool.accepts_version(&component.version) {
            return Err(io::Error::other(format!(
                "No upstream pin for {} version {}",
                tool.label(),
                component.version
            )));
        }
        if !tool.supports_host(&component.host) {
            return Err(io::Error::other(format!(
                "No upstream pin for {} on {}",
                tool.label(),
                component.host
            )));
        }
        if notice.is_none() {
            return Err(io::Error::other(format!(
                "Missing {} license",
                tool.label()
            )));
        }
    }
    let size = match component.kind {
        Kind::Runtime => unpack(
            part,
            stage.path(),
            component.guest.as_deref().unwrap_or_default(),
            stop,
        )?,
        Kind::Toolchain
            if tool.is_some_and(|tool| {
                tool == super::Tool::Zig || tool.carries_profile_runtime(&component.host)
            }) =>
        {
            let size = match tool {
                Some(super::Tool::Zig) => unpack_zig(part, stage.path(), &component.host, stop)?,
                #[cfg(not(target_arch = "wasm32"))]
                _ => unpack_profdata(part, stage.path(), stop)?,
                #[cfg(target_arch = "wasm32")]
                _ => return Err(io::ErrorKind::Unsupported.into()),
            };
            relift_cache::write_if_changed(
                &stage.path().join("LICENSE"),
                notice.ok_or_else(|| io::Error::other("Missing tool license"))?,
            )?;
            size
        }
        Kind::Toolchain if tool.and_then(super::Tool::rust_archive).is_some() => {
            let pin = component
                .rustlib
                .as_ref()
                .ok_or_else(|| io::Error::other("Missing Rust library pin"))?;
            let size = unpack_rustlib(part, stage.path(), pin, stop)?;
            relift_cache::write_if_changed(
                &stage.path().join("LICENSE"),
                notice.ok_or_else(|| io::Error::other("Missing Rust library license"))?,
            )?;
            size
        }
        Kind::Cli | Kind::Toolchain => {
            let binary = stage.path().join(component.file_name());
            std::fs::rename(part, &binary)?;
            executable(&binary)?;
            if let Some(text) = notice {
                relift_cache::write_if_changed(&stage.path().join("LICENSE"), text)?;
            }
            component.size
        }
    };
    if tool == Some(super::Tool::Nasm) {
        let digest = component
            .sha256
            .as_deref()
            .ok_or_else(|| io::Error::other("Missing NASM digest"))?;
        relift_cache::write_if_changed(&stage.path().join(super::NASM_DIGEST), digest.as_bytes())?;
    }
    let record = Record {
        payload: match tool {
            Some(tool) if tool.rust_archive().is_some() => {
                component.rustlib.as_ref().map(|pin| pin.sha256.clone())
            }
            Some(
                super::Tool::Zig
                | super::Tool::Ninja
                | super::Tool::AppImage
                | super::Tool::Profdata,
            ) => Some(super::native::payload(stage.path())?),
            _ => None,
        },
        kind: component.kind,
        title: component.title(),
        size,
        abi: component.abi,
    };
    let bytes = serde_json::to_vec_pretty(&record).map_err(io::Error::other)?;
    relift_cache::write_if_changed(&stage.path().join(RECORD), &bytes)?;
    check(stop)?;
    std::fs::rename(stage.path(), dest)?;
    Ok(())
}
