mod common;

use common::translate_with;
use relift_gpu_nv::program::Program;
use relift_gpu_nv::translate::{
    Atomic64Path, ClockPath, Denorm, GlobalPath, HostProfile, Options, WarpPath,
};

fn word(op: u32, form: u32, fields: &[(u32, u32, u64)]) -> [u8; 16] {
    let mut w: u128 =
        u128::from(op) | (u128::from(form) << 9) | (7u128 << 12) | (7u128 << 110) | (7u128 << 113);
    for &(lo, len, v) in fields {
        let m = ((1u128 << len) - 1) << lo;
        w = (w & !m) | ((u128::from(v) << lo) & m);
    }
    w.to_le_bytes()
}

fn exit_and_halt(code: &mut Vec<u8>) {
    code.extend(word(0x14d, 4, &[(87, 3, 7)]));
    code.extend(word(0x147, 4, &[(34, 48, 0xffff_ffff_fffc), (87, 3, 7)]));
}

fn fadd(ftz: bool) -> Program {
    let mut b = Vec::new();
    b.extend(word(
        0x021,
        1,
        &[(16, 8, 2), (24, 8, 0), (32, 8, 1), (80, 1, u64::from(ftz))],
    ));
    exit_and_halt(&mut b);
    relift_gpu_sm86::program::parse(&b)
}

fn count(words: &[u32], opcode: u32) -> usize {
    let mut k = 5;
    let mut n = 0;
    while k < words.len() {
        let len = (words[k] >> 16) as usize;
        if words[k] & 0xffff == opcode {
            n += 1;
        }
        k += len.max(1);
    }
    n
}

const FUNCTION_CALL: u32 = 57;
const EXECUTION_MODE: u32 = 16;

#[test]
fn presets_have_distinct_names() {
    let p = HostProfile::presets();
    let mut names: Vec<_> = p.iter().map(|h| h.name.as_str()).collect();
    names.sort_unstable();
    names.dedup();
    assert_eq!(names.len(), p.len());
    for h in &p {
        assert_eq!(HostProfile::preset(&h.name).as_ref(), Some(h));
    }
    assert!(HostProfile::preset("minimal").is_some());
}

#[test]
fn fadd_is_native_where_the_host_matches_the_guest() {
    let ftz = fadd(true);
    assert!(ftz.code[0].as_ref().is_ok_and(|i| i.has("FTZ")));
    let nv = Options {
        host: HostProfile::nvidia(),
        ..Options::default()
    };
    let s = translate_with(&ftz, &nv).unwrap_or_else(|e| panic!("{e}"));
    assert_eq!(s.interface.host.denorm_fixups, 0);
    assert!(s.interface.host.check_flush);
    assert_eq!(count(&s.spirv, FUNCTION_CALL), 1, "only the shared FADD");
    let s = translate_with(&fadd(false), &nv).unwrap_or_else(|e| panic!("{e}"));
    assert_eq!(s.interface.host.denorm_fixups, 1);
    assert_eq!(
        count(&s.spirv, FUNCTION_CALL),
        2,
        "the shared FADD and its exact path"
    );
}

/// `RED.E.ADD.F32.FTZ.RN.STRONG.GPU [UR4], R3` as a game's compute program
/// encodes it (a warp's sum added to a global word).
fn red_fadd() -> Program {
    let mut b = Vec::new();
    b.extend(0x002f_e800_0c10_e704_0000_0003_ff00_798e_u128.to_le_bytes());
    exit_and_halt(&mut b);
    relift_gpu_sm86::program::parse(&b)
}

const ATOMIC_F_ADD: u32 = 6035;

