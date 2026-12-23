//! Instructions that raise the undefined-instruction exception at EL0 on the
//! Switch's Cortex-A57 under Horizon, and the ones that must keep working.

use relift_cpu_arm64::cpu::{Cpu, Va};
use relift_cpu_arm64::decode::{Encoding, Features};
use relift_cpu_arm64::lift::{LiftError, lift, supported, system};
use relift_ir::{Flow, Next, Op};

const PC: u64 = 0x4000;

const A57: Cpu = Cpu::new(Features::CORTEX_A57, Va::BITS39);
const ALL: Cpu = Cpu::new(Features::ALL, Va::BITS39);

fn intrinsics(b: &relift_ir::Block) -> Vec<&'static str> {
    b.insts
        .iter()
        .filter_map(|i| match &i.op {
            Op::Intrinsic(c) => Some(c.name),
            _ => None,
        })
        .collect()
}

fn assert_undefined(cpu: &Cpu, word: u32) {
    let b = lift(word, PC, cpu).unwrap_or_else(|e| panic!("{word:#010x}: {e}"));
    assert_eq!(b.exit.flow, Flow::Trap(system::TRAP_UNDEF), "{word:#010x}");
    assert_eq!(b.exit.next, Next::Const(PC), "{word:#010x}");
    assert_eq!(intrinsics(&b), [system::SVC_SITE], "{word:#010x}");
}

#[test]
fn udf_traps() {
    for word in [0x0000_0000, 0x0000_ffff, 0x0000_1234] {
        assert_undefined(&A57, word);
    }
}

#[test]
fn exception_generating_instructions_trap_at_el0() {
    for (name, word) in [
        ("hvc #1", 0xd400_0022u32),
        ("smc #1", 0xd400_0023),
        ("hlt #1", 0xd440_0020),
        ("dcps1", 0xd4a0_0001),
        ("dcps2", 0xd4a0_0002),
        ("dcps3", 0xd4a0_0003),
    ] {
        let _ = name;
        assert_undefined(&A57, word);
    }
}

#[test]
fn eret_drps_and_sysl_trap_at_el0() {
    assert_undefined(&A57, 0xd69f_03e0);
    assert_undefined(&A57, 0xd6bf_03e0);
    for word in [0xd528_0000u32, 0xd52b_7a21, 0xd52b_f801] {
        assert_undefined(&A57, word);
    }
}

#[test]
fn wfi_waits_like_wfe_because_horizon_leaves_ntwi_set() {
    let b = lift(0xd503_207f, PC, &A57).expect("lifts");
    assert_eq!(b.exit.flow, Flow::Jump);
    assert_eq!(b.exit.next, Next::Const(PC + 4));
    assert_eq!(intrinsics(&b), [system::WFE]);
}

#[test]
fn msr_immediate_forms_el0_may_not_write_trap() {
    for (name, word) in [
        ("daifset", 0xd503_42dfu32),
        ("daifclr", 0xd503_42ff),
        ("spsel", 0xd500_41bf),
        ("pan", 0xd500_419f),
        ("uao", 0xd500_417f),
    ] {
        let _ = name;
        assert_undefined(&A57, word);
        assert_undefined(&ALL, word);
    }
}

#[test]
fn msr_immediate_forms_whose_feature_is_missing_trap() {
    for word in [0xd503_415fu32, 0xd503_413f, 0xd503_419f] {
        assert_undefined(&A57, word);
    }
}

#[test]
fn msr_immediate_forms_el0_may_write_are_not_trapped_when_present() {
    let dit = lift(0xd503_415f, PC, &ALL).expect("dit lifts");
    assert_eq!(dit.exit.flow, Flow::Jump);
    for word in [0xd503_413fu32, 0xd503_419f] {
        let r = lift(word, PC, &ALL);
        assert_eq!(
            r.err(),
            Some(LiftError::Unsupported(Encoding::MSR_SI_pstate)),
            "{word:#010x}: legal at EL0 with its feature, so never a trap"
        );
    }
}

#[test]
fn every_encoding_here_counts_as_lifted() {
    let lifted: Vec<Encoding> = supported().collect();
    for e in [
        Encoding::UDF_only_perm_undef,
        Encoding::HVC_EX_exception,
        Encoding::SMC_EX_exception,
        Encoding::HLT_EX_exception,
        Encoding::DCPS1_DC_exception,
        Encoding::DCPS2_DC_exception,
        Encoding::DCPS3_DC_exception,
        Encoding::WFI_HI_hints,
        Encoding::MSR_SI_pstate,
        Encoding::SYSL_RC_systeminstrs,
        Encoding::ERET_64E_branch_reg,
        Encoding::DRPS_64E_branch_reg,
    ] {
        assert!(lifted.contains(&e), "{}", e.name());
    }
}
