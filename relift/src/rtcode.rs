//! The run-time code engine's static library for a build (docs/abi.md
//! section 6.1): one library, `cpus/rtcode`, with one CPU feature per build,
//! which every guest's build links when its program may make code at run
//! time.

use std::path::{Path, PathBuf};

use crate::import::BoxError;
use crate::settings::Settings;

/// The run-time code engine with the CPU frontend `feature` (`cpus/rtcode`,
/// docs/abi.md section 6.1), built with cargo into the cache the first time
/// and whenever its sources change, for every guest whose programs may make
/// code at run time.
pub(crate) fn library(
    settings: &Settings,
    rt: &Path,
    triple: Option<&str>,
    feature: &str,
) -> Result<PathBuf, BoxError> {
    let manifest = rt.join("..").join("cpus").join("rtcode").join("Cargo.toml");
    if !manifest.is_file() {
        return Err(format!(
            "{}: the run-time code engine sources are missing",
            manifest.display()
        )
        .into());
    }
    let base = crate::import::cache_root(settings)?;
    let target = base.join(match triple {
        Some(t) => format!("rtcode-{feature}-{t}"),
        None => format!("rtcode-{feature}"),
    });
    let dir = triple.map_or(target.clone(), |t| target.join(t));
    let lib = dir.join("release").join("librelift_rtcode_ffi.a");
    let mut cmd = relift_proc::command("cargo");
    cmd.args([
        "build",
        "--release",
        "--locked",
        "--quiet",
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
        .map_err(|e| format!("cargo (for the run-time code engine): {e}"))?;
    if !out.status.success() || !lib.is_file() {
        return Err(format!(
            "building the run-time code engine failed ({})\n{}",
            out.status,
            String::from_utf8_lossy(&out.stderr).trim_end()
        )
        .into());
    }
    Ok(lib)
}
