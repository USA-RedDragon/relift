//! Scalar memory: S_LOAD_DWORD* from an SGPR-pair address and
//! S_BUFFER_LOAD_DWORD* through a V#, with the immediate, SGPR and M0
//! offsets (ISA §7.2: `ADDR = SGPR[base] + inst_offset + {M0 or
//! SGPR[offset] or zero}` with the two LSBs dropped) and the per-dword
//! range check of a buffer with stride 0 (§8.1.8: NUM_RECORDS in bytes).

use crate::common::*;
use relift_gpu_amdgpu::lower::{LowerError, fault};

/// Memory word `k` starts as `0xa000_0000 | k`.
fn wave_with_memory() -> Wave {
    let mut w = Wave::new();
    for (k, m) in w.mem.iter_mut().enumerate() {
        *m = 0xa000_0000 | k as u32;
    }
    w
}

fn word(byte: u32) -> u32 {
    0xa000_0000 | (byte / 4)
}

#[test]
fn s_load_offsets_and_widths() {
    let mut w = wave_with_memory();
    w.s[0] = 0x100;
    w.s[1] = 0;
    w.s[2] = 0x23;
    w.s[6] = 0x201;
    w.s[7] = 0;
    w.s[M0 as usize] = 0x40;
    let code = prog(&[
        smem(0, 3, 0, NULL, 4),
        smem(1, 4, 0, NULL, 0x10),
        smem(2, 8, 0, 2, 0),
        smem(3, 16, 3, NULL, 0x20),
        smem(2, 24, 0, 2, 0x10),
        smem(1, 28, 0, M0, -8),
        smem(4, 32, 0, NULL, 0x80),
    ]);
    assert_eq!(dis(&code[0..2]), "s_load_dword s3, s[0:1], 0x4");
    assert_eq!(dis(&code[2..4]), "s_load_dwordx2 s[4:5], s[0:1], 0x10");
    assert_eq!(dis(&code[4..6]), "s_load_dwordx4 s[8:11], s[0:1], s2");
    assert_eq!(dis(&code[6..8]), "s_load_dwordx8 s[16:23], s[6:7], 0x20");
    assert_eq!(
        dis(&code[8..10]),
        "s_load_dwordx4 s[24:27], s[0:1], s2 offset:0x10"
    );
    assert_eq!(
        dis(&code[10..12]),
        "s_load_dwordx2 s[28:29], s[0:1], m0 offset:-0x8"
    );
    assert_eq!(dis(&code[12..14]), "s_load_dwordx16 s[32:47], s[0:1], 0x80");
    let w2 = run(&code, &w);
    assert_eq!(w2.s[3], word(0x104));
    assert_eq!(w2.s[4..6], [word(0x110), word(0x114)]);
    let a = 0x123 & !3;
    assert_eq!(w2.s[8..12], [0, 4, 8, 12].map(|k| word(a + k)));
    let a = 0x221 & !3;
    let want: Vec<u32> = (0..8).map(|k| word(a + 4 * k)).collect();
    assert_eq!(w2.s[16..24], want[..]);
    let a = (0x100 + 0x10 + 0x23) & !3;
    assert_eq!(w2.s[24..28], [0, 4, 8, 12].map(|k| word(a + k)));
    assert_eq!(w2.s[28..30], [word(0x138), word(0x13c)]);
    let want: Vec<u32> = (0..16).map(|k| word(0x180 + 4 * k)).collect();
    assert_eq!(w2.s[32..48], want[..]);
    assert_eq!(w2.fault, 0);
}

/// A load outside the memory window reads zero and reports it.
#[test]
fn s_load_outside_window_faults() {
    let mut w = wave_with_memory();
    w.s[0] = 0x3ffc;
    w.s[1] = 0;
    let code = prog(&[smem(1, 4, 0, NULL, 0)]);
    let w2 = run(&code, &w);
    assert_eq!(w2.s[4], word(0x3ffc));
    assert_eq!(w2.s[5], 0);
    assert_eq!(w2.fault, fault::OUTSIDE);
}

