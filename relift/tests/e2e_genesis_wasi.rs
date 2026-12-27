//! Lift a cartridge which writes red to CRAM and spins on the main CPU.

mod tiny;

fn cartridge() -> Vec<u8> {
    let mut rom = vec![0; 0x8000];
    rom[..8].copy_from_slice(&[0, 0xff, 0xff, 0xf0, 0, 0, 2, 0]);
    rom[0x100..0x110].copy_from_slice(b"SEGA MEGA DRIVE ");
    rom[0x1a4..0x1a8].copy_from_slice(&0x7fffu32.to_be_bytes());
    rom[0x1f0..0x1f3].copy_from_slice(b"U  ");
    let mut offset = 0x200;
    for (value, port) in [(0x8144u16, 4), (0xc000, 4), (0, 4), (0xe, 0)] {
        let [hi, lo] = value.to_be_bytes();
        rom[offset..offset + 8].copy_from_slice(&[0x33, 0xfc, hi, lo, 0, 0xc0, 0, port]);
        offset += 8;
    }
    rom[offset..offset + 2].copy_from_slice(&[0x60, 0xfe]);
    rom
}

#[test]
fn genesis_wasi_cartridge() {
    if relift_build::find_tool("zig").is_none() {
        relift_build::skip_test("zig is not on PATH");
        return;
    }
    let root = tiny::scratch("genesis-wasi");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let image = root.join("red.md");
    relift_cache::write_if_changed(&image, &cartridge()).unwrap();
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(
        &project,
        &["--cache-dir", &cache, "import", image.to_str().unwrap()],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(
        std::fs::read_to_string(project.join("relift.toml"))
            .unwrap()
            .contains("guest = \"genesis\"")
    );
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            &cache,
            "-j",
            "4",
            "build",
            "--target",
            "wasm32-wasip1",
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let wasm = project.join("program.wasm");
    assert!(wasm.is_file());
    assert!(project.join("index.html").is_file());
    let Some(node) = relift_build::find_tool("node") else {
        relift_build::skip_test("node is not on PATH to run the linked Genesis module");
        return;
    };
    if !relift_proc::command(&node)
        .args(["-e", "process.exit(WebAssembly.Suspending ? 0 : 1)"])
        .status()
        .unwrap()
        .success()
    {
        relift_build::skip_test("node lacks WebAssembly JSPI");
        return;
    }
    let run = relift_proc::command(node)
        .arg("../runtime/host/wasm/tests/genesis.mjs")
        .arg(&wasm)
        .output()
        .unwrap();
    assert!(
        run.status.success(),
        "{}",
        String::from_utf8_lossy(&run.stderr)
    );
    println!("{}", String::from_utf8_lossy(&run.stdout));
    std::fs::remove_dir_all(root).unwrap();
}
