//! Shared lookup and build of the cartridge and Game Boy device archive.

use crate::BoxError;
use std::path::{Path, PathBuf};

/// The cache folder of a device library build.
fn device_target_dir(cache: &Path, triple: Option<&str>) -> PathBuf {
    cache.join(match triple {
        Some(t) => format!("gb-devices-{t}"),
        None => "gb-devices".to_string(),
    })
}

fn device_library_path(cache: &Path, triple: Option<&str>) -> PathBuf {
    let dir = device_target_dir(cache, triple);
    let dir = triple.map_or(dir.clone(), |t| dir.join(t));
    dir.join("release").join(device_library_name(
        cfg!(all(windows, target_env = "msvc")) && triple.is_none(),
    ))
}

/// The static archive name for the target ABI.
pub fn device_library_name(msvc: bool) -> &'static str {
    if msvc {
        "relift_gb_devices.lib"
    } else {
        "librelift_gb_devices.a"
    }
}

/// Runtime components carry the device library for each supported target.
/// Source checkouts build the device-only library with Cargo into the cache.
///
/// # Errors
/// The source and archive are unavailable, or Cargo fails to build the library.
pub fn device_library(
    cache: &Path,
    host_target: &str,
    rt: &Path,
    triple: Option<&str>,
    cargo: std::process::Command,
) -> Result<PathBuf, BoxError> {
    let target = triple.unwrap_or(host_target);
    let prebuilt = rt
        .join("lib")
        .join(target)
        .join(device_library_name(target.ends_with("-msvc")));
    if prebuilt.try_exists()? {
        return Ok(prebuilt);
    }
    let manifest = rt
        .join("..")
        .join("guests")
        .join("gb")
        .join("devices")
        .join("Cargo.toml");
    if !manifest.is_file() {
        return Err(format!(
            "{}: the device library sources are missing",
            manifest.display()
        )
        .into());
    }
    let target = device_target_dir(cache, triple);
    let lib = device_library_path(cache, triple);
    let mut cmd = cargo;
    cmd.args([
        "build",
        "--release",
        "--locked",
        "--quiet",
        "--no-default-features",
        "--manifest-path",
    ])
    .arg(&manifest)
    .current_dir(manifest.parent().unwrap_or(rt))
    .env("CARGO_TARGET_DIR", &target);
    if let Some(t) = triple {
        cmd.args(["--target", t]);
    }
    let out = cmd
        .output()
        .map_err(|e| format!("cargo (for the Game Boy device library): {e}"))?;
    if !out.status.success() || !lib.is_file() {
        let err = String::from_utf8_lossy(&out.stderr);
        let hint = match triple {
            Some(t)
                if err.contains("can't find crate for `std`")
                    || err.contains("may not be installed") =>
            {
                format!("; the Rust std for {t} is missing: run `rustup target add {t}`")
            }
            _ => String::new(),
        };
        return Err(format!(
            "building the Game Boy device library failed ({}){hint}\n{}",
            out.status,
            err.trim_end()
        )
        .into());
    }
    Ok(lib)
}
