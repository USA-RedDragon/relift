//! A byte jump table of offsets from an `adr` base, as the Switch SDK's
//! clang emits it (Pokemon Scarlet main+0xbb0c): the index masked by
//! `and`, the entry read by `ldrb`, then `br`. The base is a case label
//! whose address the code takes, so discovery also gives it a function of
//! its own, where the table base register is not known.

use relift_analyze::discover;
use relift_guest::{Module, Root, RootKind, Section, SectionKind};
use relift_switch::program::CODE_START;

const BASE: u64 = CODE_START;
const RET: u32 = 0xd65f_03c0;

fn module() -> Module {
    let code: [u32; 10] = [
        0x1000_880c, // 0x00 adr x12, 0x1100 (the table)
        0x1200_05ed, // 0x04 and w13, w15, #3 (the base, a case label)
        0x10ff_fff0, // 0x08 adr x16, 0x04
        0x386d_6991, // 0x0c ldrb w17, [x12, x13]
        0x8b11_0a10, // 0x10 add x16, x16, x17, lsl #2
        0xd61f_0200, // 0x14 br x16
        RET,         // 0x18 case 0
        RET,         // 0x1c case 1
        RET,         // 0x20 case 2
        RET,         // 0x24 case 3
    ];
    let mut image: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
    image.resize(0x1100, 0);
    image.extend_from_slice(&[5, 6, 7, 8]);
    image.resize(0x1200, 0);
    Module {
        name: "t".into(),
        base: BASE,
        sections: vec![
            Section {
                addr: BASE,
                size: 0x1000,
                kind: SectionKind::Code,
            },
            Section {
                addr: BASE + 0x1000,
                size: 0x200,
                kind: SectionKind::ReadOnly,
            },
        ],
        image,
        roots: vec![Root {
            addr: BASE,
            kind: RootKind::Symbol,
            name: None,
        }],
        pads: Vec::new(),
        entry_regs: Default::default(),
    }
}

#[test]
fn a_byte_table_takes_only_the_cases_its_entries_name() {
    let fe = relift_cpu_arm64::frontend::Arm64 {
        cpu: relift_switch::cpu::cpu(None, None).expect("the default cpu"),
    };
    let a = discover(&fe, &module());
    let cases = [BASE + 0x18, BASE + 0x1c, BASE + 0x20, BASE + 0x24];
    assert_eq!(a.functions[&BASE].tables[&(BASE + 0x14)], cases);
    for f in a.functions.values() {
        for t in f.tables.values().flatten() {
            assert!(cases.contains(t), "{:#x} takes {t:#x}", f.entry);
        }
        assert!(
            f.insts.keys().all(|&pc| pc < BASE + 0x28),
            "{:#x} runs into the padding",
            f.entry
        );
    }
}