#[test]
fn float_atomic_add_is_native_where_the_device_rounds_as_the_guest() {
    let p = red_fadd();
    assert!(
        p.code[0]
            .as_ref()
            .is_ok_and(|i| i.to_string().starts_with("RED.E.ADD.F32.FTZ.RN"))
    );
    let nv = Options {
        host: HostProfile::nvidia(),
        ..Options::default()
    };
    let s = translate_with(&p, &nv).unwrap_or_else(|e| panic!("{e}"));
    assert!(s.interface.pools && s.interface.global_memory);
    assert_eq!(count(&s.spirv, ATOMIC_F_ADD), 2);
    assert_eq!(count(&s.spirv, ATOMIC_COMPARE_EXCHANGE), 0);
    let radv = Options {
        host: HostProfile::radv(),
        ..Options::default()
    };
    let s = translate_with(&p, &radv).unwrap_or_else(|e| panic!("{e}"));
    assert!(s.interface.pools && s.interface.global_memory);
    assert_eq!(count(&s.spirv, ATOMIC_F_ADD), 0);
    assert_eq!(count(&s.spirv, ATOMIC_COMPARE_EXCHANGE), 2);
}

#[test]
fn preserving_hosts_ask_for_denormals_and_flush_ftz_inputs() {
    let radv = Options {
        host: HostProfile::radv(),
        ..Options::default()
    };
    let s = translate_with(&fadd(false), &radv).unwrap_or_else(|e| panic!("{e}"));
    assert_eq!(s.interface.host.denorm_mode, Some(Denorm::Preserve));
    assert_eq!(s.interface.host.denorm_fixups, 0);
    assert!(count(&s.spirv, EXECUTION_MODE) >= 2);
    let s = translate_with(&fadd(true), &radv).unwrap_or_else(|e| panic!("{e}"));
    assert_eq!(s.interface.host.denorm_fixups, 1);
}

#[test]
fn unknown_hosts_repair_both_forms() {
    let mut host = HostProfile::moltenvk();
    host.flush_fix = None;
    let mvk = Options {
        host,
        ..Options::default()
    };
    for ftz in [false, true] {
        let s = translate_with(&fadd(ftz), &mvk).unwrap_or_else(|e| panic!("{e}"));
        assert_eq!(s.interface.host.denorm_mode, None);
        assert_eq!(s.interface.host.denorm_fixups, 1);
    }
}

/// A device whose probe found its `.FTZ` addition exactly the flushing model
/// (what the translator relies on) needs no exact path for it, and takes the
/// exact one only for the forms the flushing model does not cover.
#[test]
fn probed_flush_devices_correct_ftz_arithmetic_without_the_exact_path() {
    for name in ["moltenvk", "adreno"] {
        let o = Options {
            host: HostProfile::preset(name).unwrap(),
            ..Options::default()
        };
        let s = translate_with(&fadd(true), &o).unwrap_or_else(|e| panic!("{e}"));
        assert_eq!(s.interface.host.denorm_mode, None, "{name}");
        assert_eq!(s.interface.host.denorm_fixups, 0, "{name}");
        assert_eq!(count(&s.spirv, FUNCTION_CALL), 1, "{name}: the shared FADD");
        let s = translate_with(&fadd(false), &o).unwrap_or_else(|e| panic!("{e}"));
        assert_eq!(s.interface.host.denorm_fixups, 1, "{name}");
    }
}

fn spirv_ops(words: &[u32]) -> Vec<u32> {
    let mut out = Vec::new();
    let mut k = 5;
    while k < words.len() {
        out.push(words[k] & 0xffff);
        k += ((words[k] >> 16) as usize).max(1);
    }
    out
}

fn warp_program(guarded_exit: bool) -> Program {
    let mut b = Vec::new();
    if guarded_exit {
        b.extend(word(0x14d, 4, &[(12, 3, 0), (87, 3, 7)]));
    }
    b.extend(word(
        0x189,
        1,
        &[
            (16, 8, 2),
            (24, 8, 3),
            (32, 8, 4),
            (58, 2, 3),
            (64, 8, 5),
            (81, 3, 7),
        ],
    ));
    b.extend(word(
        0x006,
        1,
        &[(16, 8, 6), (72, 2, 1), (81, 3, 7), (87, 3, 7)],
    ));
    b.extend(word(0x3c4, 1, &[(16, 8, 7), (24, 8, 2), (78, 3, 4)]));
    exit_and_halt(&mut b);
    relift_gpu_sm86::program::parse(&b)
}

fn on(p: &Program, host: HostProfile) -> relift_gpu_nv::translate::Shader {
    translate_with(
        p,
        &Options {
            host,
            ..Options::default()
        },
    )
    .unwrap_or_else(|e| panic!("{e}"))
}

