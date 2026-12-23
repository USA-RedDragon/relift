//! Instructions added for full corpus coverage: each synthetic word decodes
//! to the expected text and its program translates.

use relift_gpu_nv::program::Program;
use relift_gpu_nv::translate::{HostProfile, Options, WarpPath, translate, translate_with};

const EXIT: u128 = 0x000f_ea00_0380_0000_0000_0000_0000_794d;
const BRA_SELF: u128 = 0x000f_c000_0383_ffff_ffff_fff0_0000_7947;
/// `OpCooperativeMatrixMulAddKHR`.
const COOPERATIVE_MATRIX_MUL_ADD: u32 = 4459;
/// `OpGroupNonUniformShuffle`.
const SHUFFLE: u32 = 345;
/// `OpControlBarrier`.
const CONTROL_BARRIER: u32 = 224;

fn program(body: &[u128]) -> Program {
    let mut b = Vec::new();
    for w in body.iter().chain(&[EXIT, BRA_SELF]) {
        b.extend(w.to_le_bytes());
    }
    relift_gpu_sm86::program::parse(&b)
}

/// A word from its two halves, without operand reuse flags.
fn w(hi: u64, lo: u64) -> u128 {
    ((u128::from(hi) << 64) | u128::from(lo)) & !(0xf << 122)
}

fn check(words: &[u128], text: &[&str]) -> Vec<u32> {
    let p = program(words);
    let shown: Vec<String> = p
        .code
        .clone()
        .into_iter()
        .map(|d| d.map(|i| i.to_string()).unwrap_or_default())
        .collect();
    for (n, t) in text.iter().enumerate() {
        assert!(
            shown[n].starts_with(t),
            "decoded {:?}, wanted {t:?}",
            shown[n]
        );
    }
    let s = translate(&p).unwrap_or_else(|e| panic!("{text:?}: {e}"));
    assert_eq!(s.spirv[0], 0x0723_0203);
    s.spirv
}

#[test]
fn fmnmx_nan() {
    check(
        &[
            w(0x0c1f_e400_0782_0000, 0x0000_0007_0611_7209),
            w(0x000f_e200_0782_0000, 0x3f80_0000_0607_7809),
        ],
        &["FMNMX.NAN R17, R6, R7, !PT", "FMNMX.NAN R7, R6, 1, !PT"],
    );
}

#[test]
fn f2ip() {
    check(
        &[
            w(0x1c0f_e200_0000_0408, 0x0000_0007_060b_7243),
            w(0x0c4f_e200_0000_d508, 0x0000_0007_060d_7243),
            w(0x000f_e200_0000_04ff, 0x0000_0006_ff05_7243),
        ],
        &[
            "F2IP.U8.F32.NTZ R11, R6, R7, R8",
            "F2IP.S8.F32.TRUNC.NTZ R13, R6, R7, R8.H1",
            "F2IP.U8.F32.NTZ R5, RZ, R6, RZ",
        ],
    );
}

#[test]
fn idp() {
    check(
        &[
            w(0x1c0f_e400_0000_1008, 0x0000_0007_060f_7226),
            w(0x000f_c400_0000_3608, 0x0000_0007_0615_7226),
            w(0x008f_c800_0000_0209, 0x0000_0007_061b_7226),
            w(0x000f_c600_0000_0408, 0x0000_0007_061f_7226),
        ],
        &[
            "IDP.2A.LO.U16.U8 R15, R6, R7, R8",
            "IDP.2A.HI.S16.S8 R21, R6, R7, R8",
            "IDP.4A.S8.U8 R27, R6, R7, R9",
            "IDP.4A.U8.S8 R31, R6, R7, R8",
        ],
    );
}

#[test]
fn mov_quad_lane_mask() {
    check(
        &[w(0x008f_ca00_0000_0500, 0x0000_0008_0009_7202)],
        &["MOV R9, R8, 0x5"],
    );
}

