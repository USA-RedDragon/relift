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
