use relift_cpu_arm32::decode::Profile;
use relift_guest::Frontend;
use relift_ir::{Block, Flow, Next, Op, Width};
use relift_wince::frontend::{
    CP_LOAD, CP_READ64, CP_STORE, CP_WRITE64, DSP_REASON, FPEXC_READ, OTHER_COPROC_REASON,
    TRAP_UNDEF, UNDEF_SITE, VFP_REASON,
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

fn lifted(p: &Program, at: u32, profile: Profile) -> Block {
    Wince::new(profile)
        .lift_at(&p.image, p.base, at, false)
        .expect("lifts")
}

fn takes_the_undefined_trap(b: &Block, at: u32, word: u32) {
    assert_eq!(b.exit.flow, Flow::Trap(TRAP_UNDEF));
    assert_eq!(b.exit.next, Next::Const(u64::from(at) + 4));
    let site = b.insts.iter().find_map(|i| match &i.op {
        Op::Intrinsic(c) if c.name == UNDEF_SITE => Some(c.args.clone()),
        _ => None,
    });
    let konst = |v: relift_ir::Value| match &b.insts[v.index()].op {
        Op::Const(k) => k.get(),
        _ => panic!("a constant"),
    };
    let args = site.expect("names its site");
    assert_eq!(konst(args[0]), u128::from(at));
    assert_eq!(konst(args[1]), u128::from(word));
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
fn vfp_words_need_the_v6k_profile_and_lift_on_it() {
    let p = program();
    assert_eq!(VFP_REASON, "VFP: needs the v6k profile");
    for at in [REFUSED + 0x14, REFUSED + 0x18] {
        for profile in [Profile::V4t, Profile::V5te] {
            assert_eq!(why(&p, at, profile), VFP_REASON, "{at:#x}");
        }
        assert_ne!(
            lifted(&p, at, Profile::V6k).exit.flow,
            Flow::Trap(TRAP_UNDEF)
        );
    }
}

#[test]
fn cdp_ldc_and_stc_on_the_system_coprocessors_take_the_undefined_trap() {
    let p = program();
    for profile in [Profile::V4t, Profile::V5te, Profile::V6k] {
        for at in [REFUSED + 8, REFUSED + 0xC, REFUSED + 0x10] {
            let word = fixtures::SYS[((at - 0x1_1000) / 4) as usize];
            takes_the_undefined_trap(&lifted(&p, at, profile), at, word);
        }
    }
    assert_eq!(why(&p, REFUSED + 0x1C, Profile::V5te), OTHER_COPROC_REASON);
}

#[test]
fn ldc_and_stc_on_the_debug_dtr_are_undefined_before_armv6_and_lift_on_it() {
    let ldc = 0xed90_5e00u32;
    let stc = 0xed81_5e00u32;
    for word in [ldc, stc] {
        let image = word.to_le_bytes();
        for profile in [Profile::V4t, Profile::V5te] {
            let b = Wince::new(profile)
                .lift_at(&image, 0x1000, 0x1000, false)
                .expect("lifts");
            takes_the_undefined_trap(&b, 0x1000, word);
        }
    }
    let fe = Wince::new(Profile::V6k);
    let call = |word: u32, name: &str| {
        let b = fe
            .lift_at(&word.to_le_bytes(), 0x1000, 0x1000, false)
            .expect("lifts on the ARM11");
        assert_ne!(b.exit.flow, Flow::Trap(TRAP_UNDEF));
        b.insts.iter().find_map(|i| match &i.op {
            Op::Intrinsic(c) if c.name == name => Some((c.args.len(), i.width)),
            _ => None,
        })
    };
    assert_eq!(call(ldc, CP_LOAD), Some((5, None)));
    assert_eq!(call(stc, CP_STORE), Some((4, Some(Width::W32))));
    let a = |s: &str| s.to_string();
    assert_eq!(
        fe.intrinsic(CP_LOAD, &[a("p"), a("d"), a("n"), a("x"), a("w")])
            .as_deref(),
        Some(
            "rl_wince_cp_load(c, (uint32_t)(p), (uint32_t)(d), (uint32_t)(n), (uint32_t)(x), (uint32_t)(w))"
        )
    );
    assert_eq!(
        fe.intrinsic(CP_STORE, &[a("p"), a("d"), a("n"), a("x")])
            .as_deref(),
        Some("rl_wince_cp_store(c, (uint32_t)(p), (uint32_t)(d), (uint32_t)(n), (uint32_t)(x))")
    );
    let long = 0xedd0_5e00u32.to_le_bytes();
    takes_the_undefined_trap(
        &fe.lift_at(&long, 0x1000, 0x1000, false).expect("lifts"),
        0x1000,
        0xedd0_5e00,
    );
}

#[test]
fn a_conditional_undefined_instruction_keeps_its_condition_check() {
    let word = 0x1e01_0f02u32;
    let image = word.to_le_bytes();
    let b = Wince::new(Profile::V5te)
        .lift_at(&image, 0x1000, 0x1000, false)
        .expect("lifts");
    takes_the_undefined_trap(&b, 0x1000, word);
    assert!(b.insts.iter().any(|i| matches!(i.op, Op::Guard(..))));
}

#[test]
fn the_undefined_trap_and_its_site_call_the_runtime() {
    let fe = Wince::new(Profile::V5te);
    assert_eq!(fe.trap(TRAP_UNDEF), "rl_wince_undefined(c, mem)");
    assert_eq!(fe.trap(3), "rl_wince_import(c, mem, 0x3u)");
    let a = |s: &str| s.to_string();
    assert_eq!(
        fe.intrinsic(UNDEF_SITE, &[a("p"), a("w")]).as_deref(),
        Some("rl_wince_undef_site(c, (uint32_t)(p), (uint32_t)(w))")
    );
    assert!(fe.intrinsic_list().iter().any(|s| s.name == UNDEF_SITE));
}

fn vfp_program() -> Program {
    Program::parse(&pe(&Spec::flat(&fixtures::VFP, &[]))).expect("a CE ARM program")
}

#[test]
fn an_unpinned_program_with_vfp_code_is_discovered_for_the_arm11() {
    let p = vfp_program();
    assert!(!p.pinned);
    let d = discover(&p);
    assert_eq!(d.profile, Profile::V6k);
    assert!(d.unlifted.is_empty(), "{:?}", d.unlifted);
    let pinned = vfp_program().with_profile(Profile::V5te);
    let d = discover(&pinned);
    assert_eq!(d.profile, Profile::V5te);
    assert!(d.unlifted.iter().any(|u| u.message == VFP_REASON));
    assert_eq!(discover(&program()).profile, Profile::V5te);
}

#[test]
fn fpexc_and_the_square_root_reach_the_runtime() {
    let fe = Wince::new(Profile::V6k);
    let image = 0xeef8_3a10u32.to_le_bytes();
    let b = fe.lift_at(&image, 0x1000, 0x1000, false).expect("lifts");
    assert!(
        b.insts
            .iter()
            .any(|i| matches!(&i.op, Op::Intrinsic(c) if c.name == FPEXC_READ))
    );
    assert_eq!(
        fe.intrinsic(FPEXC_READ, &[]).as_deref(),
        Some("rl_wince_fpexc_read(c)")
    );
    let reg = |_: relift_ir::Reg| String::new();
    assert_eq!(
        fe.fp(
            relift_ir::FpOp::Sqrt,
            Width::W64,
            Width::W64,
            &["x".to_string()],
            &reg
        )
        .as_deref(),
        Some("rl_wince_fsqrt64(x)")
    );
}

#[test]
fn the_emitted_c_of_the_vfp_program_passes_a_syntax_check() {
    let l = lift(&vfp_program());
    assert_eq!(l.found.profile, Profile::V6k);
    assert!(l.found.unlifted.is_empty(), "{:?}", l.found.unlifted);
    syntax_check(&l, "wincevfp");
}

#[test]
fn an_undefined_coprocessor_instruction_is_found_and_emitted_as_the_trap() {
    let p = Program::parse(&pe(&Spec::flat(&fixtures::UNDEF, &[]))).expect("a CE ARM program");
    let d = discover(&p);
    assert!(d.unlifted.is_empty(), "{:?}", d.unlifted);
    assert!(d.unresolved.is_empty(), "{:?}", d.unresolved);
    let l = lift(&p);
    let c: String = l.output.files.iter().map(|f| f.text.as_str()).collect();
    assert!(c.contains("rl_wince_undefined(c, mem)"));
    assert!(c.contains("rl_wince_undef_site(c,"));
    syntax_check(&l, "winceundef");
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