#[test]
fn suquery_compression_status() {
    check(
        &[w(0x002f_6200_000e_0000, 0x8000_5800_0407_7bb3)],
        &["SUQUERY.2D_ARRAY R7, [R4], COMP_STATUS, 0x0, 0x58"],
    );
}

#[test]
fn ldgsts() {
    check(
        &[
            w(0x0003_e800_0810_1c44, 0x0000_0000_0213_7fae),
            w(0x0003_e800_0b92_1a44, 0x0002_0008_0213_7fae),
            w(0x0003_e800_0b92_1844, 0x0002_8014_0213_7fae),
            w(0x000f_e800_0894_1c44, 0x0003_0000_1013_7fae),
            w(0x000e_2200_0000_0000, 0x0000_0000_0000_79af),
        ],
        &[
            "LDGSTS.E.BYPASS.128 [R19], [R2.64], P0",
            "LDGSTS.E.64 [R19+0x20], [R2.64+0x8]",
            "LDGSTS.E [R19+0x28], [R2.64+0x14]",
            "LDGSTS.E.BYPASS.128.ZFILL [R19+0x30], [R16.64], P1",
            "LDGDEPBAR",
        ],
    );
}

/// The warp path a warp-wide program takes on an 8-wide host.
fn narrow_warp_path(words: &[u128]) -> WarpPath {
    let opts = Options {
        host: HostProfile::lavapipe(),
        ..Options::default()
    };
    let s = translate_with(&program(words), &opts).unwrap_or_else(|e| panic!("{e}"));
    assert!(s.interface.host.inexact.is_empty());
    s.interface.host.warp
}

#[test]
fn split_warps_order_shared_exchanges_without_a_block_barrier() {
    let store = w(0x800, 0x0000_0002_0300_7388);
    let load = w(0x800, 0x0000_0000_0504_7984);
    let bar = w(0, 0x7b1d);
    let movm = w(0x0040_6200_0000_0000, 0x0000_0000_020d_723a);
    check(&[store, bar, load], &["STS", "BAR.SYNC", "LDS"]);
    assert_eq!(
        narrow_warp_path(&[store, bar, load, movm]),
        WarpPath::Shared
    );
    assert_eq!(narrow_warp_path(&[store, load, movm]), WarpPath::Simt);
    let opts = Options {
        host: HostProfile::lavapipe(),
        ..Options::default()
    };
    let straight = translate_with(&program(&[store, load]), &opts).unwrap();
    assert!(spirv_ops(&straight.spirv).contains(&CONTROL_BARRIER));
    let tid = w(0x2100, 0x17119);
    let eq = w(0x03f0_2000, 0x0100_720c);
    let exit_if = EXIT & !(7 << 12);
    assert_eq!(
        narrow_warp_path(&[store, load, tid, eq, exit_if, bar, load]),
        WarpPath::Simt
    );
}

#[test]
fn movm_plans_the_warp() {
    let movm = w(0x0040_6200_0000_0000, 0x0000_0000_020d_723a);
    check(&[movm], &["MOVM.16.MT88 R13, R2"]);
    assert_eq!(narrow_warp_path(&[movm]), WarpPath::Shared);
}

#[test]
fn narrow_hmmas_share_a_single_step_site() {
    let one = w(0x0c4f_f000_0000_080a, 0x0000_0008_040c_723c);
    for guarded in [false, true] {
        let mut words = [one; 129];
        if guarded {
            words[0] &= !(7 << 12);
        }
        let opts = Options {
            host: HostProfile::lavapipe(),
            ..Options::default()
        };
        let s = translate_with(&program(&words), &opts).unwrap();
        assert_eq!(
            s.interface.host.warp,
            if guarded {
                WarpPath::Simt
            } else {
                WarpPath::Shared
            }
        );
        let calls = spirv_ops(&s.spirv)
            .into_iter()
            .filter(|&op| op == 57)
            .count();
        assert!(calls <= 20, "{guarded}: {calls} expanded steps");
        assert!(
            !spirv_ops(&s.spirv).contains(&251),
            "consecutive matrices need no switch"
        );
        assert!(s.spirv.len() < 20000, "{} words", s.spirv.len());
        if guarded {
            let mut rest = &s.spirv[5..];
            let mut arrays = std::collections::BTreeMap::new();
            while !rest.is_empty() {
                let (insn, next) = rest.split_at((rest[0] >> 16) as usize);
                match insn[0] & 65535 {
                    28 => {
                        arrays.insert(insn[1], insn[2]);
                    }
                    46 => assert!(
                        !arrays.get(&insn[1]).is_some_and(|t| arrays.contains_key(t)),
                        "nested array clear expands on software drivers"
                    ),
                    _ => {}
                }
                rest = next;
            }
        }
    }
}

