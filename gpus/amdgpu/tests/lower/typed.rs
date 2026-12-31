use super::common::*;
use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_MEMORY_BASE, ABI_WORDS, Lower, Options, fault};
use relift_gpu_amdgpu::{Decode, Isa};

const BASE: u32 = 0x1000;
const INPUT: usize = 1024;
const POLICY: u32 = 3 << 28 | 22 << 12 | 0x977;
const OFFEN: u32 = 1 << 12;
const ARGS: u32 = 0x8000_0401;
const OLD: [u32; 4] = [11, 12, 13, 14];

fn options_for(waves: u32) -> Options {
    let mut o = Options::compute_wave(8, [64 * waves, 1, 1], 0, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o
}

fn load(format: u32, width: u32) -> u32 {
    0xe800_0000 | format << 19 | (width - 1) << 16 | OFFEN | 4
}

fn program(ins: [u32; 2]) -> Vec<u32> {
    prog(&[
        vop2(26, 1, int(4), 0),
        vop1(1, 4, int(11)),
        vop1(1, 5, int(12)),
        vop1(1, 6, int(13)),
        vop1(1, 7, int(14)),
        sop1(4, EXEC_LO, 6),
        ins.to_vec(),
        sopp(12, 0),
        sop1(4, EXEC_LO, int(-1)),
        global(30, 0, 1, 4, 4, 0),
    ])
}

fn shader(ins: [u32; 2], o: &Options) -> Vec<u32> {
    let code = Isa::Ps5.decode_all(&program(ins)).unwrap();
    let module = Isa::Ps5
        .lower(&code, o)
        .unwrap_or_else(|e| panic!("Wave64 MTBUF: {e}"));
    spirv_val(&module);
    module
}

fn input(lanes: usize, bytes: u32, data: [u32; 4]) -> Invocation {
    let mut abi = [0; ABI_WORDS as usize];
    let extent = 4 + (lanes as u32 - 1) * 16 + bytes - 1;
    abi[..8].copy_from_slice(&[BASE + INPUT as u32 * 4, 0, extent, POLICY, BASE, 0, !2, !32]);
    abi[ABI_MEMORY_BASE as usize] = BASE;
    let mut mem = vec![0xdead_beef; INPUT + 1 + lanes * 4];
    for slot in mem[INPUT + 1..].as_chunks_mut::<4>().0.iter_mut() {
        slot.copy_from_slice(&data);
    }
    Invocation {
        abi,
        mem,
        inputs: vec![],
        outputs: vec![],
    }
}

fn fixture(name: &str, module: &[u32], inv: &Invocation, expected: &[u32]) {
    if let Some(dir) = std::env::var_os("RELIFT_MTBUF_DIR") {
        for (ext, words) in [
            ("spv", module),
            ("abi", &inv.abi[..]),
            ("mem", &inv.mem),
            ("expected", expected),
        ] {
            let path = std::path::Path::new(&dir).join(format!("{name}.{ext}"));
            let bytes: Vec<u8> = words.iter().flat_map(|v| v.to_le_bytes()).collect();
            relift_cache::write_if_changed(&path, &bytes).unwrap();
        }
    }
}

fn check(format: u32, width: u32, bytes: u32, raw: [u32; 4], values: [u32; 4]) {
    for waves in [1, 2] {
        let lanes = waves as usize * 64;
        let o = options_for(waves);
        let module = shader([load(format, width), ARGS], &o);
        let inv = input(lanes, bytes, raw);
        let mut expected = inv.mem.clone();
        for (lane, slot) in expected[..4 * lanes]
            .as_chunks_mut::<4>()
            .0
            .iter_mut()
            .enumerate()
        {
            slot.copy_from_slice(&OLD);
            if !matches!(lane % 64, 1 | 37) {
                let want = if lane + 1 == lanes { [0; 4] } else { values };
                slot[..width as usize].copy_from_slice(&want[..width as usize]);
            }
        }
        let name = format!("f{format}-x{width}-w{waves}-{:08x}", raw[0]);
        verify(&name, &module, &o, inv, expected, waves);
    }
}

#[test]
fn typed_widths() {
    for width in 1..=4 {
        check(60, width, 4, [0x4433_2211, 0, 0, 0], [17, 34, 51, 68]);
    }
}

#[test]
fn typed_formats() {
    let ratio = |x: f32, y: f32| (x / y).to_bits();
    let neg = (-1.0f32).to_bits();
    let one = 1.0f32.to_bits();
    let byte = [0x8001_7ffe, 0, 0, 0];
    let half = [0x8000_4001, 0xfffe_7fff, 0, 0];
    for (start, n) in [(1, 1), (14, 2), (56, 4)] {
        for (delta, mut value) in [
            (
                0,
                [
                    ratio(254., 255.),
                    ratio(127., 255.),
                    ratio(1., 255.),
                    ratio(128., 255.),
                ],
            ),
            (1, [ratio(-2., 127.), one, ratio(1., 127.), neg]),
            (4, [254, 127, 1, 128]),
            (5, [!1, 127, 1, !127]),
        ] {
            value[n..].fill(0);
            check(start + delta, 4, n as u32, byte, value);
        }
    }
    for (start, n) in [(7, 1), (23, 2), (65, 4)] {
        for (delta, mut value) in [
            (
                0,
                [
                    ratio(16385., 65535.),
                    ratio(32768., 65535.),
                    ratio(32767., 65535.),
                    ratio(65534., 65535.),
                ],
            ),
            (1, [ratio(16385., 32767.), neg, one, ratio(-2., 32767.)]),
            (4, [16385, 32768, 32767, 65534]),
            (5, [16385, !32767, 32767, !1]),
        ] {
            value[n..].fill(0);
            check(start + delta, 4, 2 * n as u32, half, value);
        }
    }
    let data = [0x8000_0000, 0x3f80_0000, 0x7fc0_0001, 0x0123_4567];
    for (start, n) in [(20, 1), (62, 2), (72, 3), (75, 4)] {
        let mut value = data;
        value[n..].fill(0);
        for format in start..start + 3 {
            check(format, 4, 4 * n as u32, data, value);
        }
    }
    for (start, raw) in [
        (44, 2 | 1023 << 2 | 512 << 12 | 177 << 22),
        (50, 1023 | 512 << 10 | 177 << 20 | 2 << 30),
    ] {
        for (delta, mut value) in [
            (
                0,
                [ratio(2., 3.), one, ratio(512., 1023.), ratio(177., 1023.)],
            ),
            (1, [neg, ratio(-1., 511.), neg, ratio(177., 511.)]),
            (4, [2, 1023, 512, 177]),
            (5, [!1, u32::MAX, !511, 177]),
        ] {
            if start == 50 {
                value.rotate_left(1);
            }
            check(start + delta, 4, 4, [raw, 0, 0, 0], value);
        }
    }
}

#[test]
fn typed_refusals() {
    let op = load(56, 4);
    let o = options_for(1);
    for (first, second, why) in [
        (load(0, 4), ARGS, "MTBUF instruction format"),
        (load(13, 4), ARGS, "MTBUF instruction format"),
        (load(127, 4), ARGS, "MTBUF instruction format"),
        (op | 1 << 18, ARGS, "MTBUF store or D16"),
        (op, ARGS | 1 << 21, "MTBUF store or D16"),
        (op | 1 << 14, ARGS, "MTBUF cache controls"),
        (op | 1 << 15, ARGS, "MTBUF cache controls"),
        (op, ARGS | 1 << 22, "MTBUF cache controls"),
        (op, ARGS | 1 << 23, "TFE"),
        (op, ARGS | 255 << 8, "MTBUF destination range"),
        (op | 1 << 13, ARGS | 255, "MTBUF address range"),
        (op, ARGS | 27 << 16, "MTBUF descriptor range"),
        (op, ARGS | 1 << 24, "MTBUF scalar offset"),
    ] {
        let code = Isa::Ps5.decode_all(&program([first, second])).unwrap();
        let err = Isa::Ps5.lower(&code, &o).unwrap_err();
        assert!(err.to_string().contains(why), "{err}: {why}");
    }
    let mut narrow = o;
    narrow.wave64 = false;
    let code = Isa::Ps5.decode_all(&program([op, ARGS])).unwrap();
    assert!(
        Isa::Ps5
            .lower(&code, &narrow)
            .unwrap_err()
            .to_string()
            .contains("encoding ENC_MTBUF")
    );
}

#[test]
fn typed_mask_and_faults() {
    let o = options_for(1);
    let module = shader([load(75, 4), ARGS], &o);
    let mut inv = input(64, 16, [1, 2, 3, 4]);
    inv.abi[6..8].copy_from_slice(&[0, 1]);
    let base = inv.abi[0];
    for (address, hi, policy, want) in [
        (base, 0, POLICY, 0),
        (base, 0, POLICY & !0x7f000, fault::BUFFER_FORMAT),
        (base, 1 << 31, POLICY, fault::RESOURCE),
        (base, 1 << 30, POLICY, fault::RESOURCE),
        (base, 0, POLICY | 1 << 23, fault::RESOURCE),
        (base, 0, POLICY | 1 << 30, fault::RESOURCE),
        (base, 0, POLICY | 1 << 19, fault::RESOURCE),
        (base, 0, POLICY | 1 << 20, fault::RESOURCE),
        (base, 0, POLICY | 1 << 21, fault::RESOURCE),
        (base, 0, POLICY | 1 << 22, fault::RESOURCE),
        (base, 0, POLICY | 1 << 25, fault::RESOURCE),
        (base, 0, POLICY | 1 << 26, fault::RESOURCE),
        (base, 0, POLICY | 1 << 27, fault::RESOURCE),
        (base, 0, POLICY | 1 << 31, fault::RESOURCE),
        (base + 1, 0, POLICY, fault::MISALIGNED),
        (base + 31 * 16 + 4, 0, POLICY, fault::OUTSIDE),
    ] {
        inv.abi[0] = address;
        inv.abi[1] = hi;
        inv.abi[3] = policy;
        let result = execute_module(&module, &o, &inv, [0; 3], 0);
        assert_eq!(result.abi[ABI_FAULT as usize], want);
        for (lane, slot) in result.mem[..256].as_chunks::<4>().0.iter().enumerate() {
            let expected = if lane != 32 {
                OLD
            } else if want == 0 {
                [1, 2, 3, 4]
            } else {
                [0; 4]
            };
            assert_eq!(*slot, expected, "lane {lane}");
        }
    }
    inv.abi[7] = 0;
    for policy in [POLICY, 0] {
        inv.abi[3] = policy;
        let result = execute_module(&module, &o, &inv, [0; 3], 0);
        assert_eq!(result.abi[ABI_FAULT as usize], 0);
        assert_eq!(result.mem[..256], OLD.repeat(64));
    }
}

#[test]
fn typed_index_and_offset() {
    let o = options_for(1);
    let mut inv = input(64, 4, [7, 8, 9, 10]);
    inv.abi[1] = 16 << 16;
    inv.abi[2] = 3;
    inv.mem[INPUT + 5] = 17;
    inv.mem[INPUT + 9] = 27;
    for (mode, flags, want) in [
        (0, 2, [7, 17, 27, 0]),
        (1, 2, [7, 17, 27, 0]),
        (2, 2, [7, 17, 27, 7]),
        (0, 3, [7, 0, 0, 0]),
        (1, 3, [7, 27, 7, 0]),
        (1, 0, [7, 7, 7, 7]),
    ] {
        inv.abi[3] = mode << 28 | 60 << 12;
        inv.abi[6] = 15;
        inv.abi[7] = 0;
        let op = (load(20, 1) & !OFFEN) | flags << 12;
        let module = shader([op, ARGS & !255], &o);
        let result = execute_module(&module, &o, &inv, [0; 3], 0);
        assert_eq!(result.abi[ABI_FAULT as usize], 0);
        for (lane, value) in want.into_iter().enumerate() {
            assert_eq!(result.mem[4 * lane], value, "{mode} {flags} {lane}");
        }
    }
}

#[test]
fn typed_displaced_rgba8() {
    check(
        56,
        4,
        4,
        [0x4000_80ff, 0, 0, 0],
        [0x3f80_0000, 0x3f00_8081, 0, 0x3e80_8081],
    );
}

/// Every possible magnitude and sign, through the ordinary emitted module.
#[test]
fn typed_normalized_domain() {
    use relift_gpu_nv::spirv::norm_f32;
    let o = options_for(2);
    for (format, batches) in [
        (56, 2),
        (57, 2),
        (44, 8),
        (45, 8),
        (50, 8),
        (51, 8),
        (65, 128),
        (66, 128),
    ] {
        let module = shader([load(format, 4), ARGS], &o);
        let signed = matches!(format, 57 | 45 | 51 | 66);
        for batch in 0..batches {
            let mut inv = input(128, 16, [0; 4]);
            inv.abi[2] = 4 + 128 * 16;
            inv.abi[6..8].fill(u32::MAX);
            let mut expected = inv.mem.clone();
            for lane in 0..128usize {
                let x = batch * 128 + lane as u32;
                let norm = |v, n| norm_f32(v, n, signed);
                let (raw, values) = match format {
                    56 | 57 => ([x * 0x0101_0101, 0], [norm(x, 8); 4]),
                    44 | 45 => (
                        [(x & 3) | x << 2 | x << 12 | x << 22, 0],
                        [norm(x & 3, 2), norm(x, 10), norm(x, 10), norm(x, 10)],
                    ),
                    50 | 51 => (
                        [x | x << 10 | x << 20 | (x & 3) << 30, 0],
                        [norm(x, 10), norm(x, 10), norm(x, 10), norm(x & 3, 2)],
                    ),
                    65 | 66 => {
                        let a = 4 * x;
                        (
                            [a | (a + 1) << 16, (a + 2) | (a + 3) << 16],
                            [a, a + 1, a + 2, a + 3].map(|v| norm(v, 16)),
                        )
                    }
                    _ => unreachable!(),
                };
                let pos = INPUT + 1 + 4 * lane;
                inv.mem[pos..pos + 2].copy_from_slice(&raw);
                expected[pos..pos + 2].copy_from_slice(&raw);
                expected[4 * lane..4 * lane + 4].copy_from_slice(&values);
            }
            let name = format!("n{format}-{batch}");
            verify(&name, &module, &o, inv, expected, 2);
        }
    }
}

#[test]
fn typed_legacy_modules() {
    use relift_gpu_amdgpu::lower::{lower_ps5_live_v1, lower_ps5_live_v2};
    let o = options_for(1);
    let words = prog(&[mubuf_x(2, 4, 0, 0, int(0), 4, IDXEN), sopp(12, 0)]);
    let code = Isa::Ps5.decode_all(&words).unwrap();
    for (name, module) in [
        ("ordinary", Isa::Ps5.lower(&code, &o).unwrap()),
        ("live", lower_ps5_live_v1(&code, &o).unwrap()),
        ("guarded", lower_ps5_live_v2(&code, &o).unwrap()),
    ] {
        spirv_val(&module);
        if let Some(dir) = std::env::var_os("RELIFT_MUBUF_DIR") {
            let path = std::path::Path::new(&dir).join(format!("{name}.spv"));
            let bytes: Vec<u8> = module.iter().flat_map(|v| v.to_le_bytes()).collect();
            relift_cache::write_if_changed(&path, &bytes).unwrap();
        }
    }
}

fn verify(
    name: &str,
    module: &[u32],
    o: &Options,
    mut inv: Invocation,
    expected: Vec<u32>,
    waves: u32,
) {
    fixture(name, module, &inv, &expected);
    for wave in 0..waves {
        let result = execute_module(module, o, &inv, [0; 3], wave);
        assert_eq!(result.abi, inv.abi, "{name} wave {wave}");
        inv.mem = result.mem;
    }
    for (index, (got, want)) in inv.mem.iter().zip(expected).enumerate() {
        assert_eq!(*got, want, "{name} word {index}");
    }
}