const CONTROL_BARRIER: u32 = 224;
const GROUP_SHUFFLE: u32 = 345;
const GROUP_BALLOT: u32 = 339;
const GROUP_ALL_EQUAL: u32 = 336;
const VECTOR_EXTRACT_DYNAMIC: u32 = 77;
const READ_CLOCK: u32 = 5056;

#[test]
fn warp_paths_follow_the_host() {
    let p = warp_program(false);
    let s = on(&p, HostProfile::nvidia());
    assert_eq!(s.interface.host.warp, WarpPath::Subgroup);
    assert!(!s.interface.host.check_warp32);
    assert_eq!(s.interface.host.warp_ops, 3);
    let s = on(&p, HostProfile::moltenvk());
    assert_eq!(s.interface.host.warp, WarpPath::Subgroup);
    assert!(s.interface.host.check_warp32);
    let s = on(&p, HostProfile::adreno());
    assert_eq!(s.interface.host.warp, WarpPath::Cluster);
    assert!(spirv_ops(&s.spirv).contains(&VECTOR_EXTRACT_DYNAMIC));
    for h in [
        HostProfile::lavapipe(),
        HostProfile::mali(),
        HostProfile::minimal(),
    ] {
        let s = on(&p, h);
        assert_eq!(s.interface.host.warp, WarpPath::Shared);
        assert!(s.interface.host.inexact.is_empty());
        let ops = spirv_ops(&s.spirv);
        assert!(!ops.contains(&GROUP_SHUFFLE));
        assert!(!ops.contains(&GROUP_BALLOT));
        assert!(ops.iter().filter(|&&o| o == CONTROL_BARRIER).count() >= 6);
    }
}

#[test]
fn r2ur_with_a_predicate_plans_a_warp_path() {
    let mut b = Vec::new();
    b.extend(word(0x1c2, 1, &[(16, 6, 4), (24, 8, 5), (81, 3, 0)]));
    exit_and_halt(&mut b);
    let p = relift_gpu_sm86::program::parse(&b);
    assert_eq!(text_of(&p)[0], "R2UR P0, UR4, R5");
    let s = on(&p, HostProfile::nvidia());
    assert_eq!(s.interface.host.warp, WarpPath::Subgroup);
    assert_eq!(s.interface.host.warp_ops, 1);
    let s = on(&p, HostProfile::minimal());
    assert_eq!(s.interface.host.warp, WarpPath::Shared);
    assert!(!spirv_ops(&s.spirv).contains(&GROUP_ALL_EQUAL));
}

#[test]
fn ldsm_alone_plans_a_warp_path() {
    let mut b = Vec::new();
    b.extend(word(
        0x83b,
        4,
        &[
            (16, 8, 8),
            (24, 8, 4),
            (40, 24, 0x40),
            (72, 2, 2),
            (78, 2, 0),
        ],
    ));
    exit_and_halt(&mut b);
    let p = relift_gpu_sm86::program::parse(&b);
    assert!(text_of(&p)[0].starts_with("LDSM"), "{:?}", text_of(&p));
    let s = on(&p, HostProfile::nvidia());
    assert_eq!(s.interface.host.warp, WarpPath::Subgroup);
    assert_eq!(s.interface.host.warp_ops, 1);
    let s = on(&p, HostProfile::minimal());
    assert_eq!(s.interface.host.warp, WarpPath::Shared);
    assert!(!spirv_ops(&s.spirv).contains(&GROUP_SHUFFLE));
}

const LOOP_MERGE: u32 = 246;
const CAPABILITY: u32 = 17;
const CAP_GROUP_NON_UNIFORM: u32 = 61;
const DECORATE: u32 = 71;

fn has_cap(words: &[u32], cap: u32) -> bool {
    let mut k = 5;
    while k < words.len() {
        let len = ((words[k] >> 16) as usize).max(1);
        if words[k] & 0xffff == CAPABILITY && words.get(k + 1) == Some(&cap) {
            return true;
        }
        k += len;
    }
    false
}

/// The id decorated as the `WorkgroupSize` built-in.
fn workgroup_size_id(words: &[u32]) -> Option<u32> {
    let mut k = 5;
    while k < words.len() {
        let len = ((words[k] >> 16) as usize).max(1);
        if words[k] & 0xffff == DECORATE && words[k + 2] == 11 && words[k + 3] == 25 {
            return Some(words[k + 1]);
        }
        k += len;
    }
    None
}

