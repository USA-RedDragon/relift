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

fn send(code: &mut Vec<u8>, command: u8, params: &[u8]) {
    let mut data = [0; 16];
    data[0] = command << 3 | 1;
    data[1..=params.len()].copy_from_slice(params);
    packet(code, data);
}

fn set_io(code: &mut Vec<u8>, address: u8, value: u8) {
    code.extend([0x3e, value, 0xe0, address]);
}

fn wait_frames(code: &mut Vec<u8>) {
    code.extend([
        0x06, 6, 0xf0, 0x44, 0xfe, 144, 0x38, 0xfa, 0xf0, 0x44, 0xfe, 144, 0x30, 0xfa, 0x05, 0x20,
        0xf1,
    ]);
}

fn upload(code: &mut Vec<u8>, source_page: u8, command: u8, param: u8) {
    set_io(code, 0x40, 0);
    set_io(code, 0x42, 0);
    set_io(code, 0x43, 0);
    set_io(code, 0x47, 0xe4);
    code.extend([
        0x21,
        0,
        source_page,
        0x11,
        0,
        0x80,
        0x01,
        0,
        0x10,
        0x2a,
        0x12,
        0x13,
        0x0b,
        0x78,
        0xb1,
        0x20,
        0xf8,
    ]);
    code.extend([
        0x21, 0, 0x98, 0xaf, 0x06, 13, 0x0e, 20, 0x22, 0x3c, 0x0d, 0x20, 0xfb,
    ]);
    code.extend([0x11, 12, 0, 0x19, 0x05, 0x20, 0xf2]);
    set_io(code, 0x40, 0x91);
    send(code, command, &[param]);
    wait_frames(code);
}

fn border_rom() -> Vec<u8> {
    let mut rom = synth::rom(&synth::Spec {
        sgb: 3,
        ..synth::Spec::default()
    });
    rom[0x14b] = 0x33;
    rom[0x150..].fill(0xff);
    rom[0x4000..0x6000].fill(0);
    for row in rom[0x4000..0x4010].as_chunks_mut::<2>().0 {
        row[0] = 0x80;
    }
    for y in 0..28 {
        for x in 0..32 {
            if (x, y) == (6, 5) || !((6..26).contains(&x) && (5..23).contains(&y)) {
                let i = 0x5000 + 2 * (y * 32 + x);
                rom[i..i + 2].copy_from_slice(&[128, 0x10]);
            }
        }
    }
    rom[0x5800..0x5804].copy_from_slice(&[0, 0, 0x1f, 0]);
    let mut code = Vec::new();
    upload(&mut code, 0x40, 0x13, 1);
    upload(&mut code, 0x50, 0x14, 0);
    send(&mut code, 0x00, &[0, 0x7c]);
    send(&mut code, 0x17, &[2]);
    code.extend([0x18, 0xfe]);
    rom[0x150..0x150 + code.len()].copy_from_slice(&code);
    synth::fix_checksums(&mut rom);
    rom
}

#[test]
fn uploaded_sgb_border_presents_the_complete_picture() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-gb-sgb-border");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let rom_file = root.join("border.gb");
    let cache = root.join("cache").display().to_string();
    relift_cache::write_if_changed(&rom_file, &border_rom()).unwrap();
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
    for (model, setting, bordered) in [
        ("sgb", None, true),
        ("sgb", Some("false"), false),
        ("dmg", None, false),
    ] {
        let path = root.join("border.png");
        let mut command = relift_proc::command(&exe);
        command.args([
            "--headless",
            "--no-save",
            "--no-audio",
            "--frames",
            "22",
            "--model",
            model,
            "--png",
        ]);
        command.arg(&path);
        if let Some(setting) = setting {
            command.args(["--relift-set", &format!("video.sgb_border={setting}")]);
        }
        let out = command.output().unwrap();
        assert!(
            out.status.success(),
            "{}\n{}",
            String::from_utf8_lossy(&out.stdout),
            String::from_utf8_lossy(&out.stderr)
        );
        let file = std::fs::File::open(path).unwrap();
        let mut reader = png::Decoder::new(std::io::BufReader::new(file))
            .read_info()
            .unwrap();
        let mut pixels = vec![0; reader.output_buffer_size().unwrap()];
        let info = reader.next_frame(&mut pixels).unwrap();
        assert_eq!(
            (info.width, info.height),
            if bordered { (256, 224) } else { (160, 144) },
            "model {model}, setting {setting:?}"
        );
        assert_eq!(info.color_type, png::ColorType::Rgb);
        for (i, pixel) in pixels.as_chunks::<3>().0.iter().enumerate() {
            if bordered {
                let (x, y) = (i % 256, i / 256);
                let in_screen = (48..208).contains(&x) && (40..184).contains(&y);
                let over = x == 48 && (40..48).contains(&y);
                let expected = if in_screen && !over {
                    [0, 0, 0]
                } else if x % 8 == 0 {
                    [255, 0, 0]
                } else {
                    [0, 0, 255]
                };
                assert_eq!(pixel, &expected, "({x},{y})");
            } else if model == "sgb" {
                assert_eq!(pixel, &[0, 0, 0], "Game Boy pixel {i}");
            }
        }
    }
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
