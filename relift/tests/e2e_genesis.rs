//! A cartridge assembled here uploads a Z80 sound program, turns the
//! backdrop red, copies one save byte to RAM, changes it and polls pad 1.

mod tiny;

use std::fs;
use std::path::Path;

fn cartridge(region: u8) -> Vec<u8> {
    let mut rom = vec![0; 65536];
    rom[..8].copy_from_slice(&[0, 0xff, 0xff, 0xf0, 0, 0, 4, 0]);
    rom[0x100..0x200].fill(b' ');
    rom[0x100..0x110].copy_from_slice(b"SEGA MEGA DRIVE ");
    rom[0x150..0x156].copy_from_slice(b"Signal");
    rom[0x190] = b'J';
    rom[0x1f0] = region;
    for (i, value) in [
        0u32, 0xffff, 0xff0000, 0xffffff, 0x5241f820, 0x200001, 0x2000ff,
    ]
    .into_iter()
    .enumerate()
    {
        let offset = 0x1a0 + i * 4;
        rom[offset..offset + 4].copy_from_slice(&value.to_be_bytes());
    }
    let code: &[u16] = &[
        0x33fc, 0x0100, 0x00a1, 0x1100, 0x33fc, 0x0100, 0x00a1, 0x1200, 0x41f9, 0, 0x5000, 0x43f9,
        0x00a0, 0, 0x303c, 5, 0x12d8, 0x51c8, 0xfffc, 0x33fc, 0, 0x00a1, 0x1200, 0x33fc, 0x0100,
        0x00a1, 0x1200, 0x33fc, 0, 0x00a1, 0x1100, 0x33fc, 0x8144, 0x00c0, 4, 0x33fc, 0xc000,
        0x00c0, 4, 0x33fc, 0, 0x00c0, 4, 0x33fc, 14, 0x00c0, 0, 0x13f9, 0x0020, 1, 0x00ff, 1,
        0x13fc, 0x005a, 0x0020, 1, 0x13f9, 0x00a1, 3, 0x00ff, 0, 0x60f4,
    ];
    for (chunk, word) in rom[0x400..].as_chunks_mut::<2>().0.iter_mut().zip(code) {
        chunk.copy_from_slice(&word.to_be_bytes());
    }
    rom[0x5000..0x5006].copy_from_slice(&[0x3e, 0x90, 0x32, 0x11, 0x7f, 0x76]);
    checksum(&mut rom);
    rom
}

fn checksum(rom: &mut [u8]) {
    let sum = rom[0x200..]
        .as_chunks::<2>()
        .0
        .iter()
        .fold(0u16, |a, &b| a.wrapping_add(u16::from_be_bytes(b)));
    rom[0x18e..0x190].copy_from_slice(&sum.to_be_bytes());
}

