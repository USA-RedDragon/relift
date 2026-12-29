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

#[derive(Clone, Copy, PartialEq, Eq)]
enum PipeCase {
    Boundary,
    TimedWrite,
    DemandWrite,
    DebugFull,
}

fn pipe_component(case: PipeCase) -> Vec<u8> {
    let mut code = vec![
        0x0400, 0x0570, 0x7d3e, 0x0508, 0x7d3f, 0x0506, 0x7d42, 0x055a, 0x7d70,
    ];
    if case != PipeCase::Boundary {
        code.extend([0x0578, 0x7d4d, 0x0508, 0x7d4e, 0x0509, 0x7d51]);
    }
    if case == PipeCase::DebugFull {
        code.extend([0x057c, 0x7d20, 0x0501, 0x7d21, 0x0544, 0x7d7c]);
    }
    code.extend([0x0480, 0x0501, 0x7dc0, 0x7dc4, 0x7dc8, 0x0520, 0x7dc8]);
    if case != PipeCase::Boundary {
        code.extend([0x6dca, 0x7dc8, 0x0580, 0x7dcc]);
        code.resize(code.len() + 64, 0);
        if case == PipeCase::DebugFull {
            code.extend([0x0400, 0x5e1f, 0x8000, 0x7d23, 0x0480]);
        }
        code.extend([0x0500, 0x7dc8, 0x0580, 0x7dcc]);
        code.resize(code.len() + 64, 0);
        if case == PipeCase::DebugFull {
            code.push(0x0400);
            let spin = u16::try_from(code.len()).unwrap();
            code.extend([0xff22, 0x4183, spin]);
        }
        code.extend([
            0x0400, 0x6d78, 0x7d70, 0x0502, 0x7d41, 0x0480, 0x0506, 0x7dc8, 0x0580, 0x7dcc,
        ]);
    } else {
        let startup = code.len();
        code.extend([0x0506, 0x7dc8, 0x0400, 0x0502]);
        code.resize(startup + 4092 - 4, 0);
        code.extend([0x7d41, 0x0480, 0x0580, 0x7dcc]);
        code.resize(code.len() + 128, 0);
    }
    if case != PipeCase::Boundary {
        let wait_for_read = u16::try_from(code.len()).unwrap();
        code.extend([0xfdd6, 0x4182, wait_for_read]);
    }
    code.extend([0x6dca, 0x57f0]);
    let mut bytes = vec![0; 0x300];
    bytes.extend(code.into_iter().flat_map(u16::to_le_bytes));
    let size = u32::try_from(bytes.len()).unwrap();
    bytes[0x100..0x104].copy_from_slice(b"DSP1");
    bytes[0x104..0x108].copy_from_slice(&size.to_le_bytes());
    bytes[0x108] = 255;
    bytes[0x109] = 255;
    bytes[0x10e] = 1;
    bytes[0x10f] = 1;
    bytes[0x120..0x124].copy_from_slice(&0x300_u32.to_le_bytes());
    bytes[0x128..0x12c].copy_from_slice(&(size - 0x300).to_le_bytes());
    let digest = Sha256::digest(&bytes[0x300..]);
    bytes[0x130..0x150].copy_from_slice(&digest);
    bytes
}

fn pipe_irq(a: &mut Arm, channel: u32, event_reg: u32) {
    for (i, val) in [0x0015_0082, 2, channel, 0].into_iter().enumerate() {
        a.imm(0, val);
        a.0.push(0xe587_0000 | (i as u32 * 4));
    }
    a.0.extend([0xe587_0010 | event_reg << 12, 0xe1a0_0006, 0xef00_0032]);
}

fn record_wait(a: &mut Arm, at: u32) {
    a.imm(1, u32::from(b'X'));
    a.0.extend([0xe350_0000, 0x03a0_1031]);
    a.imm(9, 0x0940_1bfe);
    a.0.extend([0xe150_0009, 0x03a0_1030]);
    a.imm(2, DATA + at);
    a.0.push(0xe5c2_1000);
}

fn record_reply(a: &mut Arm, at: u32) {
    a.0.extend([0xe597_0008, 0xe280_0030]);
    a.imm(2, DATA + at);
    a.0.push(0xe5c2_0000);
}

fn pipe_read(a: &mut Arm, n: u32) {
    a.imm(0, n << 14 | 2);
    a.0.push(0xe587_0100);
    a.imm(0, DATA + 32);
    a.0.push(0xe587_0104);
    a.request(6, &[0x0010_00c0, 3, 0, n]);
}

