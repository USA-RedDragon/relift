//! Load-bias independent REL and DOL import discovery.
use relift_gc::program::{lift_rel, lift_wii, lift_with_rels};

#[test]
fn dol_code_only_referenced_from_a_rel_is_an_entry() {
    let mut d = vec![0; 0x108];
    for (at, n) in [
        (0, 0x100u32),
        (0x48, 0x80003100),
        (0x90, 8),
        (0xe0, 0x80003100),
        (0x100, 0x48000000),
        (0x104, 0x4e800020),
    ] {
        d[at..at + 4].copy_from_slice(&n.to_be_bytes());
    }
    let mut b = FILE.to_vec();
    b[0x83] = 0;
    b[0x94..0x98].copy_from_slice(&0x80003104u32.to_be_bytes());
    let lifted = lift_with_rels(&d, &[(7, b)].into()).expect("disc lift");
    assert_eq!(lifted.functions, 2);
    let registry = lifted
        .output
        .files
        .iter()
        .find(|f| f.name == "rels.h")
        .unwrap();
    assert!(registry.text.contains("&rl_gc_m7_unit"));
}
const FILE: &[u8] = include_bytes!("../../formats/tests/prog/module.rel");
#[test]
fn rel_fp_trap_resumes_at_the_loaded_instruction() {
    let mut module = FILE.to_vec();
    // Replace the unrelocated addi with stfd f1, 16(r1). With MSR[FP]
    // clear, the SRR0 passed to the handler must not be a file offset.
    module[0x74..0x78].copy_from_slice(&0xd821_0010u32.to_be_bytes());
    let lifted = lift_rel(&module).expect("lift");
    let guard = lifted
        .output
        .files
        .iter()
        .flat_map(|file| file.text.lines())
        .find(|line| line.contains("rl_ppc_guard_trap(c, mem, 0x800u"))
        .expect("FP guard");
    assert!(guard.contains("RL_GC_REL_BASE + UINT64_C(0x74)"), "{guard}");
}

#[test]
fn emits_position_independent_module() {
    let m = lift_rel(FILE).expect("lift");
    assert!(m.failures.is_empty(), "{:?}", m.failures);
    let c = m
        .output
        .files
        .iter()
        .map(|f| f.text.as_str())
        .collect::<String>();
    assert!(c.contains("rl_gc_m7_unit"));
    assert!(c.contains("gc_m7_0000006c"));
    assert!(c.contains("rl_gc_m7_base"));
    assert!(c.contains("rl_gc_rel_imm"));
    assert!(c.contains("switch (c->pc - RL_GC_REL_BASE)"));
}

#[test]
fn a_wii_dol_lifts_with_the_broadway_profile() {
    let mut d = vec![0; 0x108];
    for (at, n) in [
        (0, 0x100u32),
        (0x48, 0x80003100),
        (0x90, 8),
        (0xe0, 0x80003100),
        (0x100, 0x48000000),
        (0x104, 0x4e800020),
    ] {
        d[at..at + 4].copy_from_slice(&n.to_be_bytes());
    }
    let lifted = lift_wii(&d).expect("wii dol");
    assert_eq!(lifted.functions, 1);
}
