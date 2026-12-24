use relift_cpu_arm64::cpu::{Cpu, Va};
use relift_cpu_arm64::decode::Features;
use relift_cpu_arm64::frontend::Arm64;
use relift_guest::{Module, Root, RootKind, Section, SectionKind};

const CODE_START: u64 = 0x1000;

fn discover_near_bl(words: &[u32]) -> relift_analyze::Analysis {
    let image: Vec<_> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
    let module = Module {
        name: "near-bl".into(),
        base: CODE_START,
        sections: vec![Section {
            addr: CODE_START,
            size: image.len() as u64,
            kind: SectionKind::Code,
        }],
        image,
        roots: vec![Root {
            addr: CODE_START,
            kind: RootKind::Entry,
            name: None,
        }],
        pads: Vec::new(),
        entry_regs: Default::default(),
    };
    relift_analyze::discover(
        &Arm64 {
            cpu: Cpu::new(Features::CORTEX_A57, Va::BITS39),
        },
        &module,
    )
}

#[test]
fn a_near_bl_that_returns_to_the_skipped_word_keeps_its_return_edge() {
    let a = discover_near_bl(&[
        0x9400_0002,
        0x1400_0005,
        0xb940_03c2,
        0x9340_7c42,
        0x8b1e_0042,
        0xd65f_03c0,
        0x1400_0000,
    ]);
    let caller = &a.functions[&CODE_START];
    assert!(caller.insts.contains_key(&(CODE_START + 4)));
    assert!(caller.insts.contains_key(&(CODE_START + 24)));
    assert!(a.functions.contains_key(&(CODE_START + 8)));
}

#[test]
fn a_near_bl_over_a_proven_inline_literal_discovers_no_return_edge() {
    let a = discover_near_bl(&[
        0x9400_0002,
        0x0000_0010,
        0xb940_03c2,
        0x9340_7c42,
        0x8b1e_0042,
        0x1400_0000,
    ]);
    let caller = &a.functions[&CODE_START];
    assert!(caller.insts.contains_key(&(CODE_START + 8)));
    assert!(!caller.insts.contains_key(&(CODE_START + 4)));
    assert!(!a.functions.contains_key(&(CODE_START + 8)));
}
