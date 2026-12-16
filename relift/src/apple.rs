//! Apple SDKs supplied by the caller, never fetched or distributed.

pub(crate) mod portable;

use crate::{
    import::{BoxError, cache_root},
    ios::Target,
    settings::Settings,
};
use std::path::{Path, PathBuf};

/// Validate and remember the SDK only for its own platform.
///
/// # Errors
/// The path, platform, architecture or SDK contents are unsuitable.
pub fn remember(settings: &Settings, targets: &[String], input: &Path) -> Result<(), BoxError> {
    let [name] = targets else {
        return Err("--apple-sdk requires one Apple target".into());
    };
    let Some(crate::cross::Target::Ios(t)) = crate::cross::target(name)? else {
        return Err("--apple-sdk requires a macOS or iOS target".into());
    };
    let root = cache_root(settings)?;
    let sdk = if input.is_file()
        && matches!(
            input.extension().and_then(|s| s.to_str()),
            Some("xip" | "dmg")
        ) {
        let dst = root
            .join("apple")
            .join(crate::appimage_runtime::unique())
            .join(format!("{}.sdk", t.platform));
        std::fs::create_dir_all(dst.parent().ok_or("missing SDK parent")?)?;
        let status = relift_proc::command("python3")
            .args([
                "-I",
                "-c",
                include_str!("../../runtime/tools/cross/apple_sdk.py"),
                "--",
            ])
            .arg(input)
            .arg(t.platform)
            .arg(&dst)
            .status()?;
        if !status.success() {
            return Err("SDK extraction failed; provide an extracted .sdk folder instead".into());
        }
        dst
    } else {
        input.to_path_buf()
    };
    select(&root, t, Some(&sdk))?;
    Ok(())
}

pub(crate) fn select(
    cache: &Path,
    t: Target,
    input: Option<&Path>,
) -> Result<Option<PathBuf>, BoxError> {
    let record = cache.join("apple").join(format!("{}.json", t.sdk));
    let path: PathBuf = match input {
        Some(p) => {
            crate::paths::canonical(p).map_err(|e| format!("--apple-sdk {}: {e}", p.display()))?
        }
        None => match std::fs::read(&record) {
            Ok(bytes) => serde_json::from_slice(&bytes)?,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(None),
            Err(e) => return Err(e.into()),
        },
    };
    let meta = path.join("SDKSettings.json");
    let data: serde_json::Value = serde_json::from_slice(&std::fs::read(&meta).map_err(|e| {
        format!(
            "{}: {e}; set --apple-sdk to a valid {}.sdk",
            meta.display(),
            t.platform
        )
    })?)?;
    let version = data["Version"].as_str().unwrap_or_default();
    let min = if t.sdk == "macosx" { 13 } else { 15 };
    if version.split('.').any(|s| s.parse::<u32>().is_err())
        || version
            .split('.')
            .next()
            .and_then(|s| s.parse::<u32>().ok())
            .is_none_or(|major| major < min)
    {
        return Err(format!(
            "{} SDK version {version:?}: need {min}.0 or newer",
            t.platform
        )
        .into());
    }
    let arch = t.clang.split('-').next().ok_or("invalid target")?;
    if !data["SupportedTargets"][t.sdk]["Archs"]
        .as_array()
        .is_some_and(|a| a.iter().any(|s| s == arch))
    {
        return Err(format!("{}: expected {} SDK for {arch}", path.display(), t.platform).into());
    }
    for file in [
        "usr/include/stdio.h",
        "usr/include/pthread.h",
        "usr/lib/libSystem.tbd",
        "usr/lib/libc++.tbd",
    ] {
        require(&path.join(file))?;
    }
    if t.sdk != "macosx" {
        require(&path.join("usr/lib/libiconv.tbd"))?;
        for f in crate::ios::FRAMEWORKS {
            require(&path.join(format!("System/Library/Frameworks/{f}.framework/{f}.tbd")))?;
        }
    }
    if input.is_some() {
        std::fs::create_dir_all(cache.join("apple"))?;
        relift_cache::write_if_changed(&record, &serde_json::to_vec(&path)?)?;
    }
    Ok(Some(path))
}
pub(crate) fn sign(app: &Path) -> Result<(), BoxError> {
    let output = relift_proc::command("rcodesign")
        .args(["sign", "--timestamp-url", "none"])
        .arg(app)
        .output()
        .map_err(|e| format!("rcodesign (apple-codesign): {e}"))?;
    if !output.status.success() {
        return Err(format!("rcodesign: {}", String::from_utf8_lossy(&output.stderr)).into());
    }
    Ok(())
}

fn require(p: &Path) -> Result<(), BoxError> {
    if !p.is_file() {
        return Err(format!("incomplete SDK: missing {}", p.display()).into());
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ios::{MAC_TARGETS, TARGETS};

    #[test]
    fn remembers_only_a_usable_sdk_and_rechecks_it() {
        let root = std::env::temp_dir().join(format!("apple-test-{}", std::process::id()));
        let sdk = root.join("MacOSX15.sdk");
        let t = MAC_TARGETS[0];
        for file in [
            "usr/include/stdio.h",
            "usr/include/pthread.h",
            "usr/lib/libSystem.tbd",
            "usr/lib/libc++.tbd",
        ] {
            std::fs::create_dir_all(sdk.join(file).parent().unwrap()).unwrap();
            relift_cache::write_if_changed(&sdk.join(file), b"stub").unwrap();
        }
        let meta = sdk.join("SDKSettings.json");
        relift_cache::write_if_changed(
            &meta,
            br#"{"Version":"15.0","SupportedTargets":{"macosx":{"Archs":["arm64"]}}}"#,
        )
        .unwrap();
        assert!(select(&root, TARGETS[0], Some(&sdk)).is_err());
        assert!(select(&root, MAC_TARGETS[1], Some(&sdk)).is_err());
        assert_eq!(
            select(&root, t, Some(&sdk)).unwrap(),
            Some(crate::paths::canonical(&sdk).unwrap())
        );
        assert_eq!(
            select(&root, t, None).unwrap(),
            Some(crate::paths::canonical(&sdk).unwrap())
        );
        let mut settings = configulator::Configulator::<Settings>::new()
            .load()
            .unwrap();
        settings.cache_dir = root.clone();
        let build =
            crate::cross::Build::prepare(&settings, crate::cross::Target::Ios(t), "test", 0)
                .unwrap();
        assert_eq!(build.entry(), relift_guest::Entry::Main);
        assert!(build.cc().windows(2).any(|w| w == ["-target", t.clang]));
        assert!(
            build
                .cc()
                .contains(&crate::paths::canonical(&sdk).unwrap().display().to_string())
        );
        assert!(build.libs("test").contains(&"-fuse-ld=lld".to_string()));
        std::fs::remove_file(sdk.join("usr/lib/libSystem.tbd")).unwrap();
        assert!(
            select(&root, t, None)
                .unwrap_err()
                .to_string()
                .contains("libSystem")
        );
        relift_cache::write_if_changed(
            &meta,
            br#"{"Version":"10.0","SupportedTargets":{"macosx":{"Archs":["arm64"]}}}"#,
        )
        .unwrap();
        assert!(
            select(&root, t, None)
                .unwrap_err()
                .to_string()
                .contains("version")
        );
        std::fs::remove_dir_all(root).unwrap();
    }
}
