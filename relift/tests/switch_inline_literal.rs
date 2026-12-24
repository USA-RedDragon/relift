//! Position-independent start-up code reads a word placed inline after a
//! `bl` over it (Pokemon Scarlet's nnrtld at its entry): the word is data,
//! never a function, though the call's return address is its address.

use relift_analyze::{Insn, discover};
use relift_guest::{Module, Root, RootKind, Section, SectionKind};
use relift_switch::program::CODE_START;

const BASE: u64 = CODE_START;

#[test]
fn the_word_after_bl_over_it_is_no_function() {
    let code: [u32; 8] = [
        0x2a01_03f3, // 0x00 mov w19, w1
        0x9400_0002, // 0x04 bl 0x0c
        0x0000_0018, // 0x08 .word 0x18 (0x20 - 0x08)
        0xb940_03c0, // 0x0c ldr w0, [x30]
        0x9340_7c00, // 0x10 sxtw x0, w0
        0x8b1e_0000, // 0x14 add x0, x0, x30
        0xd65f_03c0, // 0x18 ret
        0xd65f_03c0, // 0x1c ret
    ];
    let mut image: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
    image.extend_from_slice(&0xd65f_03c0u32.to_le_bytes());
    image.resize(0x1000, 0);
    let module = Module {
        name: "t".into(),
        base: BASE,
        sections: vec![Section {
            addr: BASE,
            size: 0x1000,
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
    };
    let fe = relift_cpu_arm64::frontend::Arm64 {
        cpu: relift_switch::cpu::cpu(None, None).expect("the default cpu"),
    };
    let a = discover(&fe, &module);
    for f in a.functions.values() {
        let failed: Vec<String> = f
            .insts
            .iter()
            .filter(|(_, i)| matches!(i, Insn::Failed(_)))
            .map(|(pc, _)| format!("{pc:#x}"))
            .collect();
        assert!(
            failed.is_empty(),
            "{:#x} ({:?}) holds data at {failed:?}; entries {:x?}",
            f.entry,
            f.kind,
            a.functions.keys().collect::<Vec<_>>()
        );
    }
}
