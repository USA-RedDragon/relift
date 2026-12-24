//! A register's value survives a call only when the called function's own
//! code gives it back (Mono +0x24506c: `xor ebx, ebx; call malloc`, then a
//! second way into a jump table's body brings `rbx + 2` as the index).
//! Whether the callee saves and restores rbx decides the table, not the
//! calling convention.

use relift_analyze::discover;
use relift_cpu_x86::X64;
use relift_guest::{Module, Root, RootKind, Section, SectionKind};

const BASE: u64 = 0x1_8000_0000;

/// `push rbx; xor ebx, ebx; call 0x1080; test ecx, ecx; jne chk;
/// lea eax, [rbx+2]; jmp body; chk: mov eax, ecx; cmp eax, 3; ja out;
/// body: lea rdx, [image base]; mov ecx, [rdx+rax*4+0x1100];
/// add rcx, rdx; jmp rcx; out: xor eax, eax; pop rbx; ret`.
const CALLER: &[u8] = &[
    0x53, 0x31, 0xdb, 0xe8, 0x78, 0x00, 0x00, 0x00, 0x85, 0xc9, 0x75, 0x05, 0x8d, 0x43, 0x02, 0xeb,
    0x07, 0x89, 0xc8, 0x83, 0xf8, 0x03, 0x77, 0x13, 0x48, 0x8d, 0x15, 0xe1, 0xef, 0xff, 0xff, 0x8b,
    0x8c, 0x82, 0x00, 0x11, 0x00, 0x00, 0x48, 0x01, 0xd1, 0xff, 0xe1, 0x31, 0xc0, 0x5b, 0xc3,
];

/// malloc's shape: `push rbx; sub rsp, 0x20; mov rbx, rcx; call 0x10c0;
/// add rsp, 0x20; pop rbx; ret`.
const SAVES_RBX: &[u8] = &[
    0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xcb, 0xe8, 0x33, 0x00, 0x00, 0x00, 0x48, 0x83, 0xc4,
    0x20, 0x5b, 0xc3,
];

/// `mov ebx, ecx; ret`: rbx comes back changed.
const CLOBBERS_RBX: &[u8] = &[0x89, 0xcb, 0xc3];

const JMP: u64 = BASE + 0x1029;

fn module(callee: &[u8]) -> Module {
    let mut img = vec![0u8; 0x1200];
    img[0x1000..0x1000 + CALLER.len()].copy_from_slice(CALLER);
    img[0x1080..0x1080 + callee.len()].copy_from_slice(callee);
    img[0x10c0] = 0xc3;
    for k in 0..4u32 {
        let at = 0x1040 + 8 * k as usize;
        img[at..at + 7].copy_from_slice(&[0xb8, k as u8 + 1, 0, 0, 0, 0x5b, 0xc3]);
        img[0x1100 + 4 * k as usize..0x1104 + 4 * k as usize]
            .copy_from_slice(&(at as u32).to_le_bytes());
    }
    Module {
        name: "keeps".into(),
        base: BASE,
        sections: vec![Section {
            addr: BASE + 0x1000,
            size: 0xd0,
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
fn a_callee_that_saves_and_restores_rbx_keeps_its_value() {
    let a = discover(&X64::WIN64, &module(SAVES_RBX));
    assert_eq!(
        a.functions[&(BASE + 0x1000)].tables[&JMP],
        [BASE + 0x1040, BASE + 0x1048, BASE + 0x1050, BASE + 0x1058]
    );
}

#[test]
fn a_callee_that_writes_rbx_loses_it_whatever_the_abi_says() {
    let a = discover(&X64::WIN64, &module(CLOBBERS_RBX));
    assert!(!a.functions[&(BASE + 0x1000)].tables.contains_key(&JMP));
}
