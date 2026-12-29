//! The cartridge records the guest PC and stack at each Z80 vector.

mod tiny;

fn write_code(rom: &mut [u8], at: usize, code: &[u8]) {
    rom[at..at + code.len()].copy_from_slice(code);
}

fn restart_handler(result: u8) -> [u8; 6] {
    [0xe1, 0xe5, 0x22, result, 0xc0, 0xc9]
}

fn cartridge() -> (Vec<u8>, u16, u16, u16) {
    let mut rom = vec![0xff; 0x8000];
    write_code(&mut rom, 0, &[0xc3, 0x00, 0x01]);
    for slot in 1..7 {
        write_code(
            &mut rom,
            slot * 8,
            &restart_handler(0x10 + (slot * 2) as u8),
        );
    }
    write_code(&mut rom, 0x38, &[0xc3, 0x10, 0x01]);
    write_code(&mut rom, 0x66, &[0xc3, 0xa0, 0x02]);
    write_code(
        &mut rom,
        0x100,
        &[
            0x21, 0, 0, 0x39, 0x7c, 0xfe, 0xdf, 0xc2, 0x40, 0x01, 0x7d, 0xfe, 0xee, 0xca, 0x00,
            0x02, 0xc3, 0x40, 0x01,
        ],
    );
    write_code(
        &mut rom,
        0x110,
        &[0x3a, 0x01, 0xc0, 0xb7, 0xc2, 0x70, 0x02, 0xc3, 0x30, 0x02],
    );
    write_code(
        &mut rom,
        0x140,
        &[0x3e, 0x5c, 0x32, 0x05, 0xc0, 0xc3, 0x80, 0x01],
    );
    write_code(&mut rom, 0x200, &restart_handler(0x10));
    write_code(&mut rom, 0x230, &restart_handler(0x1e));
    write_code(
        &mut rom,
        0x270,
        &[
            0xe1, 0xe5, 0x22, 0x22, 0xc0, 0xdb, 0xbf, 0x21, 0, 0, 0x39, 0x22, 0x26, 0xc0, 0xed,
            0x4d,
        ],
    );
    write_code(
        &mut rom,
        0x2a0,
        &[
            0xe1, 0xe5, 0x22, 0x24, 0xc0, 0x21, 0, 0, 0x39, 0x22, 0x28, 0xc0, 0x3e, 0x6e, 0x32,
            0x03, 0xc0, 0xed, 0x45,
        ],
    );
    let mut main = vec![0xf3, 0x31, 0xf0, 0xdf, 0xaf];
    for offset in [1, 2, 3, 4, 0x24, 0x25] {
        main.extend([0x32, offset, 0xc0]);
    }
    let first_rst_return = 0x181 + main.len() as u16;
    main.extend((0..8).map(|vector| 0xc7 + vector * 8));
    main.extend([
        0x3e, 0x01, 0x32, 0x01, 0xc0, 0xed, 0x56, 0x3e, 0x60, 0xd3, 0xbf, 0x3e, 0x81, 0xd3, 0xbf,
        0xfb, 0x76,
    ]);
    let irq_return = 0x180 + main.len() as u16;
    main.extend([0x3e, 0xa6, 0x32, 0x02, 0xc0]);
    let pause_wait = 0x180 + main.len() as u16;
    main.extend([
        0x3a, 0x03, 0xc0, 0xb7, 0x28, 0xfa, 0x3e, 0x61, 0x32, 0x04, 0xc0, 0x18, 0xfe,
    ]);
    write_code(&mut rom, 0x180, &main);
    rom[0x7ff0..0x7ff8].copy_from_slice(b"TMR SEGA");
    rom[0x7fff] = 0x4c;
    (rom, first_rst_return, irq_return, pause_wait)
}

#[test]
fn lifted_sms_records_reset_restart_im1_and_pause_vectors() {
    let root = tiny::scratch("e2e-sms-vectors");
    let (rom, first_rst_return, irq_return, pause_wait) = cartridge();
    let image = root.join("vectors.sms");
    relift_cache::write_if_changed(&image, &rom).unwrap();
    let cache = root.join("cache");
    let c = cache.to_str().unwrap();
    let project = root.join("vectors");
    std::fs::create_dir(&project).unwrap();
    let imported = tiny::relift(
        &project,
        &["--cache-dir", c, "import", image.to_str().unwrap()],
    );
    assert!(
        imported.status.success(),
        "{}",
        String::from_utf8_lossy(&imported.stderr)
    );
    let built = tiny::relift_env(
        &project,
        &["--cache-dir", c, "-j", "4", "build"],
        &[("RELIFT_SMS_TRACE", "")],
    );
    assert!(
        built.status.success(),
        "{}",
        String::from_utf8_lossy(&built.stderr)
    );
    let executable = cache.join("projects/vectors/build/host/vectors");
    let input = root.join("pause.txt");
    let dump = root.join("ram.bin");
    for pause in [false, true] {
        let script = if pause { "2 40\n3 00\n" } else { "0 00\n" };
        relift_cache::write_if_changed(&input, script.as_bytes()).unwrap();
        let ran = relift_proc::command(&executable)
            .args(["--headless", "--frames", "6", "--no-save", "--input"])
            .arg(&input)
            .arg("--dump-ram")
            .arg(&dump)
            .env("RELIFT_REPORT_DIR", &root)
            .output()
            .unwrap();
        assert!(
            ran.status.success(),
            "{}",
            String::from_utf8_lossy(&ran.stderr)
        );
        let ram = std::fs::read(&dump).unwrap();
        let word = |at| u16::from_le_bytes([ram[at], ram[at + 1]]);
        assert_eq!(ram[5], 0x5c, "reset vector");
        for slot in 0..8 {
            assert_eq!(
                word(0x10 + slot * 2),
                first_rst_return + slot as u16,
                "RST slot {slot}"
            );
        }
        assert_eq!(word(0x22), irq_return, "IM1 saved PC");
        assert_eq!(word(0x26), 0xdfee, "IM1 stack pointer");
        assert_eq!(ram[2], 0xa6, "returned from IM1");
        if pause {
            let pc = word(0x24);
            assert!(
                [pause_wait, pause_wait + 3, pause_wait + 4].contains(&pc),
                "Pause saved PC {pc:04x}"
            );
            assert_eq!(word(0x28), 0xdfee, "Pause stack pointer");
            assert_eq!(&ram[3..5], &[0x6e, 0x61], "Pause vector and return");
        } else {
            assert_eq!(&ram[3..5], &[0, 0], "Pause is inactive without input");
        }
    }
    std::fs::remove_dir_all(root).unwrap();
}
