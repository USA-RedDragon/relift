mod tiny;

use std::path::Path;

const FRAMES: usize = 40;

const CODE: &[(usize, &[u8])] = &[
    (
        0x0000,
        &[
            0xF3, 0xED, 0x56, 0x31, 0xF0, 0xDF, 0x3E, 0x60, 0xD3, 0xBF, 0x3E, 0x81, 0xD3, 0xBF,
            0x3E, 0x04, 0xD3, 0xBF, 0x3E, 0x80, 0xD3, 0xBF, 0x3E, 0x00, 0xD3, 0xBF, 0x3E, 0x87,
            0xD3, 0xBF, 0xFB, 0x76, 0x18, 0xFD,
        ],
    ),
    (
        0x0038,
        &[
            0xF5, 0xDB, 0xBF, 0x3A, 0x00, 0xC0, 0x3C, 0x32, 0x00, 0xC0, 0xDB, 0xDC, 0x32, 0x01,
            0xC0, 0x3E, 0x00, 0xD3, 0xBF, 0x3E, 0xC0, 0xD3, 0xBF, 0x3A, 0x00, 0xC0, 0x21, 0x01,
            0xC0, 0xAE, 0xE6, 0x3F, 0xD3, 0xBE, 0x3E, 0x8E, 0xD3, 0x7F, 0x3E, 0x07, 0xD3, 0x7F,
            0x3E, 0x90, 0xD3, 0x7F, 0xF1, 0xFB, 0xED, 0x4D,
        ],
    ),
];

fn rom() -> Vec<u8> {
    let mut rom = vec![0u8; 0x8000];
    for (at, bytes) in CODE {
        rom[*at..*at + bytes.len()].copy_from_slice(bytes);
    }
    rom[0x7FF0..0x7FF8].copy_from_slice(b"TMR SEGA");
    rom[0x7FFF] = 0x4C;
    rom
}

fn crc(bytes: &[u8]) -> u32 {
    let mut c = flate2::Crc::new();
    c.update(bytes);
    c.sum()
}

fn fnv(samples: &[i16]) -> u64 {
    let mut h = 0xcbf2_9ce4_8422_2325u64;
    for s in samples {
        for b in s.to_le_bytes() {
            h = (h ^ u64::from(b)).wrapping_mul(0x0100_0000_01b3);
        }
    }
    h
}

fn png_rgb(path: &Path) -> (u32, u32, Vec<u8>) {
    let decoder = png::Decoder::new(std::io::BufReader::new(
        std::fs::File::open(path).expect("the frame PNG"),
    ));
    let mut reader = decoder.read_info().expect("a PNG");
    let mut buf = vec![0; reader.output_buffer_size().expect("a PNG size")];
    let info = reader.next_frame(&mut buf).expect("a PNG frame");
    buf.truncate(info.buffer_size());
    (info.width, info.height, buf)
}

struct Packets {
    frames: Vec<(u32, u32, Vec<u8>)>,
    samples: Vec<i16>,
}

fn packets(data: &[u8]) -> Packets {
    let mut p = Packets {
        frames: Vec::new(),
        samples: Vec::new(),
    };
    let mut at = 0;
    while at < data.len() {
        let n = u32::from_le_bytes(data[at + 4..at + 8].try_into().unwrap()) as usize;
        let body = &data[at + 8..at + 8 + n];
        match data[at] {
            b'V' => {
                let w = u32::from(u16::from_le_bytes([body[0], body[1]]));
                let h = u32::from(u16::from_le_bytes([body[2], body[3]]));
                p.frames.push((w, h, body[4..].to_vec()));
            }
            b'A' => {
                assert_eq!(
                    u32::from_le_bytes(body[0..4].try_into().unwrap()),
                    44100,
                    "the sound's rate"
                );
                assert_eq!(u16::from_le_bytes([body[4], body[5]]), 2, "stereo");
                p.samples.extend(
                    body[8..]
                        .as_chunks::<2>()
                        .0
                        .iter()
                        .map(|s| i16::from_le_bytes(*s)),
                );
            }
            other => panic!("unexpected packet {other}"),
        }
        at += 8 + n;
    }
    p
}

fn run_wasi(wasm: &Path, channel: &Path, settings: &[&str], key: Option<u8>) -> Packets {
    std::fs::create_dir_all(channel).unwrap();
    let mut keys = Vec::new();
    if let Some(usage) = key {
        keys.extend([
            b'E', 0, 0, 0, 16, 0, 0, 0, 11, 0, 0, 0, usage, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0,
        ]);
    }
    keys.extend(b"K\0\0\0\x04\0\0\0\0\0\0\0".repeat(FRAMES));
    relift_cache::write_if_changed(&channel.join("in"), &keys).unwrap();
    relift_cache::write_if_changed(&channel.join("out"), b"").unwrap();
    let run = relift_proc::command("wasmtime")
        .arg("--dir")
        .arg(format!("{}::/relift", channel.display()))
        .arg(wasm)
        .args(settings)
        .stdin(std::process::Stdio::null())
        .output()
        .expect("wasmtime runs");
    assert!(
        run.status.success(),
        "{}",
        String::from_utf8_lossy(&run.stderr)
    );
    let got = packets(&std::fs::read(channel.join("out")).unwrap());
    assert_eq!(got.frames.len(), FRAMES);
    got
}