#[test]
fn many_software_hmmas_bound_the_inlined_step_count() {
    let one = w(0x0c4f_f000_0000_080a, 0x0000_0008_040c_723c);
    let p = program(&[one; 768]);
    for native_f16 in [false, true] {
        let host = HostProfile {
            native_f16,
            ..HostProfile::radv()
        };
        let opts = Options {
            host,
            ..Options::default()
        };
        let s = translate_with(&p, &opts).unwrap();
        let ops = spirv_ops(&s.spirv);
        let count = |code| ops.iter().filter(|&&op| op == code).count();
        assert_eq!(count(57), 2, "one HMMA site and one fused-step site");
        assert_eq!(count(247), 1, "only the run's dispatch selection");
        assert_eq!(count(246), 2, "one run loop and one fused-step loop");
        assert_eq!(
            ops.contains(&115),
            native_f16,
            "widen native halves before the exact grid sum"
        );
        assert_eq!(
            s.spirv.contains(&0x7c00_7c00),
            native_f16,
            "keep both product exponents packed until after addition"
        );
    }
}

#[test]
fn hmma_f16() {
    let words = [
        w(0x0c4f_f000_0000_080a, 0x0000_0008_040c_723c),
        w(0x000f_ee00_0000_08ff, 0x0000_0008_040e_723c),
        w(0x000f_e200_0000_0006, 0x0000_0009_0408_723c),
    ];
    let spirv = check(
        &words,
        &[
            "HMMA.16816.F16 R12, R4, R8, R10",
            "HMMA.16816.F16 R14, R4, R8, RZ",
            "HMMA.1688.F16 R8, R4, R9, R6",
        ],
    );
    let calls = |spirv: &[u32]| spirv_ops(spirv).iter().filter(|&&o| o == 57).count();
    assert!(HostProfile::nvidia().native_f16);
    assert_eq!(
        calls(&spirv),
        2 + 8 + 4 + 1,
        "one site per shape, the steps per shape, and the float step's call of the decoded one"
    );
    let mut host = HostProfile::nvidia();
    host.native_f16 = false;
    let opts = Options {
        host,
        ..Options::default()
    };
    let s = translate_with(&program(&words), &opts).unwrap_or_else(|e| panic!("{e}"));
    assert_eq!(calls(&s.spirv), 2 + 8 + 4);
    assert_eq!(narrow_warp_path(&words), WarpPath::Shared);
    let mut host = HostProfile::nvidia();
    host.coop_hmma = true;
    let opts = Options {
        host,
        ..Options::default()
    };
    let s = translate_with(&program(&words), &opts).unwrap_or_else(|e| panic!("{e}"));
    let ops = spirv_ops(&s.spirv);
    assert_eq!(calls(&s.spirv), 3, "a call per HMMA and no step functions");
    assert_eq!(
        ops.iter()
            .filter(|&&o| o == COOPERATIVE_MATRIX_MUL_ADD)
            .count(),
        2,
        "one multiply-add in each shape's helper"
    );
    let model = s
        .spirv
        .windows(3)
        .any(|w| w[0] == (3 << 16 | 14) && w[2] == 3);
    assert!(model, "OpMemoryModel Vulkan");
}

mod common;

