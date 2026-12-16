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

#[cfg(unix)]
fn executable(path: &Path) -> io::Result<()> {
    use std::os::unix::fs::PermissionsExt;
    std::fs::set_permissions(path, std::fs::Permissions::from_mode(0o755))
}
#[cfg(not(unix))]
fn executable(_: &Path) -> io::Result<()> {
    Ok(())
}

pub(crate) fn publish(
    component: &Component,
    part: &Path,
    dest: &Path,
    stop: &AtomicBool,
) -> io::Result<()> {
    let stage = tempfile::Builder::new()
        .prefix(".install-")
        .tempdir_in(dest.parent().unwrap())?;
    let size = match component.kind {
        Kind::Runtime => unpack(
            part,
            stage.path(),
            component.guest.as_deref().unwrap_or_default(),
            stop,
        )?,
        Kind::Cli | Kind::Toolchain => {
            let binary = stage.path().join(component.file_name());
            std::fs::rename(part, &binary)?;
            executable(&binary)?;
            component.size
        }
    };
    let record = Record {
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
