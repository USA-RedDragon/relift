use std::path::{Path, PathBuf};

use relift_nds_formats::checksum::hex;
use sha2::{Digest, Sha256};

pub fn checked(out: std::process::Output) -> std::process::Output {
    assert!(
        out.status.success(),
        "stdout:\n{}\nstderr:\n{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
    out
}

pub fn no_cargo(root: &Path) -> PathBuf {
    let bin = root.join("bin");
    std::fs::create_dir_all(&bin).unwrap();
    for tool in ["clang", "ld", "as", "ninja", "zig"] {
        if let Some(path) = relift_build::find_tool(tool) {
            std::os::unix::fs::symlink(path, bin.join(tool)).unwrap();
        }
    }
    bin
}

pub fn runtime_only(root: &Path) -> PathBuf {
    let runtime = root.join("runtime");
    let src = Path::new(env!("CARGO_MANIFEST_DIR")).parent().unwrap();
    std::fs::create_dir_all(&runtime).unwrap();
    for entry in std::fs::read_dir(src.join("runtime")).unwrap() {
        let entry = entry.unwrap();
        std::os::unix::fs::symlink(entry.path(), runtime.join(entry.file_name())).unwrap();
    }
    runtime
}

pub fn handoff(root: &Path, archive: &Path, feature: &str) -> serde_json::Value {
    let target = "x86_64-unknown-linux-gnu";
    let out = checked(crate::tiny::relift_env(
        root,
        &["--version"],
        &[("RELIFT_TEST_SEED", "off")],
    ));
    let version = std::str::from_utf8(&out.stdout).unwrap().trim();
    let version = version.strip_prefix("relift ").unwrap();
    let tag = if version == "dev" {
        "dev".to_owned()
    } else {
        format!("cli-v{version}")
    };
    let mirror = root.join("mirror").join(&tag).join(target);
    std::fs::create_dir_all(&mirror).unwrap();
    let mirrored = mirror.join(archive.file_name().unwrap());
    let bytes = std::fs::read(archive).unwrap();
    relift_cache::write_if_changed(&mirrored, &bytes).unwrap();
    serde_json::json!({
        "relift_tag": tag,
        "target": target,
        "features": [feature],
        "archive": mirrored,
        "sha256": hex(&Sha256::digest(&bytes)),
    })
}

pub fn rejects_pin(out: std::process::Output, env: &str, expected: &str) {
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        !out.status.success() && err.contains(env) && err.contains(expected),
        "{err}"
    );
    assert!(!err.contains("cargo ("), "{err}");
}
