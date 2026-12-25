use relift_cpu_arm32::decode::Profile;
use relift_guest::Frontend;
use relift_ir::{Op, Width};
use relift_wince::frontend::{
    CDP_REASON, CP_READ64, CP_WRITE64, DSP_REASON, LDC_REASON, OTHER_COPROC_REASON, VFP_REASON,
};
use relift_wince::{Program, Wince, discover, lift};

use crate::common::*;
use crate::fixtures;
use crate::lift::syntax_check;

const REFUSED: u32 = 0x1_1040;

fn program() -> Program {
    Program::parse(&pe(&Spec::flat(&fixtures::SYS, &[]))).expect("a CE ARM program")
}

fn emitted(p: &Program) -> String {
    lift(p)
        .output
        .files
        .iter()
        .map(|f| f.text.as_str())
        .collect()
}

fn why(p: &Program, at: u32, profile: Profile) -> String {
    Wince::new(profile)
        .lift_at(&p.image, p.base, at, false)
        .expect_err("does not lift")
        .message
}

#[test]
fn the_p14_and_p15_transfers_discover_and_lift_without_a_miss() {
    let p = program();
    let d = discover(&p);
    assert!(d.unlifted.is_empty(), "{:?}", d.unlifted);
    assert!(d.unresolved.is_empty(), "{:?}", d.unresolved);
    assert_eq!(d.instructions, 8);
    assert_eq!(lift(&p).output.undefined, 0);
}

#[test]
fn mrc_and_mcr_on_p14_and_p15_call_the_runtime_with_constant_fields() {
    let c = emitted(&program());
    let args = |v: &[u32]| {
        v.iter()
            .map(|x| format!("(uint32_t)(UINT32_C({x:#x}))"))
            .collect::<Vec<_>>()
            .join(", ")
    };
    for call in [
        format!("rl_wince_cp_read(c, {})", args(&[15, 0, 0, 0, 0])),
        format!(
            "rl_wince_cp_write(c, {}, (uint32_t)(r0))",
            args(&[15, 0, 7, 10, 4])
        ),
        format!(
            "rl_wince_cp_write(c, {}, (uint32_t)(r0))",
            args(&[15, 0, 7, 5, 0])
        ),
        format!("rl_wince_cp_read(c, {})", args(&[14, 0, 1, 0, 0])),
        format!(
            "rl_wince_cp_write(c, {}, (uint32_t)(r1))",
            args(&[14, 0, 2, 0, 0])
        ),
        format!("rl_wince_cp_read(c, {})", args(&[15, 0, 1, 0, 0])),
        format!(
            "rl_wince_cp_write(c, {}, (uint32_t)(r2))",
            args(&[15, 0, 8, 7, 0])
        ),
    ] {
        assert!(c.contains(&call), "{call}");
    }
    assert!(!c.contains("arm.cp_"));
}

#[test]
fn the_emitted_c_with_the_coprocessor_calls_passes_a_syntax_check() {
    syntax_check(&lift(&program()), "wincecp");
}

#[test]
fn the_dsp_and_iwmmxt_words_are_unlifted_with_the_xscale_reason() {
    let p = program();
    assert_eq!(DSP_REASON, "iWMMXt/XScale DSP: needs the xscale profile");
    for at in [REFUSED, REFUSED + 4] {
        for profile in [Profile::V4t, Profile::V5te] {
            assert_eq!(why(&p, at, profile), DSP_REASON, "{at:#x}");
        }
    }
}

#[test]
fn vfp_words_are_unlifted_with_the_v6k_reason() {
    let p = program();
    assert_eq!(VFP_REASON, "VFP: needs the v6k profile");
    for at in [REFUSED + 0x14, REFUSED + 0x18] {
        for profile in [Profile::V5te, Profile::V6k] {
            assert_eq!(why(&p, at, profile), VFP_REASON, "{at:#x}");
        }
    }
}

#[test]
fn data_operations_and_memory_transfers_on_the_system_coprocessors_do_not_exist() {
    let p = program();
    assert_eq!(why(&p, REFUSED + 8, Profile::V5te), LDC_REASON);
    assert_eq!(why(&p, REFUSED + 0xC, Profile::V5te), LDC_REASON);
    assert_eq!(why(&p, REFUSED + 0x10, Profile::V5te), CDP_REASON);
    assert_eq!(why(&p, REFUSED + 0x1C, Profile::V5te), OTHER_COPROC_REASON);
}

#[test]
fn register_pair_transfers_lift_where_the_profile_decodes_them() {
    let fe = Wince::new(Profile::V6k);
    let mut image = Vec::new();
    for w in [0xec41_0f02u32, 0xec51_0f02] {
        image.extend_from_slice(&w.to_le_bytes());
    }
    let write = fe.lift_at(&image, 0x1000, 0x1000, false).expect("lifts");
    let read = fe.lift_at(&image, 0x1000, 0x1004, false).expect("lifts");
    let call = |b: &relift_ir::Block, name: &str| {
        b.insts.iter().find_map(|i| match &i.op {
            Op::Intrinsic(c) if c.name == name => Some((c.args.len(), i.width)),
            _ => None,
        })
    };
    assert_eq!(call(&write, CP_WRITE64), Some((4, None)));
    assert_eq!(call(&read, CP_READ64), Some((3, Some(Width::W64))));
    let a = |s: &str| s.to_string();
    assert_eq!(
        fe.intrinsic(CP_WRITE64, &[a("p"), a("o"), a("m"), a("v")])
            .as_deref(),
        Some("rl_wince_cp_write64(c, (uint32_t)(p), (uint32_t)(o), (uint32_t)(m), (uint64_t)(v))")
    );
    assert_eq!(
        fe.intrinsic(CP_READ64, &[a("p"), a("o"), a("m")])
            .as_deref(),
        Some("rl_wince_cp_read64(c, (uint32_t)(p), (uint32_t)(o), (uint32_t)(m))")
    );
    assert!(fe.intrinsic_list().iter().any(|s| s.name == CP_READ64));
}
