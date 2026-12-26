//! The code map of a module's executable pages over real frontends.

use std::collections::BTreeSet;

use relift_analyze::Outline;
use relift_analyze::total::{Census, CodeMap, code_map, code_map_c, exec_range, superset};
use relift_cpu_arm64::frontend::Arm64;
use relift_guest::Module;
use relift_guest::{Root, RootKind, Section, SectionKind};

const BASE: u64 = 0x8000_0000;
const RET: u32 = 0xD65F_03C0;
const NOP: u32 = 0xD503_201F;
const MOVZ: u32 = 0xD280_0020;

fn module(words: &[u32]) -> Module {
    let image: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
    Module {
        name: "m".into(),
        base: BASE,
        sections: vec![Section {
            addr: BASE,
            size: image.len() as u64,
            kind: SectionKind::Code,
        }],
        image,
        roots: vec![Root {
            addr: BASE,
            kind: RootKind::Entry,
            name: None,
        }],
        pads: Vec::new(),
        entry_regs: Default::default(),
    }
}

fn cpu() -> Arm64 {
    Arm64 {
        cpu: relift_cpu_arm64::cpu::Cpu::new(
            relift_switch::cpu::Console::Switch.features(),
            relift_cpu_arm64::cpu::Va::BITS39,
        ),
    }
}

#[test]
fn a_superset_function_that_reaches_covered_code_leaves_it_instead_of_copying_it() {
    const B_BACK_8: u32 = 0x17ff_fffe;
    let m = module(&[MOVZ, MOVZ, RET, MOVZ, B_BACK_8]);
    let cpu = cpu();
    let hot = relift_analyze::outline_with(&cpu, &m, &mut |_| {});
    let hot_pcs: BTreeSet<u64> = hot.functions.values().flat_map(|o| o.pcs()).collect();
    assert_eq!(hot_pcs, BTreeSet::from([BASE, BASE + 4, BASE + 8]));
    let s = superset(&cpu, &m, &hot);
    let entries: Vec<u64> = s.layout.functions.keys().map(|e| e - BASE).collect();
    assert_eq!(entries, vec![0xc]);
    let pcs: Vec<u64> = s.layout.functions[&(BASE + 0xc)]
        .pcs()
        .map(|p| p - BASE)
        .collect();
    assert_eq!(pcs, vec![0xc, 0x10]);
    let cold: Vec<&Outline> = hot
        .functions
        .values()
        .chain(s.layout.functions.values())
        .collect();
    code_map(&cpu, &m, &BTreeSet::from([BASE]), &cold).expect("total");
}

#[test]
fn a_superset_function_that_computes_an_address_inside_covered_code_gets_an_entry_there() {
    const ADR_X0_BACK_8: u32 = 0x10ff_ffc0;
    const BR_X0: u32 = 0xd61f_0000;
    let m = module(&[MOVZ, MOVZ, RET, ADR_X0_BACK_8, BR_X0]);
    let cpu = cpu();
    let hot = relift_analyze::outline_with(&cpu, &m, &mut |_| {});
    let hot_pcs: BTreeSet<u64> = hot.functions.values().flat_map(|o| o.pcs()).collect();
    assert_eq!(hot_pcs, BTreeSet::from([BASE, BASE + 4, BASE + 8]));
    let s = superset(&cpu, &m, &hot);
    let entries: Vec<u64> = s.layout.functions.keys().map(|e| e - BASE).collect();
    assert_eq!(entries, vec![4, 0xc]);
    let inner: Vec<u64> = s.layout.functions[&(BASE + 4)]
        .pcs()
        .map(|p| p - BASE)
        .collect();
    assert_eq!(inner, vec![4], "it leaves for the covered word after it");
    let cold: Vec<&Outline> = hot
        .functions
        .values()
        .chain(s.layout.functions.values())
        .collect();
    code_map(&cpu, &m, &BTreeSet::from([BASE]), &cold).expect("total");
}

#[test]
fn superset_roots_cover_every_instruction_discovery_left() {
    let m = module(&[RET, 0, MOVZ, MOVZ, RET, NOP, MOVZ, RET, 0xFFFF_FFFF]);
    let cpu = cpu();
    let hot = relift_analyze::outline_with(&cpu, &m, &mut |_| {});
    assert_eq!(hot.functions.len(), 1);
    let s = superset(&cpu, &m, &hot);
    let entries: Vec<u64> = s.layout.functions.keys().map(|e| e - BASE).collect();
    assert_eq!(entries, vec![8, 0x18]);
    assert_eq!(s.roots, 2);
    let cold: Vec<&Outline> = hot
        .functions
        .values()
        .chain(s.layout.functions.values())
        .collect();
    let map = code_map(&cpu, &m, &BTreeSet::from([BASE]), &cold).expect("total");
    let c = map.census;
    assert_eq!(c.words, 1024);
    assert_eq!((c.hot, c.cold, c.pad), (1, 5, 1));
    assert_eq!(c.zero + c.pad + c.undecodable + c.hot + c.cold, c.words);
    assert_eq!(map.bits[0], 1 | 2 << 4 | 2 << 6);
    assert_eq!(map.bits[1], 2 | 2 << 4 | 2 << 6);
    let only_hot: Vec<&Outline> = hot.functions.values().collect();
    let e = code_map(&cpu, &m, &BTreeSet::from([BASE]), &only_hot).expect_err("open");
    assert!(
        e.contains(
            "5 words that hold an instruction have no entry, the first at 0x80000008 (m+0x8)"
        ),
        "{e}"
    );
}