#[test]
fn divergent_warp_operations_run_in_software() {
    let p = warp_program(true);
    assert!(p.code[0].as_ref().is_ok_and(|i| i.guard.is_some()));
    for h in [
        HostProfile::lavapipe(),
        HostProfile::mali(),
        HostProfile::minimal(),
    ] {
        let s = on(&p, h);
        assert_eq!(s.interface.host.warp, WarpPath::Simt);
        assert!(s.interface.host.inexact.is_empty());
        let ops = spirv_ops(&s.spirv);
        assert!(!ops.contains(&GROUP_SHUFFLE));
        assert!(!ops.contains(&GROUP_BALLOT));
        assert!(!ops.contains(&CONTROL_BARRIER));
        assert!(!has_cap(&s.spirv, CAP_GROUP_NON_UNIFORM));
        assert!(workgroup_size_id(&s.spirv).is_some());
    }
    let s = on(&p, HostProfile::nvidia());
    assert_eq!(s.interface.host.warp, WarpPath::Subgroup);
    assert!(s.interface.host.inexact.is_empty());
}

/// A shuffle, then a vote that only some lanes reach, in a loop that some
/// lanes go round: `@P0 BRA` over the vote and `@P1 BRA` back to the top.
fn divergent_loop() -> Program {
    let mut b = Vec::new();
    b.extend(word(
        0x189,
        1,
        &[
            (16, 8, 2),
            (24, 8, 3),
            (32, 8, 4),
            (58, 2, 3),
            (64, 8, 5),
            (81, 3, 7),
        ],
    ));
    b.extend(word(0x147, 4, &[(12, 3, 0), (34, 48, 4), (87, 3, 7)]));
    b.extend(word(
        0x006,
        1,
        &[(16, 8, 6), (72, 2, 1), (81, 3, 7), (87, 3, 7)],
    ));
    b.extend(word(
        0x147,
        4,
        &[(12, 3, 1), (34, 48, 0xffff_ffff_fff0), (87, 3, 7)],
    ));
    exit_and_halt(&mut b);
    relift_gpu_sm86::program::parse(&b)
}

#[test]
fn warp_operations_in_a_divergent_loop() {
    let p = divergent_loop();
    let s = on(&p, HostProfile::nvidia());
    assert_eq!(s.interface.host.warp, WarpPath::Subgroup);
    let s = on(&p, HostProfile::lavapipe());
    assert_eq!(s.interface.host.warp, WarpPath::Simt);
    assert!(s.interface.host.inexact.is_empty());
    let ops = spirv_ops(&s.spirv);
    assert!(!ops.contains(&GROUP_SHUFFLE));
    assert!(ops.iter().filter(|&&o| o == LOOP_MERGE).count() >= 4);
}

fn execution_modes(words: &[u32]) -> Vec<u32> {
    let mut out = Vec::new();
    let mut k = 5;
    while k < words.len() {
        if words[k] & 0xffff == EXECUTION_MODE {
            out.push(words[k + 2]);
        }
        k += ((words[k] >> 16) as usize).max(1);
    }
    out
}

const MAXIMALLY_RECONVERGES: u32 = 6023;

/// BRA.DIV over a SHFL to a VOTE: the fast path a compiler emits for a
/// shuffle that may run in a diverged warp.
fn fast_path_program() -> Program {
    let mut b = Vec::new();
    b.extend(word(0x147, 4, &[(32, 2, 2), (34, 48, 4), (87, 3, 7)]));
    b.extend(word(
        0x189,
        1,
        &[
            (16, 8, 2),
            (24, 8, 3),
            (32, 8, 4),
            (58, 2, 3),
            (64, 8, 5),
            (81, 3, 7),
        ],
    ));
    b.extend(word(
        0x006,
        1,
        &[(16, 8, 6), (72, 2, 1), (81, 3, 7), (87, 3, 7)],
    ));
    exit_and_halt(&mut b);
    relift_gpu_sm86::program::parse(&b)
}

