use std::path::{Path, PathBuf};

/// A fresh scratch folder under the test target folder.
pub fn scratch(name: &str) -> PathBuf {
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("{name}-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch folder is creatable");
    dir
}

/// Whether clang is on `PATH`.
pub fn have_clang() -> bool {
    relift_proc::command("clang")
        .arg("--version")
        .output()
        .is_ok_and(|o| o.status.success())
}
