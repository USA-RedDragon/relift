//! SGB packet tests against the lifted cartridge and its running device.

mod tiny;

use relift_gb_formats::synth;

fn joyp(code: &mut Vec<u8>, lines: u8) {
    code.extend([0x3e, lines, 0xe0, 0]);
}

fn pulse(code: &mut Vec<u8>, lines: u8) {
    joyp(code, lines);
    code.extend([0; 5]);
    joyp(code, 0x30);
    code.extend([0; 15]);
}

fn packet(code: &mut Vec<u8>, data: [u8; 16]) {
    pulse(code, 0);
    for byte in data {
        for bit in 0..8 {
            pulse(code, if byte & (1 << bit) == 0 { 0x20 } else { 0x10 });
        }
    }
    pulse(code, 0x20);
}

fn expect_id(code: &mut Vec<u8>, player: u8) {
    code.extend([0xf0, 0, 0xe6, 0x0f, 0xfe, 0x0f - player, 0x28, 1, 0xd3]);
}

/// coverage: gb/modes sgb.cmd11
#[test]
fn sgb_multiplayer_packet_cycles_four_ids_and_restores_one_player() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-gb-sgb-mlt-req");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let rom_file = root.join("multiplayer.gb");
    let case = root.join("multiplayer.case");
    let cache = root.join("cache").display().to_string();
    let mut rom = synth::rom(&synth::Spec {
        sgb: 3,
        ..synth::Spec::default()
    });
    rom[..0x100].fill(0xd3);
    rom[0x150..].fill(0xff);
    rom[0x14b] = 0x33;
    let mut code = Vec::new();
    pulse(&mut code, 0x10);
    expect_id(&mut code, 0);
    let mut mlt_req = [0; 16];
    mlt_req[..2].copy_from_slice(&[0x89, 3]);
    packet(&mut code, mlt_req);
    for player in [0, 1, 2, 3, 0] {
        expect_id(&mut code, player);
        pulse(&mut code, 0x10);
    }
    mlt_req[1] = 0;
    packet(&mut code, mlt_req);
    pulse(&mut code, 0x10);
    expect_id(&mut code, 0);
    mlt_req[1] = 1;
    packet(&mut code, mlt_req);
    for player in [0, 1, 0] {
        expect_id(&mut code, player);
        pulse(&mut code, 0x10);
    }
    code.extend([
        0x06, 3, 0x0e, 5, 0x16, 8, 0x1e, 13, 0x26, 21, 0x2e, 34, 0x40, 0x18, 0xfe,
    ]);
    rom[0x150..0x150 + code.len()].copy_from_slice(&code);
    synth::fix_checksums(&mut rom);
    relift_cache::write_if_changed(&rom_file, &rom).unwrap();
    relift_cache::write_if_changed(&case, b"protocol=mooneye\ncycles=200000\n").unwrap();
    for args in [
        vec!["--cache-dir", &cache, "import", rom_file.to_str().unwrap()],
        vec!["--cache-dir", &cache, "-j", "2", "build"],
    ] {
        let out = tiny::relift(&project, &args);
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
    }
    let exe = root
        .join("cache/projects/sample/build/host")
        .join(format!("sample{}", std::env::consts::EXE_SUFFIX));
    let run = |model| {
        relift_proc::command(&exe)
            .args([
                "--headless",
                "--no-save",
                "--no-audio",
                "--model",
                model,
                "--case",
                case.to_str().unwrap(),
            ])
            .output()
            .unwrap()
    };
    let control = run("dmg");
    let stdout = String::from_utf8_lossy(&control.stdout);
    assert!(
        !control.status.success() && stdout.contains("relift-gb: fail:"),
        "{stdout}\n{}",
        String::from_utf8_lossy(&control.stderr)
    );
    let sgb = run("sgb");
    let stdout = String::from_utf8_lossy(&sgb.stdout);
    assert!(
        sgb.status.success() && stdout.contains("relift-gb: pass:"),
        "{stdout}\n{}",
        String::from_utf8_lossy(&sgb.stderr)
    );
}
