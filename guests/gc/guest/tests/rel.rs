//! Load-bias independent REL and DOL import discovery.
use relift_gc::program::{lift_rel, lift_rel_among, lift_wii, lift_with_rels};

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
/// A REL v1: `id`, its text section at 0x50, an optional data section after
/// it, and its import table (`imports`: target module id and records).
fn rel(id: u32, text: &[u32], data: usize, imports: &[(u32, Vec<u8>)]) -> Vec<u8> {
    let mut b = vec![0u8; 0x40];
    let put = |b: &mut Vec<u8>, at: usize, v: u32| b[at..at + 4].copy_from_slice(&v.to_be_bytes());
    let sections: usize = 0x40;
    b.resize(0x50, 0);
    let text_at = 0x50usize;
    for w in text {
        b.extend(w.to_be_bytes());
    }
    let data_at = b.len();
    b.resize(data_at + data, 0);
    let table = b.len();
    let records = table + 8 * imports.len();
    let mut at = records;
    let mut recs: Vec<u8> = Vec::new();
    for (to, r) in imports {
        b.extend(to.to_be_bytes());
        b.extend((at as u32).to_be_bytes());
        at += r.len();
        recs.extend(r);
    }
    b.extend(recs);
    for (o, v) in [
        (0, id),
        (0xc, 2 + u32::from(data != 0)),
        (0x10, sections as u32),
        (0x1c, 1),
        (0x24, records as u32),
        (0x28, table as u32),
        (0x2c, 8 * imports.len() as u32),
    ] {
        put(&mut b, o, v);
    }
    put(&mut b, sections + 8, text_at as u32 | 1);
    put(&mut b, sections + 12, 4 * text.len() as u32);
    if data != 0 {
        put(&mut b, sections + 16, data_at as u32);
        put(&mut b, sections + 20, data as u32);
    }
    b
}

/// A relocation record: offset from the last, type, section, addend.
fn record(offset: u16, kind: u8, section: u8, addend: u32) -> Vec<u8> {
    let mut r = offset.to_be_bytes().to_vec();
    r.extend([kind, section]);
    r.extend(addend.to_be_bytes());
    r
}

/// A function only another module reaches (NSMB Wii's d_basesNP calls into
/// d_en_bossNP, past zero padding no discovery seed gets over) is an entry
/// of the module that holds it.
#[test]
fn a_function_another_rel_imports_is_an_entry() {
    // Module 7: blr, padding, then `li r3,1; blr` at text offset 8.
    let seven = rel(7, &[0x4e80_0020, 0, 0x3860_0001, 0x4e80_0020], 0, &[]);
    // Module 8 holds module 7's function's address in its data (ADDR32).
    let records = [
        record(0, 202, 2, 0),
        record(0, 1, 1, 8),
        record(0, 203, 0, 0),
    ]
    .concat();
    let eight = rel(8, &[0x4e80_0020], 4, &[(7, records)]);
    let modules = [(7, seven.clone()), (8, eight)].into();
    let text = |l: relift_gc::program::Lifted| {
        l.output
            .files
            .iter()
            .map(|f| f.text.clone())
            .collect::<String>()
    };
    assert!(
        !text(lift_rel(&seven).expect("lift alone")).contains("gc_m7_00000058"),
        "alone, nothing names it"
    );
    let among = text(lift_rel_among(&seven, &modules).expect("lift among"));
    assert!(among.contains("gc_m7_00000058"), "module 8 imports it");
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