/// Under the Vulkan memory model a cooperative-matrix program needs, an
/// MMIO surface read keeps its meaning without the banned decorations: the
/// read is non-private, made visible at device scope and volatile.
#[test]
fn mmio_surface_reads_stay_volatile_under_the_vulkan_memory_model() {
    const DECORATE: u32 = 71;
    const IMAGE_READ: u32 = 98;
    const VOLATILE_TEXEL: u32 = 0x800;
    const NON_PRIVATE_TEXEL: u32 = 0x400;
    let words = [
        w(0x0c4f_f000_0000_080a, 0x0000_0008_040c_723c),
        w(0x000f_c000_001f_0900, 0x6080_1300_0800_7b99),
    ];
    let mut host = HostProfile::nvidia();
    host.coop_hmma = true;
    let opts = Options {
        host,
        ..Options::default()
    };
    let s = translate_with(&program(&words), &opts).unwrap_or_else(|e| panic!("{e}"));
    let mut i = 5;
    let (mut decorated, mut reads) = (false, Vec::new());
    while i < s.spirv.len() {
        let (n, opc) = ((s.spirv[i] >> 16) as usize, s.spirv[i] & 0xffff);
        let a = &s.spirv[i + 1..i + n];
        if opc == DECORATE && matches!(a.get(1), Some(21 | 23)) {
            decorated = true;
        }
        if opc == IMAGE_READ {
            reads.push(a.get(4).copied().unwrap_or(0));
        }
        i += n.max(1);
    }
    assert!(!decorated, "no Volatile or Coherent decoration");
    assert!(
        reads
            .iter()
            .any(|m| m & VOLATILE_TEXEL != 0 && m & NON_PRIVATE_TEXEL != 0),
        "{reads:x?}"
    );
    common::validate(&s.spirv);
}

#[test]
fn native_math_does_not_load_the_half_tanh_table() {
    let p = program(&[w(0x000f_e200_0000_2600, 0x0000_0004_000e_7308)]);
    assert!(
        p.code[0]
            .as_ref()
            .unwrap()
            .to_string()
            .starts_with("MUFU.TANH.F16")
    );
    let mut opts = Options {
        host: HostProfile::radv(),
        ..Options::default()
    };
    opts.exact_mufu = true;
    let exact = common::translate_with(&p, &opts).unwrap();
    opts.math = relift_gpu_nv::translate::Math::Native;
    let native = common::translate_with(&p, &opts).unwrap();
    assert!(
        exact.spirv.len() > native.spirv.len() + 5000,
        "only exact math needs the measured table"
    );
}

#[test]
fn wave32_large_block_reuses_the_staging_tile_for_corrections() {
    let words: Vec<_> = (0..2050)
        .map(|j| {
            let column = j % 8;
            w(
                0x000f_e200_0000_00ff,
                0x0000_0008_040c_723c + (column << 32) + (column << 17),
            )
        })
        .collect();
    let mut opts = Options {
        host: HostProfile::radv(),
        ..Options::default()
    };
    opts.host.rdna_wmma = true;
    opts.host.rdna_exact = true;
    let s = common::translate_with(&program(&words), &opts).unwrap();
    assert_eq!(s.interface.host.warp_shared_bytes_per_warp, 12 * 1024);
    assert!(
        s.interface
            .host
            .inexact
            .iter()
            .any(|s| s.contains("near-exact"))
    );
    let mut private = 0;
    let mut matrix_types = Vec::new();
    let mut matrix_phis = 0;
    let mut votes = 0;
    let mut i = 5;
    while i < s.spirv.len() {
        let op = s.spirv[i];
        if op & 0xffff == 59 && s.spirv[i + 3] == 6 {
            private += 1;
        }
        match op & 0xffff {
            4456 => matrix_types.push(s.spirv[i + 1]), // OpTypeCooperativeMatrixKHR
            245 if matrix_types.contains(&s.spirv[i + 1]) => matrix_phis += 1,
            335 => votes += 1, // OpGroupNonUniformAny
            _ => {}
        }
        i += (op >> 16) as usize;
    }
    assert!(votes > 0 && !matrix_types.is_empty());
    assert!(
        matrix_phis <= votes,
        "batched results stayed live across the vote: {matrix_phis} phis, {votes} votes"
    );
    assert_eq!(
        private, 0,
        "dynamic private indexing spills the whole correction array"
    );
}