#[test]
fn a_partial_first_code_page_does_not_extend_the_last_page() {
    for offset in [0x188, 0xffc] {
        let mut m = module(&[MOVZ, RET]);
        m.base += offset;
        m.sections[0].addr = m.base;
        m.roots[0].addr = m.base;
        let cpu = cpu();
        let layout = relift_analyze::outline_with(&cpu, &m, &mut |_| {});
        let cold: Vec<_> = layout.functions.values().collect();
        let map = code_map(&cpu, &m, &BTreeSet::from([m.base]), &cold).expect("total");
        let (_, hi) = exec_range(&m).expect("code");
        assert_eq!(map.lo + map.bits.len() as u64 * 16, hi);
        assert_eq!(map.lo, BASE);
        for i in 0..map.bits.len() * 4 {
            let pc = map.lo + i as u64 * 4;
            let class = (map.bits[i / 4] >> (2 * (i % 4))) & 3;
            let expected = u8::from(pc == m.base) + 2 * u8::from(pc == m.base + 4);
            assert_eq!(class, expected, "at {pc:#x}");
        }
    }
}

#[test]
fn identical_pages_share_one_pattern() {
    let map = CodeMap {
        lo: BASE,
        bits: vec![0xAA; 3 * 256],
        census: Census::default(),
    };
    let c = code_map_c(&["relift/arm64/abi.h"], &map, "rl_code_0", "h", "c", "main");
    assert!(c.contains("static const uint8_t patterns[256] = {"), "{c}");
    assert!(c.contains(" 0u, 0u, 0u,"), "{c}");
    assert!(c.contains("{ RL_CODE_MAP_VERSION, 3u, 1u, UINT64_C(0x80000000), pages, patterns, &h, &c, \"main\" };"), "{c}");
}

/// x86's `call 1f; 1: pop reg` reads the program counter: the address
/// it pushes is no entry, so one function holds the pop.
#[test]
fn an_x86_call_to_the_next_instruction_reads_the_pc_and_is_no_entry() {
    let fe = relift_cpu_x86::X86;
    let code = vec![
        0xe8, 0, 0, 0, 0, 0x5e, 0x81, 0xc6, 0x10, 0, 0, 0, 0x89, 0xf0, 0xc3,
    ];
    let m = Module {
        name: "x".into(),
        base: BASE,
        sections: vec![Section {
            addr: BASE,
            size: code.len() as u64,
            kind: SectionKind::Code,
        }],
        image: code,
        roots: vec![Root {
            addr: BASE,
            kind: RootKind::Entry,
            name: None,
        }],
        pads: Vec::new(),
        entry_regs: Default::default(),
    };
    let hot = relift_analyze::outline_with(&fe, &m, &mut |_| {});
    let entries: Vec<u64> = hot.functions.keys().map(|e| e - BASE).collect();
    assert_eq!(entries, vec![0]);
    let pcs: Vec<u64> = hot.functions[&BASE].pcs().map(|p| p - BASE).collect();
    assert_eq!(pcs, vec![0, 5, 6, 12, 14]);
}

/// A variable-length ISA: instructions are covered at their starts, and
/// the bytes inside an instruction or after padding are not words that
/// need an entry.
#[test]
fn an_x86_module_is_total_when_every_instruction_start_has_an_entry() {
    let fe = relift_cpu_x86::X86;
    let mut code = vec![0xb8, 1, 0, 0, 0, 0xc3];
    code.extend([0x90, 0x90, 0xcc, 0xcc]);
    code.extend([0xb9, 0x78, 0x56, 0x34, 0x12, 0x89, 0xc8, 0xc3]);
    code.extend([0x68, 0, 0, 0, 0, 0x5b, 0xc3]);
    let m = Module {
        name: "x".into(),
        base: BASE,
        sections: vec![Section {
            addr: BASE,
            size: code.len() as u64,
            kind: SectionKind::Code,
        }],
        image: code,
        roots: vec![Root {
            addr: BASE,
            kind: RootKind::Entry,
            name: None,
        }],
        pads: Vec::new(),
        entry_regs: Default::default(),
    };
    let hot = relift_analyze::outline_with(&fe, &m, &mut |_| {});
    assert_eq!(hot.functions.len(), 1);
    let s = superset(&fe, &m, &hot);
    let entries: Vec<u64> = s.layout.functions.keys().map(|e| e - BASE).collect();
    assert_eq!(entries, vec![10, 18]);
    let cold: Vec<&Outline> = hot
        .functions
        .values()
        .chain(s.layout.functions.values())
        .collect();
    let map = code_map(&fe, &m, &BTreeSet::from([BASE]), &cold).expect("total");
    assert_eq!(map.census.words, 4096);
    assert_eq!(map.census.hot, 1);
    assert_eq!(map.census.cold + map.census.hot, 8, "{:?}", map.census);
    assert_eq!(map.bits[0] & 3, 1);
    let only_hot: Vec<&Outline> = hot.functions.values().collect();
    let e = code_map(&fe, &m, &BTreeSet::from([BASE]), &only_hot).expect_err("open");
    assert!(e.contains("have no entry, the first at 0x8000000a"), "{e}");
}
