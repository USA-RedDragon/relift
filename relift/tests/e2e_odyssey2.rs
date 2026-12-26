//! End to end for the Odyssey 2 guest: a synthetic cartridge assembled here
//! (it selects the video chip on P1, writes the colour and control
//! registers through MOVX and then loops on a read of P1) with a stand-in
//! BIOS of our own (`JMP 0x400` at the reset vector and `RETR` at both
//! interrupt vectors, not a console BIOS) and a synthetic character ROM,
//! imported and built through the `relift` CLI with discovery alone, then
//! run headless for four frames; every instruction is lifted, nothing is
//! unresolved and the picture's hash is pinned. A second cartridge jumps
//! through `JMPP @A` with a value read from a port, which discovery cannot
//! know, and stops with the shared stop report. A third, two-page cartridge
//! picks its page from a value read from P1 at run time, which discovery
//! cannot know, and calls into the other page: discovery lifts the target
//! in both pages, the runtime dispatches on the page mapped, and the run
//! draws the first cartridge's picture with no stop. Skipped with a note
//! when clang is not on `PATH`.

mod tiny;

/// Our stand-in for the 8048's internal ROM.
fn bios() -> Vec<u8> {
    let mut b = vec![0u8; 0x400];
    b[..2].copy_from_slice(&[0x84, 0x00]);
    b[0x003] = 0x93;
    b[0x007] = 0x93;
    b
}

/// A synthetic character set: every byte its own pattern.
fn charset() -> Vec<u8> {
    (0..0x200u32).map(|i| (i * 37 + 11) as u8).collect()
}

fn cart(code: &[u8]) -> Vec<u8> {
    let mut rom = code.to_vec();
    rom.resize(0x800, 0xFF);
    rom
}

/// `ANL P1,#0x37; MOV R0,#0xA3; MOV A,#0x20; MOVX @R0,A; MOV R0,#0xA0;
/// MOV A,#0x08; MOVX @R0,A`, then `IN A,P1; JMP 0x40C`.
fn program() -> Vec<u8> {
    cart(&[
        0x99, 0x37, 0xB8, 0xA3, 0x23, 0x20, 0x90, 0xB8, 0xA0, 0x23, 0x08, 0x90, 0x09, 0x84, 0x0C,
    ])
}

/// `IN A,P1; JMPP @A`: the target comes from the port.
fn stray() -> Vec<u8> {
    let mut rom = cart(&[0x09, 0xB3]);
    rom[0xFF] = 0x80;
    rom
}

/// Two pages. Page 1, where the BIOS enters with P1 high: `IN A,P1;
/// ANL A,#0xFE; OUTL P1,A` maps page 0 with a value discovery does not
/// know, and `JMP 0x404` (never run) sits after it. Page 0: `CALL 0x410`
/// at 0x404, then `IN A,P1; JMP 0x406`; at 0x410 `MOV A,#0x36; OUTL P1,A`
/// and the first cartridge's register writes, then `RET`.
fn paged() -> Vec<u8> {
    let mut rom = vec![0x00u8; 0x1000];
    let mut put = |off: usize, b: &[u8]| rom[off..off + b.len()].copy_from_slice(b);
    put(0x004, &[0x94, 0x10, 0x09, 0x84, 0x06]);
    put(
        0x010,
        &[
            0x23, 0x36, 0x39, 0xB8, 0xA3, 0x23, 0x20, 0x90, 0xB8, 0xA0, 0x23, 0x08, 0x90, 0x83,
        ],
    );
    put(0x800, &[0x09, 0x53, 0xFE, 0x39, 0x84, 0x04]);
    rom
}

/// The picture's hash after four frames.
const HASH: &str = "2ad3fe86614d72fb";

fn build(name: &str, rom: &[u8]) -> (std::path::PathBuf, std::path::PathBuf, String) {
    let root = tiny::scratch(name);
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("cart.o2");
    relift_cache::write_if_changed(&image, rom).expect("the image is writable");
    let bios_path = root.join("stand-in-bios.bin");
    relift_cache::write_if_changed(&bios_path, &bios()).expect("the BIOS is writable");
    let charset_path = root.join("stand-in-charset.bin");
    relift_cache::write_if_changed(&charset_path, &charset()).expect("the charset is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let manifest = project.join("relift.toml");
    let mut toml = std::fs::read_to_string(&manifest).expect("relift.toml");
    assert!(toml.contains("guest = \"odyssey2\""), "{toml}");
    toml.push_str(&format!(
        "bios = {}\ncharset = {}\n",
        toml_string(&bios_path.display().to_string()),
        toml_string(&charset_path.display().to_string())
    ));
    relift_cache::write_if_changed(&manifest, toml.as_bytes()).expect("relift.toml is writable");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr).into_owned();
    assert!(out.status.success(), "{stderr}");
    let host = root.join("cache/projects/sample/build/host");
    (root, host, stderr)
}

