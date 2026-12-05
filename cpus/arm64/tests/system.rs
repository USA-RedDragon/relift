//! Tests of the hand-written system lifters, run in the `relift-ir`
//! interpreter where they have no intrinsic.

use relift_cpu_arm64::cpu::{Cpu, Va};
use relift_cpu_arm64::decode::{Feature, Features};
use relift_cpu_arm64::lift::{LiftError, lift, system};
use relift_cpu_arm64::regs::{self, C, N, TPIDR_EL0, TPIDRRO_EL0, V, Z};
use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};
use relift_ir::{Flow, Next, Op};

const ALL: Cpu = Cpu::new(Features::ALL, Va::BITS39);

const PC: u64 = 0x4000;

fn run(word: u32, s: &mut State) -> u64 {
    let b = lift(word, PC, &ALL).expect("lifts");
    let mut m = FlatMemory {
        base: PC,
        bytes: (0..=255u8).cycle().take(0x1000).collect(),
    };
    interp::run(&b, s, &mut m, &mut NoIntrinsics)
        .expect("runs")
        .next
}

fn mrs(sysreg: u32, rt: u32) -> u32 {
    0xd530_0000 | (sysreg << 5) | rt
}

fn msr(sysreg: u32, rt: u32) -> u32 {
    0xd510_0000 | (sysreg << 5) | rt
}

/// The 15-bit `o0:op1:CRn:CRm:op2` field of a system register.
const fn sysreg(op0: u32, op1: u32, crn: u32, crm: u32, op2: u32) -> u32 {
    ((op0 & 1) << 14) | (op1 << 11) | (crn << 7) | (crm << 3) | op2
}

const TPIDRRO_ENC: u32 = sysreg(3, 3, 13, 0, 3);
const TPIDR_ENC: u32 = sysreg(3, 3, 13, 0, 2);
const NZCV_ENC: u32 = sysreg(3, 3, 4, 2, 0);

#[test]
fn svc_is_a_trap_that_resumes_after_it() {
    let b = lift(0xd400_0001 | (0x27 << 5), PC, &ALL).expect("lifts");
    assert_eq!(b.exit.flow, Flow::Trap(0x27));
    assert_eq!(b.exit.next, Next::Const(PC + 4));
}

#[test]
fn brk_is_a_breakpoint_trap() {
    let b = lift(0xd420_0000 | (1000 << 5), PC, &ALL).expect("lifts");
    assert_eq!(b.exit.flow, Flow::Trap(0x1_0000 | 1000));
    assert_eq!(b.exit.next, Next::Const(PC + 4));
}

#[test]
fn mrs_reads_the_thread_pointers() {
    let mut s = State::new(regs::regs().len());
    s.regs[TPIDRRO_EL0.index()] = 0x1234_5000;
    s.regs[TPIDR_EL0.index()] = 0x99;
    run(mrs(TPIDRRO_ENC, 3), &mut s);
    assert_eq!(s.regs[regs::x(3).index()], 0x1234_5000);
    run(mrs(TPIDR_ENC, 4), &mut s);
    assert_eq!(s.regs[regs::x(4).index()], 0x99);
}

#[test]
fn msr_tpidrro_is_undefined() {
    assert!(lift(msr(TPIDRRO_ENC, 0), PC, &ALL).is_err());
}

#[test]
fn nzcv_round_trips_through_x() {
    let mut s = State::new(regs::regs().len());
    s.regs[regs::x(1).index()] = 0xa000_0000;
    run(msr(NZCV_ENC, 1), &mut s);
    assert_eq!([N, Z, C, V].map(|r| s.regs[r.index()]), [1, 0, 1, 0]);
    run(mrs(NZCV_ENC, 2), &mut s);
    assert_eq!(s.regs[regs::x(2).index()], 0xa000_0000);
}