/// V# in s[8:11]: base 0x300 (the address's two LSBs dropped),
/// stride 0, NUM_RECORDS 0x14 bytes: dwords whose end passes it read 0.
#[test]
fn s_buffer_load_range_checks_each_dword() {
    let mut w = wave_with_memory();
    w.s[8] = 0x300;
    w.s[9] = 0;
    w.s[10] = 0x14;
    w.s[11] = 0x3000_0000;
    w.s[2] = 4;
    w.s[M0 as usize] = 0x11;
    let code = prog(&[
        smem(10, 12, 4, NULL, 8),
        smem(9, 16, 4, 2, 0),
        smem(10, 20, 4, M0, 0),
        smem(8, 24, 4, NULL, 0x14),
        smem(11, 32, 4, NULL, 0),
    ]);
    assert_eq!(
        dis(&code[0..2]),
        "s_buffer_load_dwordx4 s[12:15], s[8:11], 0x8"
    );
    assert_eq!(
        dis(&code[2..4]),
        "s_buffer_load_dwordx2 s[16:17], s[8:11], s2"
    );
    assert_eq!(
        dis(&code[4..6]),
        "s_buffer_load_dwordx4 s[20:23], s[8:11], m0"
    );
    assert_eq!(dis(&code[6..8]), "s_buffer_load_dword s24, s[8:11], 0x14");
    assert_eq!(
        dis(&code[8..10]),
        "s_buffer_load_dwordx8 s[32:39], s[8:11], null"
    );
    let w2 = run(&code, &w);
    assert_eq!(w2.s[12..16], [word(0x308), word(0x30c), word(0x310), 0]);
    assert_eq!(w2.s[16..18], [word(0x304), word(0x308)]);
    assert_eq!(w2.s[20..24], [word(0x310), 0, 0, 0]);
    assert_eq!(w2.s[24], 0);
    let want: Vec<u32> = (0..8)
        .map(|k| if k < 5 { word(0x300 + 4 * k) } else { 0 })
        .collect();
    assert_eq!(w2.s[32..40], want[..]);
    assert_eq!(w2.fault, 0);
}

#[test]
fn ps5_scalar_byte_stride_uses_a_byte_bound() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    use relift_gpu_spvi::Module;
    let mut w = wave_with_memory();
    w.s[8] = 0x300;
    w.s[9] = 1 << 16;
    w.s[10] = 12;
    w.s[11] = 0x30000000;
    let code = prog(&[smem(8, 12, 4, NULL, 8)]);
    let p = Isa::Ps5.decode_all(&code).unwrap();
    let module = Isa::Ps5.lower(&p, &options()).unwrap();
    spirv_val(&module);
    let m = Module::parse(&module);
    let got = run_module(&m, &w);
    assert_eq!(got.s[12], word(0x308));
    assert_eq!(got.fault, 0);
    for high in [2, 0x4001, 0x8001] {
        w.s[9] = high << 16;
        let got = run_module(&m, &w);
        assert_eq!(got.fault, fault::RESOURCE);
        assert_eq!(got.s[12], 0);
    }
}

/// Larger strides lower only as a reported fault.
#[test]
fn s_buffer_load_strided_resource_faults() {
    let mut w = wave_with_memory();
    w.s[8] = 0x300;
    w.s[9] = 16 << 16;
    w.s[10] = 4;
    w.s[11] = 0x3000_0000;
    let code = prog(&[smem(8, 12, 4, NULL, 0)]);
    let w2 = run(&code, &w);
    assert_eq!(w2.s[12], 0);
    assert_eq!(w2.fault, fault::RESOURCE);
}

#[test]
fn smem_cache_controls_and_refusals() {
    let w = wave_with_memory();
    let code = prog(&[smem(32, 0, 0, 0, 0), smem(31, 0, 0, 0, 0)]);
    assert_eq!(dis(&code[0..2]), "s_dcache_inv");
    assert_eq!(dis(&code[2..4]), "s_gl1_inv");
    let w2 = run(&code, &w);
    assert_eq!(w2, w);
    for (code, name) in [
        (prog(&[smem(36, 4, 0, 0, 0)]), "S_MEMTIME"),
        (prog(&[smem(1, 3, 0, NULL, 0)]), "S_LOAD_DWORDX2"),
        (prog(&[smem(2, 6, 0, NULL, 0)]), "S_LOAD_DWORDX4"),
        (prog(&[smem(0, 124, 0, NULL, 0)]), "S_LOAD_DWORD"),
    ] {
        match lower_with(&code, &options()) {
            Err(LowerError::Unsupported(why)) => assert!(why.starts_with(name), "{why}"),
            Ok(_) => panic!("{name} lowered"),
        }
    }
}