#[test]
fn system_file_bindings_reject_unused_slots_and_commands() {
    let root = tiny::scratch("e2e-system-files-unused");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let manifest = project.join("relift.toml");
    for (game, slot, command, expected) in [
        ("guest = 'odyssey2'", "font", "build", "bios, charset"),
        (
            "guest = 'sms'\nconsole = 'sms'",
            "bios",
            "build",
            "takes no system files",
        ),
        (
            "guest = 'odyssey2'",
            "bios",
            "info",
            "cannot be used with info",
        ),
    ] {
        relift_cache::write_if_changed(&manifest, format!("[game]\n{game}\n").as_bytes()).unwrap();
        let out = tiny::relift(&project, &["--system-file", slot, "unused", command]);
        assert!(!out.status.success());
        let error = String::from_utf8_lossy(&out.stderr);
        assert!(
            error.contains("--system-file") && error.contains(expected),
            "{error}"
        );
        if command == "build" {
            assert!(error.contains(slot), "{error}");
        }
    }
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn system_file_bindings_reach_the_required_odyssey2_slots() {
    let root = tiny::scratch("e2e-odyssey2-system-files");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let image = root.join("cart.o2");
    relift_cache::write_if_changed(&image, &program()).unwrap();
    let cache = root.join("cache");
    let cache = cache.to_str().unwrap();
    let out = tiny::relift(
        &project,
        &["--cache-dir", cache, "import", image.to_str().unwrap()],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );

    let out = tiny::relift(&project, &["--cache-dir", cache, "build"]);
    assert!(!out.status.success());
    let error = String::from_utf8_lossy(&out.stderr);
    assert!(
        error.contains("game.bios") && error.contains("1 KiB"),
        "{error}"
    );

    let candidate = root.join("unrelated-name");
    relift_cache::write_if_changed(&candidate, &bios()).unwrap();
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache,
            "--system-file",
            "bios",
            candidate.to_str().unwrap(),
            "build",
        ],
    );
    assert!(!out.status.success());
    let error = String::from_utf8_lossy(&out.stderr);
    assert!(
        error.contains("game.charset") && error.contains("512 bytes"),
        "{error}"
    );
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn a_runtime_selected_page_executes_a_run_of_zero_bytes() {
    assert_runtime_selected_page_fill(0x00, "zero");
}

#[test]
fn a_runtime_selected_page_executes_a_run_of_ff_bytes() {
    assert_runtime_selected_page_fill(0xFF, "ff");
}

fn assert_runtime_selected_page_fill(fill: u8, name: &str) {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let mut rom = vec![0; 0x2000];
    for p in 0..3 {
        let page = &mut rom[p * 0x800..(p + 1) * 0x800];
        page[0x004..0x00C].fill(fill);
        page[0x00C..0x00E].copy_from_slice(&[0x84, 0x20]);
        page[0x020..0x02D].copy_from_slice(&[
            0xB8, 0xA3, 0x23, 0x20, 0x90, 0xB8, 0xA0, 0x23, 0x08, 0x90, 0x09, 0x84, 0x2A,
        ]);
    }
    rom[0x1800..0x1806].copy_from_slice(&[0x09, 0x53, 0x36, 0x39, 0x84, 0x04]);
    let (root, host, stderr) = build(&format!("e2e-odyssey2-fill-{name}"), &rom);
    assert!(stderr.contains("0 not lifted"), "{stderr}");
    assert!(stderr.contains("0 unresolved"), "{stderr}");
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", "4", "--no-audio"])
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        out.status.success(),
        "{name}: {stdout}\n{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(stdout.trim_end(), format!("frames 4 hash {HASH}"), "{name}");
    let _ = std::fs::remove_dir_all(&root);
}

fn toml_string(s: &str) -> String {
    format!("\"{}\"", s.replace('\\', "\\\\").replace('"', "\\\""))
}

#[test]
fn the_synthetic_cartridge_builds_through_the_cli_and_runs_headless() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (root, host, stderr) = build("e2e-odyssey2", &program());
    assert!(stderr.contains("0 not lifted"), "{stderr}");
    assert!(stderr.contains("0 unresolved"), "{stderr}");
    let unresolved = std::fs::read_to_string(host.join("unresolved.txt")).expect("unresolved.txt");
    assert!(unresolved.is_empty(), "{unresolved}");
    let unlifted = std::fs::read_to_string(host.join("unlifted.txt")).expect("unlifted.txt");
    assert!(unlifted.is_empty(), "{unlifted}");
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", "4", "--no-audio"])
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        out.status.success(),
        "{stdout}\n{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(
        stdout.trim_end(),
        format!("frames 4 hash {HASH}"),
        "{stdout}"
    );
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn a_jump_to_code_discovery_did_not_find_stops_with_the_report() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (root, host, _) = build("e2e-odyssey2-stray", &stray());
    let unresolved = std::fs::read_to_string(host.join("unresolved.txt")).expect("unresolved.txt");
    assert!(unresolved.contains("401"), "{unresolved}");
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", "4", "--no-audio"])
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .expect("the program runs");
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "{stderr}");
    assert!(stderr.contains("missed code"), "{stderr}");
    assert!(stderr.contains("no lifted code at guest 0x4"), "{stderr}");
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn a_page_picked_at_run_time_runs_the_code_lifted_for_every_page() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (root, host, stderr) = build("e2e-odyssey2-paged", &paged());
    assert!(stderr.contains("0 not lifted"), "{stderr}");
    assert!(stderr.contains("0 unresolved"), "{stderr}");
    assert!(stderr.contains("2 cartridge pages"), "{stderr}");
    let unresolved = std::fs::read_to_string(host.join("unresolved.txt")).expect("unresolved.txt");
    assert!(unresolved.is_empty(), "{unresolved}");
    let assumed = std::fs::read_to_string(host.join("assumed.txt")).expect("assumed.txt");
    assert!(assumed.is_empty(), "{assumed}");
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", "4", "--no-audio"])
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        out.status.success(),
        "{stdout}\n{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(
        stdout.trim_end(),
        format!("frames 4 hash {HASH}"),
        "{stdout}"
    );
    let _ = std::fs::remove_dir_all(&root);
}
