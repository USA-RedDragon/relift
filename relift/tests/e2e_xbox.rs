//! End to end for the original Xbox guest: a synthetic XBE assembled here
//! (its code turns interrupts off and on, prints a line through DbgPrint
//! and leaves through HalReturnToFirmware, both reached through its kernel
//! thunk table) imported and built through the `relift` CLI with the CPL0
//! frontend, then run: the line is on stdout and the program exits 0.
//! Skipped with a note when clang is not on `PATH`.

mod tiny;

#[path = "../../guests/xbox/guest/tests/common/mod.rs"]
mod xbe;

const LINE: &str = "hello from a synthetic xbe";

/// `cli; sti; push 0x13100; call [0x12000]; add esp, 4; push 2;
/// call [0x12004]; jmp $`, the thunks DbgPrint (8) and
/// HalReturnToFirmware (49), and the line at 0x13100.
fn image() -> Vec<u8> {
    let mut s = xbe::spec();
    let code: &[u8] = &[
        0xFA, 0xFB, 0x68, 0x00, 0x31, 0x01, 0x00, 0xFF, 0x15, 0x00, 0x20, 0x01, 0x00, 0x83, 0xC4,
        0x04, 0x6A, 0x02, 0xFF, 0x15, 0x04, 0x20, 0x01, 0x00, 0xEB, 0xFE,
    ];
    s.sections[0].data[..code.len()].copy_from_slice(code);
    s.sections[1].data[..12].copy_from_slice(&[0x08, 0, 0, 0x80, 0x31, 0, 0, 0x80, 0, 0, 0, 0]);
    let mut data = vec![0u8; 0x200];
    let line = format!("{LINE}\n");
    data[0x100..0x100 + line.len()].copy_from_slice(line.as_bytes());
    s.sections[2].data = data;
    xbe::build_xbe(&s)
}

#[test]
fn a_synthetic_xbe_prints_through_dbgprint_and_returns_to_firmware() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-xbox");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let path = root.join("default.xbe");
    relift_cache::write_if_changed(&path, &image()).expect("the XBE is writable");
    let cache = root.join("cache").display().to_string();
    let path = path.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &path]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let toml = std::fs::read_to_string(project.join("relift.toml")).expect("relift.toml");
    assert!(toml.contains("guest = \"xbox\""), "{toml}");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr).into_owned();
    assert!(out.status.success(), "{stderr}");
    assert!(stderr.contains(" 0 not lifted"), "{stderr}");
    let host = root.join("cache/projects/sample/build/host");
    let run = relift_proc::command(host.join("sample"))
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&run.stdout);
    assert!(
        run.status.success(),
        "{stdout}\n{}",
        String::from_utf8_lossy(&run.stderr)
    );
    assert_eq!(stdout.trim_end(), LINE, "{stdout}");
    let _ = std::fs::remove_dir_all(&root);
}
