//! An arm64e switch statement as Apple's clang compiles it: a bounds check,
//! the index clamped again with `csel`, a word table of offsets read with
//! `ldrsw`, the base taken by `adr` of the jumping instruction itself, and
//! `br x16`, which carries a branch-target check. The words are dyld's own
//! (macOS 26.4, `MachOLoaded::getLinkEditLoadCommands`), shortened to a
//! three-entry table.

use relift_analyze::discover;
use relift_cpu_arm64::frontend::Arm64;
use relift_guest::{Module, Root, RootKind, Section, SectionKind};

const BASE: u64 = 0x1_0000_0000;

fn word(w: u32) -> [u8; 4] {
    w.to_le_bytes()
}

#[test]
fn an_arm64e_switch_resolves_through_its_word_table() {
    let code: Vec<[u8; 4]> = vec![
        word(0x5100_6d10), // 0x00 sub w16, w8, #0x1b
        word(0x7100_0a1f), // 0x04 cmp w16, #2
        word(0x5400_01a8), // 0x08 b.hi 0x3c
        word(0xf940_1e60), // 0x0c ldr x0, [x19, #0x38]
        word(0xf100_0a1f), // 0x10 cmp x16, #2
        word(0x9a9f_9210), // 0x14 csel x16, x16, xzr, ls
        word(0x1000_0251), // 0x18 adr x17, 0x60 (the table)
        word(0xb8b0_7a30), // 0x1c ldrsw x16, [x17, x16, lsl #2]
        word(0x1000_0011), // 0x20 adr x17, 0x20 (its own address)
        word(0x8b10_0230), // 0x24 add x16, x17, x16
        word(0xd61f_0200), // 0x28 br x16
        word(0xd65f_03c0), // 0x2c ret (case 0)
        word(0xd65f_03c0), // 0x30 ret (case 1)
        word(0xd65f_03c0), // 0x34 ret (case 2)
        word(0xd503_201f), // 0x38 nop
        word(0xd65f_03c0), // 0x3c ret (out of range)
    ];
    let mut image: Vec<u8> = code.iter().flatten().copied().collect();
    image.resize(0x60, 0);
    for off in [0x2c_i32 - 0x20, 0x30 - 0x20, 0x34 - 0x20] {
        image.extend_from_slice(&off.to_le_bytes());
    }
    let module = Module {
        name: "t".into(),
        base: BASE,
        sections: vec![
            Section {
                addr: BASE,
                size: 0x40,
                kind: SectionKind::Code,
            },
            Section {
                addr: BASE,
                size: image.len() as u64,
                kind: SectionKind::ReadOnly,
            },
        ],
        image,
        roots: vec![Root {
            addr: BASE,
            kind: RootKind::Entry,
            name: None,
        }],
        pads: Vec::new(),
        entry_regs: Default::default(),
    };
    let fe = Arm64 {
        cpu: relift_macos::cpu::apple_m2(),
    };
    let a = discover(&fe, &module);
    assert_eq!(a.functions.keys().copied().collect::<Vec<_>>(), [BASE]);
    let f = &a.functions[&BASE];
    assert_eq!(
        f.tables[&(BASE + 0x28)],
        [BASE + 0x2c, BASE + 0x30, BASE + 0x34]
    );
    assert!(f.insts.contains_key(&(BASE + 0x34)));
}
