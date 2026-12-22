//! The run-time code engine's static library for a build (docs/abi.md
//! section 6.1): one library, `cpus/rtcode`, with one CPU feature per build,
//! which every guest's build links when its program may make code at run
//! time.

use std::path::{Path, PathBuf};

use sha2::{Digest, Sha256};

use crate::import::BoxError;
use crate::settings::Settings;

fn target_dir(cache: &Path, manifest: &Path, triple: Option<&str>, feature: &str) -> PathBuf {
    // One exported Cargo archive per source tree: the lock is released
    // before the C linker opens the archive. An extracted manifest already
    // lives under its source pack's content hash; a live checkout keeps its
    // own incremental build even after ordinary source edits.
    let id = Sha256::digest(manifest.as_os_str().as_encoded_bytes());
    let hex: String = id[..16].iter().map(|b| format!("{b:02x}")).collect();
    let variant = triple.map_or_else(|| feature.to_owned(), |t| format!("{feature}-{t}"));
    cache.join("rtcode").join(hex).join(variant)
}

fn compile_jobs(requested: u32, available: Option<u64>) -> u32 {
    const BYTES_PER_JOB: u64 = 4 << 30;
    available.map_or(requested, |room| {
        (room / BYTES_PER_JOB).clamp(1, u64::from(requested)) as u32
    })
}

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
    const NAME: &str = "librelift_rtcode_ffi.a";
    const HINT: &str = "use the launcher to install the matching rustlib-rtcode component, or build it from a matching source checkout with Cargo";
    let base = crate::import::cache_root(settings)?;
    let prebuilt = std::path::absolute(&base)?.join("rtcode-prebuilt");
    let slug = format!("rustlib-rtcode-{feature}");
    let input = crate::rustlib::Managed {
        env: if feature == "arm64" {
            "RELIFT_RTCODE_ARM64_COMPONENT"
        } else {
            "RELIFT_RTCODE_X86_COMPONENT"
        },
        alternate: Some("RELIFT_RTCODE_COMPONENT"),
        slug: &slug,
        name: NAME,
        features: &[feature],
    };
    if let Some(lib) = input.library(&prebuilt, triple)? {
        return Ok(lib);
    }
    let manifest = rt.join("..").join("cpus").join("rtcode").join("Cargo.toml");
    if !manifest.is_file() {
        return Err(format!(
            "{}: the run-time code engine sources are missing; {HINT}",
            manifest.display()
        )
        .into());
    }
    // Both paths must be anchored in the caller before Cargo changes cwd.
    let manifest = crate::paths::canonical(manifest)?;
    std::fs::create_dir_all(&base)?;
    let target = target_dir(&crate::paths::canonical(base)?, &manifest, triple, feature);
    let dir = triple.map_or(target.clone(), |t| target.join(t));
    let lib = dir.join("release").join(NAME);
    let mut requested = relift_build::job_count(settings.jobs);
    if let Some(jobs) = std::env::var("CARGO_BUILD_JOBS")
        .ok()
        .and_then(|jobs| jobs.parse::<u32>().ok())
        .filter(|&jobs| jobs > 0)
    {
        requested = requested.min(jobs);
    }
    let jobs = compile_jobs(requested, relift_build::available_memory());
    let mut cmd = relift_proc::command("cargo");
    cmd.arg("build")
        .arg("--jobs")
        .arg(jobs.to_string())
        .args([
            "--release",
            "--locked",
            "--quiet",
            "--no-default-features",
            "--features",
            feature,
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn source_build_jobs_fit_available_memory_and_cli_limit() {
        const GIB: u64 = 1 << 30;
        assert_eq!(compile_jobs(4, None), 4);
        assert_eq!(compile_jobs(4, Some(0)), 1);
        assert_eq!(compile_jobs(4, Some(8 * GIB - 1)), 1);
        assert_eq!(compile_jobs(4, Some(8 * GIB)), 2);
        assert_eq!(compile_jobs(2, Some(64 * GIB)), 2);
    }

    #[test]
    fn different_engine_sources_features_and_targets_have_separate_archives() {
        let cache = Path::new("cache");
        let packed = Path::new("cache/runtime/pack-hash/cpus/rtcode/Cargo.toml");
        let later_pack = Path::new("cache/runtime/later-pack/cpus/rtcode/Cargo.toml");
        let live = Path::new("checkout/cpus/rtcode/Cargo.toml");
        let baseline = target_dir(cache, packed, None, "arm64");
        let variants = [
            target_dir(cache, later_pack, None, "arm64"),
            target_dir(cache, live, None, "arm64"),
            target_dir(cache, packed, None, "x86"),
            target_dir(cache, packed, Some("aarch64-unknown-linux-gnu"), "arm64"),
        ];
        assert_eq!(target_dir(cache, packed, None, "arm64"), baseline);
        for other in variants {
            assert_ne!(other, baseline);
        }
    }
}
