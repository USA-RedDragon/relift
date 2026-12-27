//! Scripted link accessories used by an authored, lifted Game Boy cartridge.

mod tiny;

use relift_gb_formats::synth;

#[test]
fn printer_init_answers_over_the_lifted_cartridges_serial_port() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-gb-printer");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let rom_file = root.join("printer.gb");
    let case = root.join("printer.case");
    let cache = root.join("cache").display().to_string();
    let mut rom = synth::rom(&synth::Spec::default());
    rom[..0x100].fill(0xd3);
    rom[0x150..].fill(0xff);
    let mut code = Vec::new();
    let packet = [0x88, 0x33, 1, 0, 0, 0, 1, 0, 0, 0];
    let replies = [0, 0, 0, 0, 0, 0, 0, 0, 0x81, 0];
    for (byte, reply) in packet.into_iter().zip(replies) {
        code.extend([
            0x3e, byte, 0xe0, 1, 0x3e, 0x81, 0xe0, 2, 0xf0, 2, 0xcb, 0x7f, 0x20, 0xfa, 0xf0, 1,
            0xfe, reply, 0x28, 1, 0xd3,
        ]);
    }
    code.extend([
        0x06, 3, 0x0e, 5, 0x16, 8, 0x1e, 13, 0x26, 21, 0x2e, 34, 0x40, 0x18, 0xfe,
    ]);
    rom[0x150..0x150 + code.len()].copy_from_slice(&code);
    synth::fix_checksums(&mut rom);
    relift_cache::write_if_changed(&rom_file, &rom).unwrap();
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
    let run = |spec: &[u8]| {
        relift_cache::write_if_changed(&case, spec).unwrap();
        relift_proc::command(&exe)
            .args([
                "--headless",
                "--no-save",
                "--no-audio",
                "--case",
                case.to_str().unwrap(),
            ])
            .output()
            .unwrap()
    };
    let no_printer = run(b"protocol=mooneye\ncycles=120000\n");
    let status = String::from_utf8_lossy(&no_printer.stdout);
    assert!(
        !no_printer.status.success() && status.contains("relift-gb: fail:"),
        "{status}\n{}",
        String::from_utf8_lossy(&no_printer.stderr)
    );
    let printer = run(b"protocol=mooneye\ncycles=120000\ndevice=printer\n");
    let status = String::from_utf8_lossy(&printer.stdout);
    assert!(
        printer.status.success() && status.contains("relift-gb: pass:"),
        "printer INIT verdict: {status}\n{}",
        String::from_utf8_lossy(&printer.stderr)
    );
}