/// FEAT_AFP's FPCR bits AH (1), FIZ (0) and NEP (2) are RES0 on every CPU
/// relift lifts for, the broadest included: a write keeps them clear, so
/// the host FPCR the runtime copies from the guest's never holds them, and
/// the inline scalar FP of arm64 hosts (the host's own instruction,
/// `RL_FP_HOST_INSN`) computes without them as the guest's CPU does. A CPU
/// that has the feature needs them modeled first, and this test then fails.
#[test]
fn fpcr_afp_bits_stay_clear_on_every_cpu() {
    const FPCR_ENC: u32 = sysreg(3, 3, 4, 4, 0);
    for f in [Features::CORTEX_A57, Features::CORTEX_A78C, Features::ALL] {
        let cpu = Cpu::new(f, Va::BITS39);
        let mut s = State::new(regs::regs().len());
        s.regs[regs::x(1).index()] = 0x07c8_0007;
        for word in [msr(FPCR_ENC, 1), mrs(FPCR_ENC, 2)] {
            let b = lift(word, PC, &cpu).expect("lifts");
            let mut m = FlatMemory {
                base: PC,
                bytes: vec![0; 0x1000],
            };
            interp::run(&b, &mut s, &mut m, &mut system::InterpIntrinsics).expect("runs");
        }
        assert_eq!(s.regs[regs::x(2).index()], 0x07c8_0000, "{f:?}");
    }
}

#[test]
fn hints_without_the_feature_are_nops() {
    let no_pac = Features::ALL.without(Feature::PAuth);
    for w in [0xd503_245f, 0xd503_251f, 0xd503_20ff] {
        let b = lift(w, PC, &Cpu::new(no_pac, Va::BITS39)).expect("lifts");
        assert!(b.insts.is_empty(), "{w:#x}");
        assert_eq!(b.exit.next, Next::Const(PC + 4));
    }
    let b = lift(0xd503_20ff, PC, &ALL).expect("lifts");
    assert!(!b.insts.is_empty());
}

/// CSDB, the consumption of speculative data barrier, only limits what a
/// CPU may speculate, so it has no effect a program can observe.
#[test]
fn csdb_lifts_to_nothing_on_every_cpu() {
    for cpu in [Cpu::new(Features::CORTEX_A57, Va::BITS39), ALL] {
        let b = lift(0xd503_229f, PC, &cpu).expect("lifts");
        assert!(b.insts.is_empty());
        assert_eq!(b.exit.next, Next::Const(PC + 4));
    }
}

#[test]
fn on_the_cortex_a57_pac_hints_are_nops_and_other_pac_forms_undefined() {
    let a57 = Cpu::new(Features::CORTEX_A57, Va::BITS39);
    for w in [
        0xd503_233f,
        0xd503_237f,
        0xd503_23bf,
        0xd503_23ff,
        0xd503_231f,
        0xd503_235f,
        0xd503_239f,
        0xd503_23df,
        0xd503_211f,
        0xd503_215f,
        0xd503_219f,
        0xd503_21df,
        0xd503_20ff,
    ] {
        let b = lift(w, PC, &a57).expect("lifts");
        assert!(b.insts.is_empty(), "{w:#x}");
        assert_eq!(b.exit.next, Next::Const(PC + 4), "{w:#x}");
    }
    for w in [
        0xd65f_0bff,
        0xd65f_0fff,
        0xdac1_0041,
        0xdac1_0441,
        0xdac1_1041,
        0xdac1_1441,
        0xdac1_43e1,
        0xd71f_0822,
        0xd73f_0c22,
        0xd61f_083f,
        0xd63f_0c3f,
        0xf820_1441,
        0xf8ff_ec41,
        0x9ac3_3041,
    ] {
        assert!(
            matches!(lift(w, PC, &a57), Err(LiftError::Unallocated(_))),
            "{w:#x}"
        );
    }
}

