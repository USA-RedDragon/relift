//! Branch target identification (FEAT_BTI) as the lifter gives it: every indirect branch of a CPU that has it checks
//! its target through `BTI_FAULT` with the branch kind that sets `BTYPE` (`BR` through x16 or x17 gives 0b01, another
//! `BR` 0b11 in a guarded page and 0b01 elsewhere, `BLR` 0b10, `RET` 0b00 and checks nothing), the check leaves the
//! block for `SLOW_BTI` when it fires, and the hints that carry the target side lift. Which instructions accept which
//! `BTYPE` is `rl_bti_accepts` in the runtime (`runtime/cpus/arm64/tests`).

use relift_cpu_arm64::cpu::{Cpu, Va};
use relift_cpu_arm64::decode::{Feature, Features};
use relift_cpu_arm64::lift::sail::SLOW_BTI;
use relift_cpu_arm64::lift::system::{BTI_BLR, BTI_BR, BTI_BR_X16, BTI_FAULT};
use relift_cpu_arm64::lift::{LiftError, lift};
use relift_cpu_arm64::regs;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};
use relift_ir::{Flow, Next, Op};

const PC: u64 = 0x4000;

fn bti_cpu() -> Cpu {
    Cpu::new(Features::CORTEX_A78C.with(Feature::BTI), Va::BITS39)
}

const BR_X1: u32 = 0xd61f_0020;
const BR_X16: u32 = 0xd61f_0200;
const BR_X17: u32 = 0xd61f_0220;
const BLR_X1: u32 = 0xd63f_0020;
const RET: u32 = 0xd65f_03c0;
const BRAAZ_X1: u32 = 0xd61f_083f;
const BLRAAZ_X1: u32 = 0xd63f_083f;
const PACIASP: u32 = 0xd503_233f;
const AUTIASP: u32 = 0xd503_23bf;
const BTI_C: u32 = 0xd503_245f;

/// An intrinsic that answers `BTI_FAULT` with `fault` and keeps what it was asked.
struct Check {
    fault: u128,
    asked: Vec<Vec<u128>>,
}

impl Intrinsics for Check {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        match name {
            BTI_FAULT => {
                self.asked.push(args.to_vec());
                Ok(self.fault)
            }
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

fn run(cpu: &Cpu, word: u32, fault: u128) -> (Flow, Next, Vec<Vec<u128>>, u64) {
    let b = lift(word, PC, cpu).expect("lifts");
    let mut s = State::new(regs::regs().len());
    for n in [1u32, 16, 17] {
        s.regs[regs::x(n).index()] = 0x9000 + u128::from(n);
    }
    s.regs[regs::x(30).index()] = 0x1234;
    let mut m = FlatMemory {
        base: PC,
        bytes: vec![0; 16],
    };
    let mut c = Check {
        fault,
        asked: Vec::new(),
    };
    let o = interp::run(&b, &mut s, &mut m, &mut c).expect("runs");
    (
        o.flow,
        b.exit.next,
        c.asked,
        s.regs[regs::x(30).index()] as u64,
    )
}

fn checks(word: u32) -> usize {
    let b = lift(word, PC, &bti_cpu()).expect("lifts");
    b.insts
        .iter()
        .filter(|i| matches!(&i.op, Op::Intrinsic(c) if c.name == BTI_FAULT))
        .count()
}

#[test]
fn an_indirect_branch_asks_for_the_target_check_with_the_kind_that_sets_btype() {
    let cases = [
        (BR_X1, BTI_BR, 0x9001),
        (BR_X16, BTI_BR_X16, 0x9010),
        (BR_X17, BTI_BR_X16, 0x9011),
        (BLR_X1, BTI_BLR, 0x9001),
    ];
    for (word, kind, target) in cases {
        let (flow, _, asked, _) = run(&bti_cpu(), word, 0);
        assert_ne!(flow, Flow::Trap(SLOW_BTI), "{word:#x}");
        assert_eq!(asked, vec![vec![u128::from(PC), target, kind]], "{word:#x}");
    }
}

#[test]
fn a_target_the_runtime_refuses_leaves_the_block_for_the_branch_target_exception() {
    for word in [BR_X1, BR_X16, BLR_X1] {
        let (flow, _, asked, x30) = run(&bti_cpu(), word, 1);
        assert_eq!(flow, Flow::Trap(SLOW_BTI), "{word:#x}");
        assert_eq!(asked.len(), 1);
        assert_eq!(
            x30, 0x1234,
            "the link register is not written before the check"
        );
    }
}

#[test]
fn ret_sets_btype_zero_and_checks_nothing() {
    assert_eq!(checks(RET), 0);
    let (flow, _, asked, _) = run(&bti_cpu(), RET, 1);
    assert_ne!(flow, Flow::Trap(SLOW_BTI));
    assert!(asked.is_empty());
}

#[test]
fn a_cpu_without_bti_checks_no_branch() {
    let plain = Cpu::new(Features::CORTEX_A78C, Va::BITS39);
    for word in [BR_X1, BR_X16, BLR_X1, RET] {
        let b = lift(word, PC, &plain).expect("lifts");
        assert!(
            b.insts
                .iter()
                .all(|i| !matches!(&i.op, Op::Intrinsic(c) if c.name == BTI_FAULT)),
            "{word:#x}"
        );
    }
}

#[test]
fn the_authenticating_branches_check_the_authenticated_target() {
    assert_eq!(checks(BRAAZ_X1), 1);
    assert_eq!(checks(BLRAAZ_X1), 1);
    let (_, _, asked, _) = run(&bti_cpu(), BLRAAZ_X1, 0);
    assert_eq!(asked[0][2], BTI_BLR);
}

#[test]
fn the_hints_of_the_target_side_lift_on_a_cpu_with_bti() {
    for word in [
        PACIASP,
        AUTIASP,
        BTI_C,
        0xd503_249f,
        0xd503_24df,
        0xd503_241f,
    ] {
        match lift(word, PC, &bti_cpu()) {
            Ok(_) => {}
            Err(LiftError::Unsupported(e)) => {
                panic!("{word:#x}: {} has no lifter on a CPU with BTI", e.name())
            }
            Err(e) => panic!("{word:#x}: {e}"),
        }
    }
}
