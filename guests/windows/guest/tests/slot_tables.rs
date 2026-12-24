//! A jump table whose index lives in a frame slot, the way MSVC writes
//! switches in large functions: the bound check compares the slot in
//! memory, the body loads it again, the table holds 32-bit RVAs added to
//! the image base. Discovery must resolve every entry (Unity's Mono has a
//! 328-entry one in its interpreter loop).

use relift_analyze::discover;
use relift_cpu_x86::X64;
use relift_guest::{Module, Root, RootKind, Section, SectionKind};

const BASE: u64 = 0x1_8000_0000;

/// The function at BASE + 0x1000 and its table at BASE + 0x1100 (four
/// cases, each `mov eax, k; ret`).
fn module() -> Module {
    let mut img = vec![0u8; 0x1200];
    let code: Vec<u8> = [
        &[0x55][..],                                 // push rbp
        &[0x48, 0x89, 0xe5],                         // mov rbp, rsp
        &[0x48, 0x83, 0xec, 0x20],                   // sub rsp, 0x20
        &[0x89, 0x4d, 0xf8],                         // mov [rbp-8], ecx
        &[0x83, 0x7d, 0xf8, 0x03],                   // cmp dword [rbp-8], 3
        &[0x77, 0x17],                               // ja default
        &[0x48, 0x63, 0x45, 0xf8],                   // movsxd rax, dword [rbp-8]
        &[0x48, 0x8d, 0x0d, 0xe4, 0xef, 0xff, 0xff], // lea rcx, [rip - 0x101c]: the image base
        &[0x8b, 0x84, 0x81, 0x00, 0x11, 0x00, 0x00], // mov eax, [rcx + rax*4 + 0x1100]
        &[0x48, 0x01, 0xc8],                         // add rax, rcx
        &[0xff, 0xe0],                               // jmp rax
        &[0x31, 0xc0, 0xc9, 0xc3],                   // default: xor eax, eax; leave; ret
    ]
    .concat();
    img[0x1000..0x1000 + code.len()].copy_from_slice(&code);
    let cases = 0x1040u32;
    for k in 0..4u32 {
        let at = (cases + 8 * k) as usize;
        img[at..at + 7].copy_from_slice(&[0xb8, k as u8 + 1, 0, 0, 0, 0xc9, 0xc3]);
        img[0x1100 + 4 * k as usize..0x1104 + 4 * k as usize]
            .copy_from_slice(&(cases + 8 * k).to_le_bytes());
    }
    Module {
        name: "slot".into(),
        base: BASE,
        sections: vec![Section {
            addr: BASE + 0x1000,
            size: 0x200,
            kind: SectionKind::Code,
        }],
        image: img,
        roots: vec![Root {
            addr: BASE + 0x1000,
            kind: RootKind::Entry,
            name: None,
        }],
        pads: Vec::new(),
        entry_regs: Default::default(),
    }
}

#[test]
fn a_table_indexed_by_a_frame_slot_resolves_every_entry() {
    let m = module();
    let jmp = BASE + 0x1026;
    assert_eq!(
        &m.image[0x1026..0x1028],
        &[0xff, 0xe0],
        "the fixture's jump is at {jmp:#x}"
    );
    let a = discover(&X64::WIN64, &m);
    let f = &a.functions[&(BASE + 0x1000)];
    let want: Vec<u64> = (0..4).map(|k| BASE + 0x1040 + 8 * k).collect();
    assert_eq!(f.tables.get(&jmp), Some(&want), "tables: {:x?}", f.tables);
    for t in &want {
        assert!(f.insts.contains_key(t), "case {t:#x} is lifted");
    }
}
