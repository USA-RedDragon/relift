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

fn run_wasi(image_data: &[u8], witness: &str, case: &str) {
    run_wasi_with_board(image_data, witness, case, None);
}

fn run_wasi_with_board(image_data: &[u8], witness: &str, case: &str, board: Option<&[u8]>) {
    if relift_build::find_tool("zig").is_none() {
        relift_build::skip_test("zig is not on PATH");
        return;
    }
    let root = tiny::scratch(&format!("{witness}-{case}"));
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let image = root.join("red.md");
    relift_cache::write_if_changed(&image, image_data).unwrap();
    if let Some(bytes) = board {
        relift_cache::write_if_changed(&root.join("red.md.board.toml"), bytes).unwrap();
    }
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
        .arg(format!("../runtime/host/wasm/tests/{witness}"))
        .arg(&wasm)
        .arg(case)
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

#[test]
fn genesis_wasi_cartridge() {
    run_wasi(&cartridge(), "genesis.mjs", "red");
}

#[test]
fn floating_m3_keeps_the_lifted_genesis_cartridge() {
    run_wasi_with_board(
        &cartridge(),
        "genesis.mjs",
        "m3-floating",
        Some(b"m3 = \"floating\"\n"),
    );
}

fn jump_to(code: &mut Vec<u16>, branch: u16, target: usize) {
    let from = code.len() + 1;
    let distance = i16::try_from((target as isize - from as isize) * 2).unwrap();
    code.extend([branch, distance as u16]);
}

fn color(code: &mut Vec<u16>, value: u16) {
    for (value, port) in [(0xc000, 4), (0, 4), (value, 0)] {
        code.extend([0x33fc, value, 0x00c0, port]);
    }
}

fn keyboard_cartridge() -> Vec<u8> {
    let mut rom = cartridge();
    let mut code = vec![
        0x46fc, 0x2700, 0x33fc, 0x8144, 0x00c0, 4, 0x207c, 0x00a1, 0x0005, 0x13fc, 0x0060, 0x00a1,
        0x000b, 0x10bc, 0x0060, 0x7800,
    ];
    color(&mut code, 0);
    let poll = code.len();
    for slot in 0..13 {
        let reg = match slot {
            8 => 2,
            9 => 3,
            10 => 6,
            _ => 0,
        };
        code.extend([0x10bc, if slot % 2 == 0 { 0x20 } else { 0 }]);
        code.extend([0x4e71; 54]);
        code.extend([0x1010 | reg << 9, 0x0200 | reg, 0x000f]);
    }
    code.extend([0x10bc, 0x0060, 0xe90b, 0x8606]);
    code.extend([0x0c03, 0x0012, 0x6600, 0]);
    let letter = code.len() - 1;
    code.extend([0x0c02, 0x000e, 0x6600, 0]);
    let shift_release = code.len() - 1;
    code.push(0x7801);
    color(&mut code, 0x000e);
    jump_to(&mut code, 0x6000, poll);
    code[shift_release] = ((code.len() - shift_release) * 2) as u16;
    code.extend([0x0c02, 0x0007]);
    jump_to(&mut code, 0x6600, poll);
    code.push(0x7800);
    color(&mut code, 0x0eee);
    jump_to(&mut code, 0x6000, poll);
    code[letter] = ((code.len() - letter) * 2) as u16;
    code.extend([0x0c03, 0x001c]);
    jump_to(&mut code, 0x6600, poll);
    code.extend([0x0c02, 0x0007, 0x6600, 0]);
    let letter_press = code.len() - 1;
    color(&mut code, 0x0e00);
    jump_to(&mut code, 0x6000, poll);
    code[letter_press] = ((code.len() - letter_press) * 2) as u16;
    code.extend([0x0c02, 0x000e]);
    jump_to(&mut code, 0x6600, poll);
    code.extend([0x7061, 0x4a04, 0x6700, 6, 0x0a00, 0x0020, 0x0c00, 0x0041]);
    jump_to(&mut code, 0x6600, poll);
    color(&mut code, 0x00e0);
    jump_to(&mut code, 0x6000, poll);
    for (word, dst) in code.into_iter().zip(rom[0x200..].as_chunks_mut::<2>().0) {
        *dst = word.to_be_bytes();
    }
    rom
}

#[test]
fn genesis_wasi_keyboard_reports_make_break_and_shifted_ascii() {
    run_wasi(&keyboard_cartridge(), "genesis-keyboard.mjs", "saturn");
}

#[test]
fn genesis_wasi_keyboard_converts_scancodes_to_us_ascii() {
    let Some(python) = relift_build::find_tool("python3") else {
        relift_build::skip_test(
            "python3 is not on PATH to assemble the synthetic keyboard cartridge",
        );
        return;
    };
    let root = tiny::scratch("genesis-keyboard-ascii-source");
    std::fs::create_dir_all(&root).unwrap();
    let image = root.join("keyboard.md");
    let built = relift_proc::command(python)
        .arg("../runtime/host/wasm/tests/genesis-keyboard-ascii.py")
        .arg(&image)
        .output()
        .unwrap();
    assert!(
        built.status.success(),
        "{}",
        String::from_utf8_lossy(&built.stderr)
    );
    let bytes = std::fs::read(&image).unwrap();
    std::fs::remove_dir_all(root).unwrap();
    run_wasi(&bytes, "genesis-keyboard-ascii.mjs", "us-ascii");
}

#[test]
fn genesis_wasi_routes_only_fitted_ext_connector() {
    let Some(python) = relift_build::find_tool("python3") else {
        relift_build::skip_test("python3 is not on PATH for the EXT connector cartridge");
        return;
    };
    let root = tiny::scratch("genesis-ext-connector-source");
    std::fs::create_dir_all(&root).unwrap();
    let image = root.join("ext.md");
    let built = relift_proc::command(python)
        .arg("../runtime/host/wasm/tests/genesis-ext-connector.py")
        .arg(&image)
        .output()
        .unwrap();
    assert!(
        built.status.success(),
        "{}",
        String::from_utf8_lossy(&built.stderr)
    );
    let bytes = std::fs::read(&image).unwrap();
    std::fs::remove_dir_all(root).unwrap();
    run_wasi(&bytes, "genesis-ext-connector.mjs", "ext");
}

fn mouse_cartridge(case: &str) {
    let Some(python) = relift_build::find_tool("python3") else {
        relift_build::skip_test("python3 is not on PATH to assemble the synthetic mouse cartridge");
        return;
    };
    let root = tiny::scratch(&format!("genesis-mouse-source-{case}"));
    std::fs::create_dir_all(&root).unwrap();
    let image = root.join("mouse.md");
    let built = relift_proc::command(python)
        .args(["../runtime/host/wasm/tests/genesis-mouse.py", case])
        .arg(&image)
        .output()
        .unwrap();
    assert!(
        built.status.success(),
        "{}",
        String::from_utf8_lossy(&built.stderr)
    );
    let bytes = std::fs::read(&image).unwrap();
    std::fs::remove_dir_all(root).unwrap();
    run_wasi(&bytes, "genesis-mouse.mjs", case);
}

#[test]
fn genesis_wasi_reads_mouse_motion_and_clicks_on_a_direct_port() {
    mouse_cartridge("direct");
}

#[test]
fn genesis_wasi_reads_mouse_motion_and_clicks_through_team_player() {
    mouse_cartridge("tap");
}

fn keypad_cartridge() -> Vec<u8> {
    let mut rom = cartridge();
    let mut code = vec![
        0x46fc, 0x2700, 0x33fc, 0x8144, 0x00c0, 4, 0x207c, 0x00a1, 0x0005, 0x13fc, 0x0060, 0x00a1,
        0x000b, 0x10bc, 0x0060,
    ];
    let poll = code.len();
    for nibble in 0..8 {
        code.extend([0x10bc, if nibble % 2 == 0 { 0x20 } else { 0 }]);
    }
    code.extend([0x1010, 0x10bc, 0x0060, 0x0200, 8]);
    let branch = code.len() + 1;
    code.extend([0x6700, 0]);
    color(&mut code, 0x000e);
    jump_to(&mut code, 0x6000, poll);
    code[branch] = ((code.len() - branch) * 2) as u16;
    color(&mut code, 0);
    jump_to(&mut code, 0x6000, poll);
    for (word, dst) in code.into_iter().zip(rom[0x200..].as_chunks_mut::<2>().0) {
        *dst = word.to_be_bytes();
    }
    rom
}

#[test]
fn genesis_wasi_keypad_enter_is_independent_of_main_enter() {
    run_wasi(&keypad_cartridge(), "genesis-keypad.mjs", "keypad");
}

fn saturn_controls_cartridge() -> Vec<u8> {
    let mut rom = cartridge();
    let mut code = vec![
        0x46fc, 0x2700, 0x33fc, 0x8144, 0x00c0, 4, 0x207c, 0x00a1, 0x0005, 0x13fc, 0x0060, 0x00a1,
        0x000b, 0x10bc, 0x0060, 0x7a00,
    ];
    let poll = code.len();
    for slot in 0..13 {
        code.extend([0x10bc, if slot % 2 == 0 { 0x20 } else { 0 }]);
        code.extend([0x4e71; 54]);
        if (7..=10).contains(&slot) {
            let reg = slot - 6;
            code.extend([0x1010 | reg << 9, 0x0200 | reg, 0x000f]);
        }
    }
    code.extend([0x10bc, 0x0060]);
    for (locks, state, high, low, rgb) in [
        (4, 0xe, 1, 4, 0x00e),
        (4, 7, 1, 4, 0x0e0),
        (3, 0xe, 1, 1, 0xe00),
        (3, 7, 1, 1, 0xeee),
        (7, 0xe, 7, 8, 0x0ee),
        (0, 7, 7, 8, 0xe0e),
    ] {
        let first = code.len();
        for (reg, value) in [locks, state, high, low].into_iter().enumerate() {
            code.extend([0x0c01 + reg as u16, value, 0x6600, 0]);
        }
        let release = (locks, state, high, low) == (4, 7, 1, 4);
        if release {
            code.extend([0x0c05, 1, 0x6600, 0, 0x7a00]);
        } else if (locks, state, high, low) == (4, 0xe, 1, 4) {
            code.push(0x7a01);
        }
        color(&mut code, rgb);
        jump_to(&mut code, 0x6000, poll);
        for reg in 0..(4 + usize::from(release)) {
            let branch = first + reg * 4 + 3;
            code[branch] = ((code.len() - branch) * 2) as u16;
        }
    }
    jump_to(&mut code, 0x6000, poll);
    for (word, dst) in code.into_iter().zip(rom[0x200..].as_chunks_mut::<2>().0) {
        *dst = word.to_be_bytes();
    }
    rom
}

#[test]
fn genesis_wasi_saturn_keyboard_reports_ctrl_alt_f11_and_locks() {
    run_wasi(
        &saturn_controls_cartridge(),
        "genesis-saturn-controls.mjs",
        "saturn-controls",
    );
}
