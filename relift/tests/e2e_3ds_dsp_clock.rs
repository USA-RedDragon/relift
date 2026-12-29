mod tiny;

use relift_3ds_formats::synth::{X3dsxSpec, romfs_level3, x3dsx};
use sha2::{Digest, Sha256};

const DATA: u32 = 0x0010_1000;

fn component() -> Vec<u8> {
    let mut words = vec![0x0482_u16, 0x0501, 0x7dbe, 0x0512, 0x7dc6, 0x0523, 0x7dc6];
    words.resize(4096, 0);
    words.extend([0x0480, 0x055a, 0x7dc0, 0x57f0]);
    let mut bytes = vec![0; 0x300];
    bytes.extend(words.into_iter().flat_map(u16::to_le_bytes));
    let size = u32::try_from(bytes.len()).unwrap();
    bytes[0x100..0x104].copy_from_slice(b"DSP1");
    bytes[0x104..0x108].copy_from_slice(&size.to_le_bytes());
    bytes[0x108] = 255;
    bytes[0x109] = 255;
    bytes[0x10e] = 1;
    bytes[0x120..0x124].copy_from_slice(&0x300_u32.to_le_bytes());
    bytes[0x128..0x12c].copy_from_slice(&(size - 0x300).to_le_bytes());
    let digest = Sha256::digest(&bytes[0x300..]);
    bytes[0x130..0x150].copy_from_slice(&digest);
    bytes
}

#[derive(Default)]
struct Arm(Vec<u32>);

impl Arm {
    fn imm(&mut self, rd: u32, value: u32) {
        self.0.push(0xe3a0_0000 | rd << 12 | (value & 255));
        for byte in 1..4 {
            let part = (value >> (8 * byte)) & 255;
            if part != 0 {
                self.0
                    .push(0xe380_0000 | rd << 16 | rd << 12 | (16 - 4 * byte) << 8 | part);
            }
        }
    }

    fn request(&mut self, session: u32, args: &[u32]) {
        for (i, &word) in args.iter().enumerate() {
            self.imm(0, word);
            self.0.push(0xe587_0000 | (i as u32 * 4));
        }
        self.0.extend([0xe1a0_0000 | session, 0xef00_0032]);
    }

    fn status_to(&mut self, at: u32) {
        self.request(6, &[0x0002_0040, 0]);
        self.0.extend([0xe597_0008, 0xe280_0030]);
        self.imm(2, DATA + at);
        self.0.push(0xe5c2_0000);
    }

    fn output(&mut self, offset: u32, len: u32) {
        self.imm(0, DATA + offset);
        self.imm(1, len);
        self.0.push(0xef00_003d);
    }
}

fn words(bytes: &[u8]) -> Vec<u32> {
    let (words, tail) = bytes.as_chunks::<4>();
    assert!(tail.is_empty());
    words.iter().copied().map(u32::from_le_bytes).collect()
}

fn title() -> Vec<u8> {
    let dsp = component();
    let n = u32::try_from(dsp.len()).unwrap();
    let mut a = Arm::default();
    a.0.extend([0xee1d_4f70, 0xe284_7080]);
    a.imm(1, DATA);
    a.0.extend([0xef00_002d, 0xe1a0_5001]);
    a.request(
        5,
        &[
            0x0005_0100,
            u32::from_le_bytes(*b"dsp:"),
            u32::from_le_bytes(*b":DSP"),
            8,
            0,
        ],
    );
    a.0.push(0xe597_600c);
    a.request(6, &[0x0011_00c2, n, 255, 255, n << 4 | 10, DATA + 64]);
    a.0.extend([0xe597_0008, 0xe350_0001]);
    let loaded = a.0.len();
    a.0.push(0);
    a.output(8, 7);
    a.request(6, &[0x0002_0040, 0]);
    a.0.extend([0xe597_0008, 0xe280_0030]);
    a.imm(2, DATA + 16);
    a.0.push(0xe5c2_0000);
    a.imm(8, 1_000_000);
    a.0.extend([0xe258_8001, 0x1aff_fffd]);
    a.request(6, &[0x0002_0040, 0]);
    a.0.extend([0xe597_0008, 0xe280_0030]);
    a.imm(2, DATA + 17);
    a.0.push(0xe5c2_0000);
    a.output(16, 3);
    let exit = a.0.len();
    a.0.extend([0xef00_0003, 0xeaff_fffe]);
    a.0[loaded] = 0x1a00_0000 | (exit - loaded - 2) as u32;
    let mut data = vec![0; 64];
    data[..4].copy_from_slice(b"srv:");
    data[8..15].copy_from_slice(b"loaded\n");
    data[16..19].copy_from_slice(b"??\n");
    data.extend_from_slice(&dsp);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: words(&data),
        romfs: Some(romfs_level3(&[("clock.cdc", dsp)])),
        ..Default::default()
    })
}

