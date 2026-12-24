//! An x64 switch with a non-stack store between the bounds check and the table read.

use relift_analyze::discover;
use relift_cpu_x86::X64;
use relift_guest::{Module, Root, RootKind, Section, SectionKind};

const BASE: u64 = 0x1_4000_0000;

/// `cmp ecx, 2; ja out; movsxd rax, ecx; lea rdx, [image base]; mov [rdi], esi;
/// mov ecx, [rdx+rax*4+0x1100]; add rcx, rdx; jmp rcx; out: ret`.
const CODE: &[u8] = &[
    0x83, 0xf9, 0x02, 0x77, 0x18, 0x48, 0x63, 0xc1, 0x48, 0x8d, 0x15, 0xf1, 0xef, 0xff, 0xff, 0x89,
    0x37, 0x8b, 0x8c, 0x82, 0x00, 0x11, 0x00, 0x00, 0x48, 0x01, 0xd1, 0xff, 0xe1, 0xc3,
];

fn targets(kind: SectionKind) -> Option<Vec<u64>> {
    let mut image = vec![0xc3; 0x1110];
    image[0x1000..0x1000 + CODE.len()].copy_from_slice(CODE);
    let (entries, []) = image[0x1100..].as_chunks_mut::<4>() else {
        unreachable!("four table entries");
    };
    for (slot, rva) in entries.iter_mut().zip([0x1040u32, 0x1050, 0x1060, 0x1070]) {
        slot.copy_from_slice(&rva.to_le_bytes());
    }
    let module = Module {
        name: "store".into(),
        base: BASE,
        sections: vec![
            Section {
                addr: BASE + 0x1000,
                size: 0x100,
                kind: SectionKind::Code,
            },
            Section {
                addr: BASE + 0x1100,
                size: 0x10,
                kind,
            },
        ],
        image,
        roots: vec![Root {
            addr: BASE + 0x1000,
            kind: RootKind::Entry,
            name: None,
        }],
        pads: Vec::new(),
        entry_regs: Default::default(),
    };
    discover(&X64::WIN64, &module).functions[&(BASE + 0x1000)]
        .tables
        .get(&(BASE + 0x101b))
        .cloned()
}

#[test]
fn a_scheduled_store_cannot_change_an_immutable_table() {
    for kind in [SectionKind::Code, SectionKind::ReadOnly] {
        assert_eq!(
            targets(kind),
            Some(vec![BASE + 0x1040, BASE + 0x1050, BASE + 0x1060])
        );
    }
}

#[test]
fn a_scheduled_store_may_alias_a_writable_table() {
    assert_eq!(targets(SectionKind::Data), None);
}