fn success(out: &std::process::Output) {
    assert!(
        out.status.success(),
        "{}\n{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
}

fn run(root: &Path, frames: &str, buttons: &str) -> Vec<i16> {
    let out = relift_proc::command(root.join("cache/projects/sample/build/host/sample"))
        .current_dir(root)
        .args([
            "--headless",
            "--frames",
            frames,
            "--dump-frame",
            "screen.ppm",
            "--dump-ram",
            "ram.bin",
            "--dump-audio",
            "mix.raw",
            "--save",
            "cart.sav",
        ])
        .env("RELIFT_INPUT_SCRIPT", buttons)
        .env("RELIFT_REPORT_DIR", root)
        .output()
        .unwrap();
    success(&out);
    let picture = fs::read(root.join("screen.ppm")).unwrap();
    let pixels = picture.strip_prefix(b"P6\n320 224\n255\n").unwrap();
    assert_eq!(pixels.len(), 320 * 224 * 3);
    assert!(pixels.as_chunks::<3>().0.iter().all(|&p| p == [255, 0, 0]));
    let bytes = fs::read(root.join("mix.raw")).unwrap();
    assert_eq!(bytes.len() % 4, 0);
    bytes
        .as_chunks::<4>()
        .0
        .iter()
        .map(|frame| {
            assert_eq!(frame[..2], frame[2..]);
            i16::from_ne_bytes([frame[0], frame[1]])
        })
        .collect()
}

/// Tone 0 starts with a zero divider: the output flips every 240 clocks.
/// A full-scale channel contributes 8192 * 0.625 / 4. The YM's idle level
/// is 768; the integer DC blocker runs once per 48 kHz stereo frame.
fn audio(samples: &[i16], hz: u64) {
    let mut last = 0;
    let mut y = 0;
    for (i, &sample) in samples.iter().enumerate() {
        let i = i as u64;
        let a = i * hz / 48_000 / 240;
        let b = (i + 1) * hz / 48_000 / 240;
        let high = (a + 1..=b).filter(|n| n % 2 == 1 && *n > 9).count() as i32;
        let x = 768 + 1280 * high / (b - a) as i32;
        y = x - last + y * 32604 / 32768;
        last = x;
        assert_eq!(
            i32::from(sample),
            y,
            "audio frame {i}: {:?}",
            &samples[..16]
        );
    }
}

#[test]
fn both_cpus_drive_picture_sound_pad_and_save_at_both_rates() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    for (region, hz, lines) in [(b'U', 53_693_175u64, 262), (b'E', 53_203_424, 313)] {
        let root = tiny::scratch("genesis");
        let project = root.join("sample");
        fs::create_dir_all(&project).unwrap();
        let image = root.join("signal.md");
        relift_cache::write_if_changed(&image, &cartridge(region)).unwrap();
        let cache = root.join("cache").display().to_string();
        success(&tiny::relift(
            &project,
            &["--cache-dir", &cache, "import", image.to_str().unwrap()],
        ));
        assert!(
            fs::read_to_string(project.join("relift.toml"))
                .unwrap()
                .contains("guest = \"genesis\"")
        );
        success(&tiny::relift(
            &project,
            &["--cache-dir", &cache, "-j", "4", "build"],
        ));
        let short = run(&root, "4", "");
        let ram = fs::read(root.join("ram.bin")).unwrap();
        assert_eq!((ram[0] & 16, ram[1]), (16, 255));
        let mut save = vec![255; 128];
        save[0] = 0x5a;
        assert_eq!(fs::read(root.join("cart.sav")).unwrap(), save);
        let long = run(&root, "8", "1+10:p1.b");
        let ram = fs::read(root.join("ram.bin")).unwrap();
        assert_eq!((ram[0] & 16, ram[1]), (0, 0x5a));
        let expected = 4 * lines * 3420 * 48_000 / hz;
        assert!((expected..=expected + 1).contains(&((long.len() - short.len()) as u64)));
        assert!(long.starts_with(&short));
        audio(&long, hz);
        fs::remove_dir_all(root).unwrap();
    }
}

#[test]
fn address_error_stops_odd_transfers_before_the_ram_access() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    for opcode in [0x3010u16, 0x2010, 0x3080, 0x2080] {
        let root = tiny::scratch("genesis-fault");
        let project = root.join("sample");
        fs::create_dir_all(&project).unwrap();
        let image = root.join("fault.md");
        let mut rom = cartridge(b'U');
        rom[12..16].copy_from_slice(&0x600u32.to_be_bytes());
        let start = [
            0x33fc, 0x8144, 0x00c0, 4, 0x33fc, 0x0140, 0x00c0, 0x001c, 0x41f9, 0x00ff, 0x0041,
            0x23fc, 0x1122, 0x3344, 0x00ff, 0x0040, 0x70ff, opcode, 0x13fc, 0x00ee, 0x00ff, 0x0001,
            0x60fe,
        ];
        let handler = [0x13fc, 0x005a, 0x00ff, 0x0001, 0x60fe];
        for (at, words) in [(0x400, &start[..]), (0x600, &handler[..])] {
            for (chunk, word) in rom[at..].as_chunks_mut::<2>().0.iter_mut().zip(words) {
                chunk.copy_from_slice(&word.to_be_bytes());
            }
        }
        checksum(&mut rom);
        relift_cache::write_if_changed(&image, &rom).unwrap();
        let cache = root.join("cache").display().to_string();
        success(&tiny::relift(
            &project,
            &["--cache-dir", &cache, "import", image.to_str().unwrap()],
        ));
        success(&tiny::relift(
            &project,
            &["--cache-dir", &cache, "-j", "4", "build"],
        ));
        let out = relift_proc::command(root.join("cache/projects/sample/build/host/sample"))
            .current_dir(&root)
            .args([
                "--headless",
                "--frames",
                "3",
                "--dump-ram",
                "ram.bin",
                "--dump-frame",
                "screen.ppm",
            ])
            .env("RELIFT_REPORT_DIR", &root)
            .output()
            .unwrap();
        success(&out);
        let ram = fs::read(root.join("ram.bin")).unwrap();
        assert_eq!(ram[1], 0x5a, "{opcode:04x}");
        assert_eq!(&ram[0x40..0x44], &[0x11, 0x22, 0x33, 0x44]);
        assert_eq!(&ram[0xffe4..0xffe8], &0xff0041u32.to_be_bytes());
        let frame = fs::read(root.join("screen.ppm")).unwrap();
        assert!(frame.starts_with(b"P6\n348 225\n255\n"));
        fs::remove_dir_all(root).unwrap();
    }
}
