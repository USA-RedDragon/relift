mod tiny;

use std::path::{Path, PathBuf};

const PADS: u32 = (1 << 4) | (1 << 13) | (1 << 15) | (1 << 16);

fn cartridge() -> Vec<u8> {
    let mut rom = vec![0u8; 0x8000];
    let mut code = vec![
        0xf3, 0x31, 0xf0, 0xdf, 0x3e, 0x04, 0xd3, 0xbf, 0x3e, 0x80, 0xd3, 0xbf, 0x3e, 0x00, 0xd3,
        0xbf, 0x3e, 0x81, 0xd3, 0xbf, 0x3e, 0x00, 0xd3, 0xbf, 0x3e, 0x87, 0xd3, 0xbf,
    ];
    let poll = code.len() as u16;
    let samples = [
        (0x3f, 0xdc, 0x3f, 0x2f),
        (0x3f, 0xdd, 0xcf, 0xc7),
        (0x05, 0xdc, 0x3f, 0x23),
        (0x05, 0xdd, 0xcf, 0x04),
        (0xa5, 0xdc, 0x3f, 0x2f),
        (0xa5, 0xdd, 0xcf, 0xc7),
    ];
    let mut branches = Vec::new();
    for (i, (control, port, mask, _)) in samples.into_iter().enumerate() {
        code.extend([0x3e, control, 0xd3, 0x3f, 0xdb, port, 0xe6, mask]);
        code.extend([0x32, (i + 1) as u8, 0xc0]);
    }
    for (i, (_, _, _, expected)) in samples.into_iter().enumerate() {
        code.extend([0x3a, (i + 1) as u8, 0xc0, 0xfe, expected, 0x20, 0]);
        branches.push(code.len() - 1);
    }
    code.extend([0x3e, 0x03, 0x18, 0x02]);
    let idle = code.len();
    code.extend([
        0x3e, 0x00, 0x47, 0x3e, 0x10, 0xd3, 0xbf, 0x3e, 0xc0, 0xd3, 0xbf, 0x78, 0xd3, 0xbe,
    ]);
    code.extend([0x3e, 0x5a, 0x32, 0, 0xc0, 0xc3]);
    code.extend(poll.to_le_bytes());
    for branch in branches {
        code[branch] = (idle - branch - 1) as u8;
    }
    rom[..code.len()].copy_from_slice(&code);
    rom[0x7ff0..0x7ff8].copy_from_slice(b"TMR SEGA");
    rom[0x7fff] = 0x4c;
    rom
}

fn build(case: &str, target: Option<&str>) -> (PathBuf, PathBuf) {
    let root = tiny::scratch(case);
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let image = root.join("slot.md");
    relift_cache::write_if_changed(&image, &cartridge()).unwrap();
    relift_cache::write_if_changed(&root.join("slot.md.board.toml"), b"m3 = \"low\"\n").unwrap();
    let cache = root.join("cache");
    let cache_arg = cache.to_str().unwrap();
    let imported = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache_arg,
            "import",
            "--guest",
            "genesis",
            image.to_str().unwrap(),
        ],
    );
    assert!(
        imported.status.success(),
        "{}",
        String::from_utf8_lossy(&imported.stderr)
    );
    let manifest = std::fs::read_to_string(project.join("relift.toml")).unwrap();
    assert!(
        manifest.lines().any(|line| line == "board = \"genesis\""),
        "{manifest}"
    );
    std::fs::remove_file(root.join("slot.md.board.toml")).unwrap();
    let runtime = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
    let mut args = vec![
        "--cache-dir",
        cache_arg,
        "--runtime-dir",
        runtime.to_str().unwrap(),
        "-j",
        "4",
        "build",
    ];
    if let Some(target) = target {
        args.extend(["--target", target]);
    }
    let built = tiny::relift(&project, &args);
    assert!(
        built.status.success(),
        "{}",
        String::from_utf8_lossy(&built.stderr)
    );
    let program = if target.is_some() {
        project.join("program.wasm")
    } else {
        cache.join("projects/sample/build/host/sample")
    };
    assert!(program.is_file(), "{}", program.display());
    (root, program)
}

fn native_samples(program: &Path, root: &Path, mask: u32) -> [u8; 7] {
    let script = root.join("input.tsv");
    relift_cache::write_if_changed(&script, format!("0 {mask:x}\n").as_bytes()).unwrap();
    let ram = root.join("ram.bin");
    let out = relift_proc::command(program)
        .args(["--headless", "--frames", "4", "--dump-ram"])
        .arg(&ram)
        .arg("--input")
        .arg(&script)
        .current_dir(root)
        .output()
        .unwrap();
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    std::fs::read(ram).unwrap()[..7].try_into().unwrap()
}

#[test]
fn m3_cartridge_native_reads_two_genesis_pads_as_lifted_sms() {
    let (root, program) = build("e2e-genesis-m3-native", None);
    let pressed = native_samples(&program, &root, PADS);
    assert_eq!(pressed, [0x5a, 0x2f, 0xc7, 0x23, 0x04, 0x2f, 0xc7]);
    let idle = native_samples(&program, &root, 0);
    assert_eq!(idle, [0x5a, 0x3f, 0xcf, 0x33, 0x0c, 0x3f, 0xcf]);
    let both_b = native_samples(&program, &root, (1 << 4) | (1 << 12));
    assert_eq!(both_b, [0x5a, 0x2f, 0xcb, 0x33, 0x0c, 0x2f, 0xcb]);
    let both_c = native_samples(&program, &root, (1 << 5) | (1 << 13));
    assert_eq!(both_c, [0x5a, 0x1f, 0xc7, 0x33, 0x0c, 0x1f, 0xc7]);
    std::fs::remove_dir_all(root).unwrap();
}

fn wasi(transport: &str) {
    let (root, program) = build(
        &format!("e2e-genesis-m3-wasi-{transport}"),
        Some("wasm32-wasip1"),
    );
    let out = relift_proc::command("node")
        .arg("../runtime/host/wasm/tests/genesis-m3.mjs")
        .arg(program)
        .arg(PADS.to_string())
        .arg(transport)
        .output()
        .unwrap();
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn m3_cartridge_wasi_reads_two_genesis_pads_as_lifted_sms() {
    wasi("packed");
}

#[test]
fn m3_cartridge_wasi_browser_events_reach_both_pads() {
    wasi("events");
}