#[test]
fn corrected_wmma_requires_native_math_and_wave32_probe() {
    use relift_gpu_nv::translate::{DeviceCaps, Math};
    let p = program(&[w(0x000f_e200_0000_00ff, 0x0000_0008_040c_723c)]);
    let mut caps = DeviceCaps::from_json(include_str!("caps/radv.json")).unwrap();
    for (probe, math, expected) in [
        (0, Math::Native, false),
        (1, Math::Exact, false),
        (1, Math::Native, true),
    ] {
        caps.values.insert("rdna3Wave32Matrix".into(), probe);
        let opts = Options {
            host: HostProfile::from_device("device", &caps),
            math,
            ..Options::default()
        };
        let s = translate_with(&p, &opts).unwrap();
        let ops = spirv_ops(&s.spirv);
        assert_eq!(ops.contains(&COOPERATIVE_MATRIX_MUL_ADD), expected);
        assert_eq!(ops.contains(&335), expected);
    }
}

#[test]
fn wave32_matrix_opt_in() {
    let first = w(0x000f_e200_0000_00ff, 0x0000_0008_040c_723c);
    let second = w(0x000f_e200_0000_00ff, 0x0000_0009_040e_723c);
    let p = program(&[first, second]);
    let mut opts = Options {
        host: HostProfile::radv(),
        ..Options::default()
    };
    let fallback = translate_with(&p, &opts).unwrap();
    assert!(!spirv_ops(&fallback.spirv).contains(&COOPERATIVE_MATRIX_MUL_ADD));
    opts.host.rdna_wmma = true;
    let native = translate_with(&p, &opts).unwrap();
    assert_eq!(native.interface.host.warp_shared_bytes_per_warp, 1024);
    let ops = spirv_ops(&native.spirv);
    assert_eq!(
        ops.iter()
            .filter(|&&op| op == COOPERATIVE_MATRIX_MUL_ADD)
            .count(),
        1
    );
    assert!(ops.contains(&4457));
    assert!(!ops.contains(&65534));

    // Single-step corrections reuse the staging tile for operands. The
    // next 256 words hold results, not dynamically indexed registers.
    opts.host.rdna_exact = true;
    let exact = translate_with(&p, &opts).unwrap();
    assert_eq!(exact.interface.host.warp_shared_bytes_per_warp, 2048);
    let ops = spirv_ops(&exact.spirv);
    assert_eq!(ops.iter().filter(|&&op| op == 335).count(), 1);
    assert!(!ops.contains(&78));
}

#[test]
fn hmma_staged_gathers_through_workgroup_memory() {
    let words = [
        w(0x0c4f_f000_0000_080a, 0x0000_0008_040c_723c),
        w(0x000f_e200_0000_0006, 0x0000_0009_0408_723c),
    ];
    let count = |s: &[u32], o: u32| spirv_ops(s).iter().filter(|&&x| x == o).count();
    for base in [HostProfile::nvidia(), HostProfile::lavapipe()] {
        let plain = Options {
            host: base.clone(),
            ..Options::default()
        };
        let mut host = base.clone();
        host.hmma_staged = true;
        let staged = Options {
            host,
            ..Options::default()
        };
        let p = translate_with(&program(&words), &plain).unwrap_or_else(|e| panic!("{e}"));
        let s = translate_with(&program(&words), &staged).unwrap_or_else(|e| panic!("{e}"));
        assert_eq!(p.interface.host.warp, s.interface.host.warp);
        if s.interface.host.warp == WarpPath::Subgroup {
            assert!(count(&p.spirv, SHUFFLE) > 0);
            assert_eq!(count(&s.spirv, SHUFFLE), 0, "{}: no shuffles", base.name);
            assert_eq!(
                count(&s.spirv, CONTROL_BARRIER),
                4,
                "two per shape's helper"
            );
        } else {
            assert_eq!(s.interface.host.warp, WarpPath::Shared);
            assert!(
                count(&s.spirv, CONTROL_BARRIER) < count(&p.spirv, CONTROL_BARRIER),
                "{}: fewer barriers",
                base.name
            );
        }
    }
}