#[test]
fn fast_paths_ask_for_maximal_reconvergence() {
    let p = fast_path_program();
    assert!(text_of(&p)[0].starts_with("BRA.DIV"), "{:?}", text_of(&p));
    let s = on(&p, HostProfile::nvidia());
    assert_eq!(s.interface.host.warp, WarpPath::Subgroup);
    assert!(s.interface.host.max_reconvergence);
    assert!(execution_modes(&s.spirv).contains(&MAXIMALLY_RECONVERGES));
    assert!(s.interface.host.inexact.is_empty());
    let lacking = HostProfile {
        maximal_reconvergence: false,
        ..HostProfile::nvidia()
    };
    let s = on(&p, lacking);
    assert!(!s.interface.host.max_reconvergence);
    assert!(!execution_modes(&s.spirv).contains(&MAXIMALLY_RECONVERGES));
    assert_eq!(s.interface.host.inexact.len(), 1);
    assert!(s.interface.host.inexact[0].contains("reconvergence"));
    let s = on(&warp_program(true), HostProfile::nvidia());
    assert!(s.interface.host.max_reconvergence);
    let s = on(&warp_program(false), HostProfile::nvidia());
    assert!(!s.interface.host.max_reconvergence);
    assert!(!execution_modes(&s.spirv).contains(&MAXIMALLY_RECONVERGES));
}

#[test]
fn matrix_ops_after_a_guard_request_reconvergence() {
    let ops = [
        word(0x83b, 4, &[(16, 8, 8), (24, 8, 4), (72, 2, 2)]),
        0x0040_6200_0000_0000_0000_0000_020d_723au128.to_le_bytes(),
        0x0c4f_f000_0000_080a_0000_0008_040c_723cu128.to_le_bytes(),
    ];
    for guard in [
        word(0x14d, 4, &[(12, 3, 0), (87, 3, 7)]),
        word(0x002, 4, &[(12, 3, 0), (16, 8, 1), (72, 4, 15)]),
    ] {
        for op in ops {
            let mut b = Vec::new();
            b.extend(guard);
            b.extend(op);
            exit_and_halt(&mut b);
            let p = relift_gpu_sm86::program::parse(&b);
            for coop_hmma in [false, true] {
                let host = HostProfile {
                    coop_hmma,
                    ..HostProfile::nvidia()
                };
                let s = on(&p, host);
                assert_eq!(s.interface.host.warp_ops, 1);
                assert!(
                    execution_modes(&s.spirv).contains(&MAXIMALLY_RECONVERGES),
                    "{:?}",
                    text_of(&p)
                );
            }
        }
    }
}

fn capabilities(words: &[u32]) -> Vec<u32> {
    let mut out = Vec::new();
    let mut k = 5;
    while k < words.len() {
        if words[k] & 0xffff == 17 {
            out.push(words[k + 1]);
        }
        k += ((words[k] >> 16) as usize).max(1);
    }
    out
}

const GROUP_NON_UNIFORM_CAPS: std::ops::RangeInclusive<u32> = 61..=68;

#[test]
fn a_subgroup_operation_class_the_device_lacks_is_never_emitted() {
    // VK_SUBGROUP_FEATURE_*_BIT and the SPIR-V capability its instructions declare.
    const CLASSES: [(u32, u32); 6] = [
        (0x1, 61),
        (0x2, 62),
        (0x4, 63),
        (0x8, 64),
        (0x10, 65),
        (0x40, 67),
    ];
    const CORE: u32 = 0x1 | 0x2 | 0x8 | 0x10;
    let p = warp_program(false);
    for base in [
        HostProfile::nvidia(),
        HostProfile::adreno(),
        HostProfile::moltenvk(),
    ] {
        let full = capabilities(&on(&p, base.clone()).spirv);
        for (bit, cap) in CLASSES {
            let mut h = base.clone();
            h.subgroup_ops &= !bit;
            let s = on(&p, h);
            let caps = capabilities(&s.spirv);
            if CORE & bit != 0 {
                assert!(
                    !caps.iter().any(|c| GROUP_NON_UNIFORM_CAPS.contains(c)),
                    "{} without class {bit:#x}: {caps:?}",
                    base.name
                );
                assert!(matches!(
                    s.interface.host.warp,
                    WarpPath::Shared | WarpPath::Simt
                ));
            } else {
                assert!(
                    !caps.contains(&cap),
                    "{} without class {bit:#x}: {caps:?}",
                    base.name
                );
                assert_eq!(
                    s.interface.host.warp,
                    on(&p, base.clone()).interface.host.warp
                );
                assert!(s.interface.host.inexact.is_empty());
            }
        }
        if base.name == "adreno" {
            assert!(
                !full.contains(&67),
                "the adreno capture has no clustered operations: {full:?}"
            );
        }
    }
    let mut clustered = HostProfile::adreno();
    clustered.subgroup_ops = 0xff;
    assert!(capabilities(&on(&p, clustered).spirv).contains(&67));
}