fn boundary_title() -> Vec<u8> {
    let dsp = component();
    let n = u32::try_from(dsp.len()).unwrap();
    let mut a = Arm::default();
    a.0.extend([0xee1d_4f70, 0xe284_7080]);
    a.imm(1, DATA);
    a.0.extend([0xef00_002d, 0xe1a0_5001]);
    a.request(
        5,
        &[
            0x0005_0100,
            u32::from_le_bytes(*b"dsp:"),
            u32::from_le_bytes(*b":DSP"),
            8,
            0,
        ],
    );
    a.0.push(0xe597_600c);
    let mut calls = Vec::new();
    let mut checks = Vec::new();
    for (i, loops, pad) in [(0, 523_769, true), (1, 523_770, false)] {
        calls.push(a.0.len());
        a.0.push(0);
        a.imm(8, loops);
        a.0.extend([0xe258_8001, 0x1aff_fffd]);
        if pad {
            a.0.push(0xe1a0_0000);
        }
        a.status_to(16 + i);
        a.0.push(0xe359_0001);
        checks.push(a.0.len());
        a.0.push(0);
        a.request(6, &[0x0012_0000]);
    }
    a.imm(8, 1_000_000);
    a.0.extend([0xe258_8001, 0x1aff_fffd]);
    a.status_to(18);
    a.output(16, 4);
    let exit = a.0.len();
    a.0.extend([0xef00_0003, 0xeaff_fffe]);
    let load = a.0.len();
    a.request(6, &[0x0011_00c2, n, 255, 255, n << 4 | 10, DATA + 64]);
    a.0.extend([0xe597_9008, 0xe12f_ff1e]);
    for i in calls {
        a.0[i] = 0xeb00_0000 | (load - i - 2) as u32;
    }
    for i in checks {
        a.0[i] = 0x1a00_0000 | (exit - i - 2) as u32;
    }
    let mut data = vec![0; 64];
    data[..4].copy_from_slice(b"srv:");
    data[16..20].copy_from_slice(b"???\n");
    data.extend_from_slice(&dsp);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: words(&data),
        romfs: Some(romfs_level3(&[("clock.cdc", dsp)])),
        ..Default::default()
    })
}

fn run_clock_title(case: &str, bytes: &[u8]) -> std::process::Output {
    let root = tiny::scratch(case);
    let project = root.join("clock");
    std::fs::create_dir_all(&project).unwrap();
    let image = root.join("clock.3dsx");
    relift_cache::write_if_changed(&image, bytes).unwrap();
    let cache = root.join("cache");
    let image = image.to_str().unwrap();
    let cache_arg = cache.to_str().unwrap();
    for args in [
        vec!["--cache-dir", cache_arg, "import", image],
        vec!["--cache-dir", cache_arg, "-j", "4", "build"],
    ] {
        let out = tiny::relift(&project, &args);
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
    }
    relift_proc::command(
        cache
            .join("projects/clock/build/host")
            .join(format!("clock{}", std::env::consts::EXE_SUFFIX)),
    )
    .args(["--headless", "--debug-out", "-"])
    .env("RELIFT_REPORT_DIR", root.join("reports"))
    .output()
    .unwrap()
}

#[test]
fn an_arm_only_loop_gives_the_dsp_time_to_publish() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let out = run_clock_title("e2e-3ds-dsp-clock", &title());
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(0), "{stderr}");
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(stdout.starts_with("loaded\n"), "{stdout}{stderr}");
    assert_eq!(
        stdout, "loaded\n01\n",
        "DSP mailbox did not become ready after guest work: {stderr}"
    );
}

#[test]
fn nested_load_keeps_the_exact_mailbox_boundary_and_unload_clears_it() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let out = run_clock_title("e2e-3ds-dsp-clock-boundary", &boundary_title());
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(0), "{stderr}");
    assert_eq!(
        String::from_utf8_lossy(&out.stdout),
        "010\n",
        "mailbox at boundary minus one, at the boundary, and after unload: {stderr}"
    );
}
