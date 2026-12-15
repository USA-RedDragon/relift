//! Builds lifted modules with the wasm runtime layer into programs.

use std::path::{Path, PathBuf};

use relift_wasm::Built;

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

fn runtime() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../runtime")
}

/// Writes `built` and `main` (the C of `main.c`) into `dir`, compiles them
/// with the wasm layer at `RELIFT_WASM_OPT` (default `-O1`) and links
/// `dir/prog`. Panics with clang's output when a compile fails.
pub fn build(dir: &Path, built: &Built, main: &str) -> PathBuf {
    let rt = runtime();
    let mut sources = Vec::new();
    for f in &built.files {
        let p = dir.join(&f.name);
        relift_cache::write_if_changed(&p, f.text.as_bytes()).expect("writes");
        if f.name.ends_with(".c") {
            sources.push(p);
        }
    }
    for (name, text) in [("module.c", built.module_c.as_str()), ("main.c", main)] {
        let p = dir.join(name);
        relift_cache::write_if_changed(&p, text.as_bytes()).expect("writes");
        sources.push(p);
    }
    sources.push(rt.join("cpus/wasm/wasm.c"));
    sources.push(rt.join("cpus/wasm/wasi.c"));
    let exe = dir.join("prog");
    let mut cmd = relift_proc::command("clang");
    let opt = std::env::var("RELIFT_WASM_OPT").unwrap_or_else(|_| "-O1".into());
    cmd.arg(opt);
    cmd.args([
        "-std=gnu11",
        "-w",
        "-ffp-contract=off",
        "-fno-fast-math",
        "-D_GNU_SOURCE",
    ]);
    cmd.arg(format!("-I{}", rt.join("core/include").display()));
    cmd.arg(format!("-I{}", rt.join("cpus/wasm/include").display()));
    cmd.arg(format!("-I{}", rt.join("cpus/wasm").display()));
    cmd.arg(format!("-I{}", dir.display()));
    cmd.args(&sources);
    cmd.args(["-lm", "-o"]).arg(&exe);
    let out = cmd.output().expect("clang runs");
    assert!(
        out.status.success(),
        "clang failed:\n{}",
        String::from_utf8_lossy(&out.stderr)
    );
    exe
}