#[test]
fn subgroup_capabilities_follow_the_operations_emitted() {
    let mut b = Vec::new();
    b.extend(word(0x119, 1, &[(16, 8, 2), (72, 8, 0x21)]));
    exit_and_halt(&mut b);
    let s = on(&relift_gpu_sm86::program::parse(&b), HostProfile::nvidia());
    let caps = capabilities(&s.spirv);
    assert!(
        !caps.iter().any(|c| GROUP_NON_UNIFORM_CAPS.contains(c)),
        "S2R SR_TID.X: {caps:?}"
    );
    let s = on(&warp_program(false), HostProfile::lavapipe());
    assert_eq!(s.interface.host.warp, WarpPath::Shared);
    let caps = capabilities(&s.spirv);
    assert!(
        !caps.iter().any(|c| GROUP_NON_UNIFORM_CAPS.contains(c)),
        "shared path: {caps:?}"
    );
    let s = on(&warp_program(false), HostProfile::nvidia());
    let caps = capabilities(&s.spirv);
    for c in [61, 62, 63, 64, 65] {
        assert!(caps.contains(&c), "subgroup path lacks {c}: {caps:?}");
    }
}

#[test]
fn clock_without_a_host_clock_counts() {
    let mut b = Vec::new();
    b.extend(word(0x805, 1, &[(16, 8, 2), (72, 8, 0x50)]));
    exit_and_halt(&mut b);
    let p = relift_gpu_sm86::program::parse(&b);
    let s = on(&p, HostProfile::nvidia());
    assert_eq!(s.interface.host.clock, ClockPath::Device);
    assert!(spirv_ops(&s.spirv).contains(&READ_CLOCK));
    let s = on(&p, HostProfile::moltenvk());
    assert_eq!(s.interface.host.clock, ClockPath::Counter);
    assert!(!spirv_ops(&s.spirv).contains(&READ_CLOCK));
    assert!(s.interface.cbufs.contains(&0));
}

fn global_program() -> Program {
    let mut b = global_body();
    exit_and_halt(&mut b);
    relift_gpu_sm86::program::parse(&b)
}

/// LDG.E.64 and ATOMG.E.ADD.64.
fn global_body() -> Vec<u8> {
    let mut b = Vec::new();
    b.extend(word(
        0x181,
        1,
        &[
            (16, 8, 6),
            (24, 8, 4),
            (40, 24, 8),
            (72, 1, 1),
            (73, 3, 5),
            (81, 3, 7),
        ],
    ));
    b.extend(word(
        0x1a8,
        1,
        &[
            (16, 8, 8),
            (24, 8, 4),
            (32, 8, 2),
            (40, 24, 16),
            (72, 1, 1),
            (73, 3, 2),
            (81, 3, 7),
            (87, 4, 0),
        ],
    ));
    b
}

const ATOMIC_COMPARE_EXCHANGE: u32 = 230;
const ATOMIC_I_ADD: u32 = 234;
const CONVERT_U_TO_PTR: u32 = 120;
const BITCAST: u32 = 124;