#[test]
fn the_wasi_build_sends_native_frames_and_sound_and_runs_bundled_mods() {
    let tools = ["clang", "zig", "wasmtime"];
    if let Some(missing) = tools.iter().find(|t| relift_build::find_tool(t).is_none()) {
        relift_build::skip_test(&format!("{missing} is not on PATH"));
        return;
    }
    let root = tiny::scratch("e2e-sms-wasi");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("tone.sms");
    relift_cache::write_if_changed(&image, &rom()).expect("the ROM is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    relift_cache::write_if_changed(
        &project.join("tint.c"),
        b"#include <relift/mod.h>\nRL_HOOK(rom, 0x58, RL_REG(a, uint8_t, a)) { a ^= 0x30; }\n",
    )
    .unwrap();
    let manifest = project.join("relift.toml");
    let mut text = std::fs::read_to_string(&manifest).unwrap();
    text.push_str("\n[[mods.bundled]]\nname = \"tint\"\nsource = \"tint.c\"\n");
    relift_cache::write_if_changed(&manifest, text.as_bytes()).unwrap();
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
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    let wasm = project.join("program.wasm");
    assert!(wasm.is_file(), "{stderr}");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let shots = root.join("shots");
    std::fs::create_dir_all(&shots).unwrap();
    let native = root.join("cache/projects/sample/build/host/sample");
    let run = relift_proc::command(&native)
        .args(["--headless", "--frames", &FRAMES.to_string(), "--no-save"])
        .arg("--png-dir")
        .arg(&shots)
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .expect("the native program runs");
    let stdout = String::from_utf8_lossy(&run.stdout);
    assert!(
        run.status.success(),
        "{stdout}\n{}",
        String::from_utf8_lossy(&run.stderr)
    );
    let native_hash = stdout
        .lines()
        .find(|l| l.starts_with("audio frames "))
        .and_then(|l| l.split_whitespace().nth(6))
        .expect("the sound line")
        .to_string();
    let got = run_wasi(&wasm, &root.join("channel"), &[], None);
    let mut crcs = Vec::new();
    for (i, (w, h, rgb)) in got.frames.iter().enumerate() {
        let (nw, nh, expected) = png_rgb(&shots.join(format!("frame{:06}.png", i + 1)));
        assert_eq!((*w, *h), (nw, nh), "frame {} size", i + 1);
        assert_eq!(crc(rgb), crc(&expected), "frame {} CRC", i + 1);
        crcs.push(crc(rgb));
    }
    assert!(
        crcs.iter()
            .copied()
            .collect::<std::collections::BTreeSet<_>>()
            .len()
            > 1,
        "the synthetic cartridge changes color"
    );
    println!("frame CRCs, wasi and native equal: {crcs:08x?}");
    assert!(got.samples.iter().any(|s| s.unsigned_abs() > 1000));
    assert_eq!(
        format!("{:016x}", fnv(&got.samples)),
        native_hash,
        "the sound"
    );
    let pressed = run_wasi(&wasm, &root.join("pressed"), &[], Some(29));
    let rebind = ["--relift-set", "bind.p1.1=key:f"];
    let released = run_wasi(&wasm, &root.join("released"), &rebind, Some(29));
    let rebound = run_wasi(&wasm, &root.join("rebound"), &rebind, Some(9));
    let colors = |p: &Packets| {
        p.frames
            .iter()
            .map(|(_, _, rgb)| crc(rgb))
            .collect::<Vec<_>>()
    };
    assert_ne!(crcs, colors(&pressed));
    assert_eq!(crcs, colors(&released));
    assert_eq!(colors(&pressed), colors(&rebound));
    let tinted = run_wasi(
        &wasm,
        &root.join("tinted"),
        &["--relift-set", "mod.tint=true"],
        None,
    );
    let tint_crcs = tinted
        .frames
        .iter()
        .map(|(_, _, rgb)| crc(rgb))
        .collect::<Vec<_>>();
    assert_ne!(
        crcs[1..],
        tint_crcs[1..],
        "the bundled hook changes the frame stream"
    );
    assert!(
        tint_crcs
            .iter()
            .copied()
            .collect::<std::collections::BTreeSet<_>>()
            .len()
            > 1
    );
    assert_eq!(got.samples, tinted.samples);
    println!("enabled tint CRCs: {tint_crcs:08x?}");
    let _ = std::fs::remove_dir_all(&root);
}