#[test]
fn pointer_authentication_lifts_only_for_the_template_address_layout() {
    let a78c = |va| Cpu::new(Features::CORTEX_A78C, va);
    for w in [0xd503_237f, 0xd503_23ff, 0xd65f_0fff, 0xdac1_43e0] {
        assert!(lift(w, PC, &a78c(Va::BITS39)).is_ok(), "{w:#x}");
        for va in [
            Va {
                bits: 48,
                tbi: false,
                tbid: false,
            },
            Va {
                bits: 39,
                tbi: true,
                tbid: false,
            },
        ] {
            assert!(
                matches!(lift(w, PC, &a78c(va)), Err(LiftError::Layout { have, .. }) if have == va),
                "{w:#x} {va:?}"
            );
        }
    }
    assert!(
        lift(
            0xd503_237f,
            PC,
            &Cpu::new(
                Features::CORTEX_A57,
                Va {
                    bits: 48,
                    tbi: true,
                    tbid: false,
                }
            )
        )
        .is_ok()
    );
    assert_eq!(Va::BITS39.tcr_el1(), 25 | (25 << 16));
    assert_eq!(
        Va {
            bits: 48,
            tbi: true,
            tbid: false,
        }
        .tcr_el1(),
        16 | (16 << 16) | (3 << 37)
    );
    assert_eq!(
        Va::BITS47_TBID.tcr_el1(),
        17 | (17 << 16) | (3 << 37) | (3 << 51)
    );
}

#[test]
fn counter_reads_are_intrinsics() {
    let b = lift(mrs(sysreg(3, 3, 14, 0, 1), 0), PC, &ALL).expect("lifts");
    assert!(
        b.insts
            .iter()
            .any(|i| i.op == Op::intrinsic(system::CNTPCT, Vec::new()))
    );
}

const DIT_ENC: u32 = sysreg(3, 3, 4, 2, 5);

/// `MSR DIT, #imm`: op1 3, CRm the bit, op2 2.
fn msr_dit_imm(on: u32) -> u32 {
    0xd500_401f | (3 << 16) | (on << 8) | (2 << 5)
}

#[test]
fn dit_round_trips_on_a_cpu_with_feat_dit() {
    let m2 = Cpu::new(Features::APPLE_M2, Va::BITS39);
    let mut s = State::new(regs::regs().len());
    let step = |word: u32, s: &mut State| {
        let b = lift(word, PC, &m2).expect("lifts");
        let mut m = FlatMemory {
            base: PC,
            bytes: vec![0; 16],
        };
        interp::run(&b, s, &mut m, &mut NoIntrinsics).expect("runs");
    };
    step(mrs(DIT_ENC, 9), &mut s);
    assert_eq!(s.regs[regs::x(9).index()], 0);
    step(msr_dit_imm(1), &mut s);
    assert_eq!(s.regs[regs::DIT.index()], 1);
    step(mrs(DIT_ENC, 9), &mut s);
    assert_eq!(s.regs[regs::x(9).index()], 1 << 24);
    s.regs[regs::x(2).index()] = !(1u128 << 24) & u128::from(u64::MAX);
    step(msr(DIT_ENC, 2), &mut s);
    assert_eq!(s.regs[regs::DIT.index()], 0);
    s.regs[regs::x(2).index()] = 1 << 24;
    step(msr(DIT_ENC, 2), &mut s);
    step(mrs(DIT_ENC, 3), &mut s);
    assert_eq!(s.regs[regs::x(3).index()], 1 << 24);
    step(msr_dit_imm(0), &mut s);
    assert_eq!(s.regs[regs::DIT.index()], 0);
}

#[test]
fn dit_does_not_lift_without_feat_dit() {
    let a57 = Cpu::new(Features::CORTEX_A57, Va::BITS39);
    assert!(lift(mrs(DIT_ENC, 9), PC, &a57).is_err());
    assert!(lift(msr(DIT_ENC, 9), PC, &a57).is_err());
}