#[test]
fn hmma_of_one_shape_share_one_helper() {
    let one = w(0x000f_ee00_0000_08ff, 0x0000_0008_040e_723c);
    let size = |n: usize| check(&vec![one; n], &["HMMA.16816.F16 R14, R4, R8, RZ"]).len();
    let (s1, s2, s9) = (size(1), size(2), size(9));
    assert!(
        s9 - s1 <= 8 * (s2 - s1),
        "each HMMA after the first adds no more than the second did: {s1} {s2} {s9}"
    );
    assert!(
        s2 - s1 < 200,
        "one more HMMA of a shape is a call, not a copy of its steps: {s1} {s2}"
    );
}

#[test]
fn hmma_software_run_uses_one_call_site() {
    let one = w(0x000f_ee00_0000_08ff, 0x0000_0008_040e_723c);
    let ops = |n| {
        let spv = check(&vec![one; n], &["HMMA.16816.F16 R14, R4, R8, RZ"]);
        common::validate(&spv);
        spirv_ops(&spv)
    };
    let count = |ops: &[u32], op| ops.iter().filter(|&&got| got == op).count();
    let (single, run) = (ops(1), ops(9));
    assert_eq!(count(&run, 57), count(&single, 57), "software helper sites");
    assert_eq!(count(&run, 246), count(&single, 246) + 1, "run loop");
}

fn spirv_ops(words: &[u32]) -> Vec<u32> {
    let mut ops = Vec::new();
    let mut k = 5;
    while k < words.len() {
        ops.push(words[k] & 0xffff);
        k += ((words[k] >> 16) as usize).max(1);
    }
    ops
}

#[test]
fn ldc_segmented_reads_the_next_bank() {
    let p = program(&[w(0x000e_2200_0000_8800, 0x0080_0000_0607_7b82)]);
    let shown = p.code[0].as_ref().map(|i| i.to_string()).unwrap();
    assert!(shown.starts_with("LDC.IS R7, c[0x2][R6]"), "{shown}");
    let s = translate(&p).unwrap_or_else(|e| panic!("{e}"));
    assert!(s.interface.cbufs.contains(&2) && s.interface.cbufs.contains(&3));
}

#[test]
fn double_precision() {
    check(
        &[
            w(0x040e_2200_0390_f000, 0x0000_0004_1e00_722a),
            w(0x1c0e_a200_0000_8006, 0x0000_0004_1e1c_722b),
            w(0x000f_e200_03f0_6200, 0x0000_0008_0600_722a),
            w(0x001f_e200_0030_5000, 0x0000_0006_0022_7310),
            w(0x010e_6200_0020_1800, 0x0000_0004_001c_7310),
            w(0x000f_e200_0000_0000, 0x4690_0000_1e10_7828),
            w(0x000f_c600_0000_4808, 0x0000_0000_0624_7229),
            w(0x001e_0600_0000_0306, 0x0000_0008_1e1e_722b),
        ],
        &[
            "DSETP.MAX.AND P0, P1, R30, R4, PT",
            "DFMA.RP R28, R30, R4, R6",
            "DSETP.GE.AND P0, PT, |R6|, R8, PT",
            "F2F.F32.F64.RM R34, R6",
            "F2F.F64.F32 R28, R4",
            "DMUL R16, R30, 8.11296384146066816958e+31",
            "DADD.RM R36, R6, -R8",
            "DFMA R30, -|R30|, R8, R6",
        ],
    );
}