fn pipe_title() -> Vec<u8> {
    let dsp = pipe_component(PipeCase::Boundary);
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
    for reg in [10, 11] {
        a.imm(1, 1);
        a.0.extend([0xef00_0017, 0xe1a0_0001 | reg << 12]);
    }
    let mut checks = Vec::new();
    for (i, boundary) in [(0, 1_047_551), (1, 1_047_552)] {
        a.request(6, &[0x0011_00c2, n, 255, 255, n << 4 | 10, DATA + 64]);
        let after_load = a.0.len();
        a.0.extend([0xe597_0008, 0xe350_0001]);
        checks.push(a.0.len());
        a.0.push(0);
        for (channel, handle) in [(3, 10), (4, 11)] {
            pipe_irq(&mut a, channel, handle);
            a.0.extend([0xe597_0004, 0xe350_0000]);
            checks.push(a.0.len());
            a.0.push(0);
        }
        a.output(8, 7);
        let iterations = 523_700;
        a.imm(8, iterations);
        a.0.extend([0xe258_8001, 0x1aff_fffd]);
        a.0.extend([0xe1a0_000a, 0xe3a0_2000, 0xe3a0_3000]);
        let count = a.0.len() - after_load + 2 * (iterations as usize - 1) + 1;
        a.0.extend(std::iter::repeat_n(0xe1a0_0000, boundary - count));
        a.0.push(0xef00_0024);
        record_wait(&mut a, 16 + i);
        if i == 0 {
            a.request(6, &[0x0012_0000]);
        }
    }
    a.0.extend([0xe1a0_000b, 0xe3a0_2000, 0xe3a0_3000, 0xef00_0024]);
    record_wait(&mut a, 18);
    a.request(6, &[0x000f_0080, 3, 0]);
    record_reply(&mut a, 19);
    pipe_read(&mut a, 3);
    record_reply(&mut a, 20);
    a.imm(2, DATA);
    a.0.extend([0xe5d2_0020, 0xe5c2_0015]);
    pipe_read(&mut a, 2);
    record_reply(&mut a, 22);
    a.imm(2, DATA);
    a.0.extend([0xe5d2_0020, 0xe5c2_0017]);
    a.request(6, &[0x000f_0080, 3, 0]);
    record_reply(&mut a, 24);
    a.request(6, &[0x0012_0000]);
    a.output(16, 10);
    let exit = a.0.len();
    a.0.extend([0xef00_0003, 0xeaff_fffe]);
    for check in checks {
        a.0[check] = 0x1a00_0000 | (exit - check - 2) as u32;
    }
    let mut data = vec![0; 64];
    data[..4].copy_from_slice(b"srv:");
    data[8..15].copy_from_slice(b"loaded\n");
    data[16..26].copy_from_slice(b"?????????\n");
    data[32..35].copy_from_slice(b"|~!");
    data.extend_from_slice(&dsp);
    data.resize(data.len().next_multiple_of(4), 0);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: words(&data),
        romfs: Some(romfs_level3(&[("pipe.cdc", dsp)])),
        ..Default::default()
    })
}

