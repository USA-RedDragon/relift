//! A native lifted Genesis cartridge sends an authored raster over the controller port.
#![cfg(target_os = "linux")]

mod tiny;

fn printer_rom() -> Vec<u8> {
    let mut rom = vec![0; 0x8000];
    rom[..8].copy_from_slice(&[0, 0xff, 0xff, 0xf0, 0, 0, 2, 0]);
    rom[0x100..0x110].copy_from_slice(b"SEGA MEGA DRIVE ");
    rom[0x1a4..0x1a8].copy_from_slice(&0x7fffu32.to_be_bytes());
    rom[0x1f0..0x1f3].copy_from_slice(b"U  ");
    let mut code = Vec::new();
    let mut write = |addr: u8, data: u8| code.extend([0x13, 0xfc, 0, data, 0, 0xa1, 0, addr]);
    write(5, 0xff);
    write(0x0b, 7);
    for data in [0x1bu8, b'L', 1, 0, 0x80] {
        for bit in (0..8).rev() {
            let b = (data >> bit) & 1;
            write(5, 0xfc | b);
            write(5, 0xfe | b);
        }
        write(5, 0xfb);
        write(5, 0xff);
    }
    code.extend([0x60, 0xfe]);
    rom[0x200..0x200 + code.len()].copy_from_slice(&code);
    rom
}

#[test]
fn genesis_native_printer_uses_the_game_folder_and_startup_device() {
    let root = tiny::scratch("genesis-native-printer");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let data = root.join("data");
    let image = root.join("print.md");
    let rom = printer_rom();
    relift_cache::write_if_changed(&image, &rom).unwrap();
    let cache = root.join("cache");
    let env = [
        ("XDG_DATA_HOME", data.to_str().unwrap()),
        ("RELIFT_VIDEO", "headless"),
    ];
    let run = |args: &[&str]| {
        let mut cmd = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "4"];
        cmd.extend(args);
        let out = tiny::relift_env(&project, &cmd, &env);
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
        out
    };
    run(&["import", image.to_str().unwrap()]);
    let out = run(&[
        "run",
        "--",
        "--headless",
        "--no-audio",
        "--frames",
        "2",
        "--relift-set",
        "genesis.p2.device=printer",
    ]);
    assert!(String::from_utf8_lossy(&out.stdout).contains("frames 2 NTSC"));
    let hash = relift_stage::hex(&relift_stage::sha256(&rom));
    let base = data.join("relift");
    let paper = base
        .join("games")
        .join(format!("genesis-{hash}"))
        .join("printer.pbm");
    let mut expected = b"P4\n1 16\n\x80\x80".to_vec();
    expected.resize(24, 0);
    assert_eq!(
        std::fs::read(paper).expect("per-game print image"),
        expected
    );
    assert!(!project.join("printer.pbm").exists());
    assert!(!base.join("printer.pbm").exists());
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn genesis_printer_outputs_guest_calculated_cmyk_on_native_and_wasi() {
    let Some(python) = relift_build::find_tool("python3") else {
        relift_build::skip_test("no python3 to generate the Genesis CMYK cartridge");
        return;
    };
    let Some(node) = relift_build::find_tool("node") else {
        relift_build::skip_test("no node to run the WASI Genesis CMYK cartridge");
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
    let root = tiny::scratch("genesis-printer-cmyk");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let data = root.join("data");
    let image = root.join("color.md");
    let cache = root.join("cache");
    let fixture =
        std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime/host/wasm/tests");
    let verify = |out: std::process::Output| {
        assert!(
            out.status.success(),
            "{}\n{}",
            String::from_utf8_lossy(&out.stdout),
            String::from_utf8_lossy(&out.stderr)
        );
    };
    let oracle = |mode, path: &std::path::Path| {
        verify(
            relift_proc::command(&python)
                .arg(fixture.join("genesis-printer-cmyk.py"))
                .arg(mode)
                .arg(path)
                .output()
                .unwrap(),
        );
    };
    oracle("rom", &image);
    let env = [
        ("XDG_DATA_HOME", data.to_str().unwrap()),
        ("RELIFT_VIDEO", "headless"),
        ("RELIFT_REPORT_DIR", root.to_str().unwrap()),
    ];
    let run = |args: &[&str]| {
        let mut cmd = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "4"];
        cmd.extend(args);
        verify(tiny::relift_env(&project, &cmd, &env));
    };
    run(&["import", image.to_str().unwrap()]);
    let ram = root.join("ram.bin");
    run(&[
        "run",
        "--",
        "--headless",
        "--no-audio",
        "--frames",
        "8",
        "--dump-ram",
        ram.to_str().unwrap(),
        "--relift-set",
        "genesis.p2.device=printer",
    ]);
    oracle("ram", &ram);
    let rom = std::fs::read(image).unwrap();
    let hash = relift_stage::hex(&relift_stage::sha256(&rom));
    let paper = data.join(format!("relift/games/genesis-{hash}/printer.ppm"));
    oracle("ppm", &paper);
    run(&["build", "--target", "wasm32-wasip1"]);
    verify(
        relift_proc::command(node)
            .arg(fixture.join("genesis-printer-cmyk.mjs"))
            .arg(project.join("program.wasm"))
            .output()
            .unwrap(),
    );
    std::fs::remove_dir_all(root).unwrap();
}