#[test]
fn global_memory_without_device_addresses_uses_segments() {
    let p = global_program();
    let t = text_of(&p);
    assert!(
        t[0].starts_with("LDG.E") && t[1].contains("ATOMG.E.ADD"),
        "{t:?}"
    );
    let s = on(&p, HostProfile::lavapipe());
    assert_eq!(s.interface.host.global, GlobalPath::Bda);
    assert_eq!(s.interface.host.atomics64, Atomic64Path::None);
    assert!(s.interface.global_memory);
    let ops = spirv_ops(&s.spirv);
    assert!(ops.contains(&CONVERT_U_TO_PTR));
    assert!(ops.contains(&ATOMIC_I_ADD));
    let s = on(&p, HostProfile::minimal());
    assert_eq!(s.interface.host.global, GlobalPath::Segments { shift: 27 });
    assert_eq!(s.interface.host.atomics64, Atomic64Path::Locked);
    assert!(!s.interface.global_memory);
    let ops = spirv_ops(&s.spirv);
    assert!(!ops.contains(&CONVERT_U_TO_PTR));
    assert!(!ops.contains(&ATOMIC_I_ADD));
    assert!(ops.contains(&ATOMIC_COMPARE_EXCHANGE));
}

/// Whether a module declares the Int64 capability or a 64-bit integer.
fn uses_int64(words: &[u32]) -> bool {
    let mut k = 5;
    while k < words.len() {
        let op = words[k] & 0xffff;
        if (op == 17 && words[k + 1] == 11) || (op == 21 && words[k + 2] == 64) {
            return true;
        }
        k += ((words[k] >> 16) as usize).max(1);
    }
    false
}

/// Without `shaderInt64` guest addresses are word pairs and 64-bit
/// atomics and the clock are word arithmetic: global loads, 64-bit
/// atomics and SR_CLOCK translate with no 64-bit integer type, through
/// device addresses and through segments; double precision is rejected.
#[test]
fn hosts_without_int64_use_word_pairs() {
    let mut b = global_body();
    b.extend(word(0x805, 1, &[(16, 8, 10), (72, 8, 0x50)]));
    exit_and_halt(&mut b);
    let p = relift_gpu_sm86::program::parse(&b);
    for host in [HostProfile::adreno(), HostProfile::minimal()] {
        assert!(!host.int64);
        let s = on(&p, host.clone());
        assert!(!uses_int64(&s.spirv), "{}", host.name);
        assert_eq!(s.interface.host.atomics64, Atomic64Path::Locked);
    }
    let s = on(&p, HostProfile::adreno());
    assert!(spirv_ops(&s.spirv).contains(&BITCAST));
    assert!(!spirv_ops(&s.spirv).contains(&CONVERT_U_TO_PTR));
    assert!(uses_int64(&on(&p, HostProfile::nvidia()).spirv));
    let mut d = word(0x229, 1, &[(16, 8, 2), (24, 8, 4), (32, 8, 6)]).to_vec();
    exit_and_halt(&mut d);
    let p = relift_gpu_sm86::program::parse(&d);
    assert!(text_of(&p)[0].starts_with("DADD"), "{:?}", text_of(&p));
    let e = translate_with(
        &p,
        &Options {
            host: HostProfile::adreno(),
            ..Options::default()
        },
    );
    assert!(e.is_err_and(|e| e.0.contains("shaderInt64")));
}

const GROUP_NON_UNIFORM_ALL: u32 = 334;

/// The locked 64-bit atomic loop leaves only when every lane of the
/// subgroup is done where the stage has subgroups: Qualcomm's Adreno
/// driver otherwise hangs on it (lanes spin on a lock a lane of their own
/// subgroup took).
#[test]
fn locked_atomics_leave_the_loop_together() {
    let p = global_program();
    let s = on(&p, HostProfile::adreno());
    assert_eq!(s.interface.host.atomics64, Atomic64Path::Locked);
    assert!(spirv_ops(&s.spirv).contains(&GROUP_NON_UNIFORM_ALL));
    let none = HostProfile {
        warp_compute: relift_gpu_nv::translate::Warp::Absent,
        ..HostProfile::minimal()
    };
    let s = on(&p, none);
    assert_eq!(s.interface.host.atomics64, Atomic64Path::Locked);
    assert!(!spirv_ops(&s.spirv).contains(&GROUP_NON_UNIFORM_ALL));
}

fn text_of(p: &Program) -> Vec<String> {
    p.code
        .clone()
        .into_iter()
        .map(|d| d.map(|i| i.to_string()).unwrap_or_default())
        .collect()
}