fn pipe_write_title(case: PipeCase) -> Vec<u8> {
    let dsp = pipe_component(case);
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
    for reg in [10, 11, 12] {
        a.imm(1, 0);
        a.0.extend([0xef00_0017, 0xe1a0_0001 | reg << 12]);
    }
    let mut checks = Vec::new();
    a.request(6, &[0x0011_00c2, n, 255, 255, n << 4 | 10, DATA + 64]);
    a.0.extend([0xe597_0008, 0xe350_0001]);
    checks.push(a.0.len());
    a.0.push(0);
    for (channel, handle) in [(0, 10), (4, 11), (3, 12)] {
        pipe_irq(&mut a, channel, handle);
        a.0.extend([0xe597_0004, 0xe350_0000]);
        checks.push(a.0.len());
        a.0.push(0);
    }
    a.request(6, &[0x000d_0082, 4, 2, 2 << 14 | 0x402, DATA + 40]);
    a.0.extend([0xe597_0004, 0xe350_0000]);
    checks.push(a.0.len());
    a.0.push(0);
    a.output(8, 8);
    if case != PipeCase::DemandWrite {
        a.imm(8, 40_000);
        a.0.extend([0xe258_8001, 0x1aff_fffd]);
    }
    a.request(6, &[0x000f_0080, 3, 0]);
    record_reply(&mut a, 16);
    if case == PipeCase::DebugFull {
        a.request(6, &[0x000f_0080, 0, 0]);
        record_reply(&mut a, 17);
        a.output(16, 2);
        a.request(6, &[0x0007_0040, 0]);
    }
    a.0.extend([0xe597_0008, 0xe350_0000]);
    let auto = a.0.len();
    a.0.push(0);
    for i in 0..3 {
        a.request(6, &[0x0007_0040, 0]);
        a.0.extend([0xe597_0004, 0xe350_0000]);
        checks.push(a.0.len());
        a.0.push(0);
        if case == PipeCase::DemandWrite {
            a.request(6, &[0x000f_0080, 3, 0]);
            record_reply(&mut a, 26 + i);
        }
    }
    a.0[auto] = 0x1a00_0000 | (a.0.len() - auto - 2) as u32;
    for (i, handle) in [10, 11, 12, 12].into_iter().enumerate() {
        a.imm(2, if i < 2 { 1_000_000 } else { 0 });
        a.0.extend([0xe1a0_0000 | handle, 0xe3a0_3000, 0xef00_0024]);
        record_wait(&mut a, 17 + i as u32);
    }
    pipe_read(&mut a, 2);
    record_reply(&mut a, 21);
    a.imm(2, DATA);
    a.0.extend([0xe5d2_0020, 0xe5c2_0016, 0xe5d2_0021, 0xe5c2_0017]);
    a.output(16, 9);
    if case == PipeCase::DemandWrite {
        a.output(26, 3);
    }
    let exit = a.0.len();
    a.0.extend([0xef00_0003, 0xeaff_fffe]);
    for check in checks {
        a.0[check] = 0x1a00_0000 | (exit - check - 2) as u32;
    }
    let mut data = vec![0; 64];
    data[..4].copy_from_slice(b"srv:");
    data[8..16].copy_from_slice(b"written\n");
    data[24] = b'\n';
    data[32..34].copy_from_slice(b"??");
    data[40..42].copy_from_slice(b"QR");
    data.extend_from_slice(&dsp);
    data.resize(data.len().next_multiple_of(4), 0);
    x3dsx(&X3dsxSpec {
        code: a.0,
        data: words(&data),
        romfs: Some(romfs_level3(&[("pipe-write.cdc", dsp)])),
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

#[test]
fn pipe_notifies_only_its_channel_at_the_guest_work_boundary() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let out = run_clock_title("e2e-3ds-dsp-pipe-clock", &pipe_title());
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(0), "{stderr}");
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(stdout.starts_with("loaded\nloaded\n"), "{stdout}{stderr}");
    assert_eq!(
        stdout, "loaded\nloaded\n01020|2Z0\n",
        "matching event before/at boundary, other event, readable size, short read, sentinel, full read, payload, remaining: {stderr}"
    );
}

#[test]
fn pipe_ack_and_debug_do_not_interrupt_or_stop_the_data_pipe() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let bytes = pipe_write_title(PipeCase::TimedWrite);
    use std::fmt::Write as _;

    let mut digest = String::new();
    for byte in Sha256::digest(&bytes) {
        write!(digest, "{byte:02x}").unwrap();
    }
    println!("pipe-write-title sha256={digest}");
    let out = run_clock_title("e2e-3ds-dsp-pipe-write", &bytes);
    let stderr = String::from_utf8_lossy(&out.stderr);
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(stdout.starts_with("written\n"), "{stdout}{stderr}");
    assert_eq!(out.status.code(), Some(0), "{stdout}{stderr}");
    let expected = if std::env::var_os("RELIFT_3DS_PIPE_MAIN_CONTROL").is_some() {
        "written\n011102QR\n"
    } else {
        "written\n200102QR\n"
    };
    assert_eq!(
        stdout, expected,
        "bounded debug/odd waits, one data event and echoed write (Azahar LLE 9da999015940673ff7f7148f5181c907c863589c:648–663 for routing only): {stderr}"
    );
    print!("{stdout}");
}

#[test]
fn demand_slice_yields_at_the_odd_ack_and_at_debug_before_data() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let out = run_clock_title(
        "e2e-3ds-dsp-pipe-demand",
        &pipe_write_title(PipeCase::DemandWrite),
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert_eq!(out.status.code(), Some(0), "{stdout}{stderr}");
    assert_eq!(stdout, "written\n000102QR\n002", "{stderr}");
}

#[test]
fn full_debug_ring_stalls_the_producer_but_demand_is_bounded() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let out = run_clock_title(
        "e2e-3ds-dsp-pipe-debug-full",
        &pipe_write_title(PipeCase::DebugFull),
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert_eq!(stdout, "written\n01", "{stderr}");
    assert_ne!(out.status.code(), Some(0), "{stderr}");
    assert!(
        stderr.contains("DSP1 instruction budget before pipe notification"),
        "{stderr}"
    );
}
