//! Discovery carries values over calls by the guest's calling convention.
//! A jump table's base set before a call: in RDI it survives a Windows x64
//! call (callee-saved there, clobbered under System V); in R10 it does not
//! survive one under either convention.

use relift_analyze::discover;
use relift_cpu_x86::{Abi, X64};
use relift_guest::{Frontend, Module, Root, RootKind, Section, SectionKind};
use relift_ir::Reg;

const BASE: u64 = 0x1_8000_0000;

/// `push rbx; push rdi; mov ebx, ecx; lea rdi, [image base]; call 0x1080;
/// cmp ebx, 3; ja out; mov eax, [rdi + rbx*4 + 0x1100]; add rax, rdi;
/// jmp rax; out: xor eax, eax; pop rdi; pop rbx; ret`
const IN_RDI: (&[u8], u64) = (
    &[
        0x53, 0x57, 0x89, 0xcb, 0x48, 0x8d, 0x3d, 0xf5, 0xef, 0xff, 0xff, 0xe8, 0x70, 0x00, 0x00,
        0x00, 0x83, 0xfb, 0x03, 0x77, 0x0c, 0x8b, 0x84, 0x9f, 0x00, 0x11, 0x00, 0x00, 0x48, 0x01,
        0xf8, 0xff, 0xe0, 0x31, 0xc0, 0x5f, 0x5b, 0xc3,
    ],
    0x101f,
);

/// The same with R10 in place of RDI.
const IN_R10: (&[u8], u64) = (
    &[
        0x53, 0x57, 0x89, 0xcb, 0x4c, 0x8d, 0x15, 0xf5, 0xef, 0xff, 0xff, 0xe8, 0x70, 0x00, 0x00,
        0x00, 0x83, 0xfb, 0x03, 0x77, 0x0d, 0x41, 0x8b, 0x84, 0x9a, 0x00, 0x11, 0x00, 0x00, 0x4c,
        0x01, 0xd0, 0xff, 0xe0, 0x31, 0xc0, 0x5f, 0x5b, 0xc3,
    ],
    0x1020,
);

/// The function at BASE + 0x1000, a `ret` at 0x1080 it calls, four cases
/// (`mov eax, k; pop rdi; pop rbx; ret`) and their table at 0x1100.
fn module(code: &[u8]) -> Module {
    let mut img = vec![0u8; 0x1200];
    img[0x1000..0x1000 + code.len()].copy_from_slice(code);
    img[0x1080] = 0xc3;
    for k in 0..4u32 {
        let at = 0x1040 + 8 * k as usize;
        img[at..at + 8].copy_from_slice(&[0xb8, k as u8 + 1, 0, 0, 0, 0x5f, 0x5b, 0xc3]);
        img[0x1100 + 4 * k as usize..0x1104 + 4 * k as usize]
            .copy_from_slice(&(at as u32).to_le_bytes());
    }
    Module {
        name: "calls".into(),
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

fn table(fe: &X64, (code, jmp): (&[u8], u64)) -> Option<Vec<u64>> {
    assert_eq!(&code[(jmp - 0x1000) as usize..][..2], &[0xff, 0xe0]);
    let a = discover(fe, &module(code));
    a.functions[&(BASE + 0x1000)]
        .tables
        .get(&(BASE + jmp))
        .cloned()
}

#[test]
fn a_table_base_in_rdi_survives_a_windows_call() {
    let want: Vec<u64> = (0..4).map(|k| BASE + 0x1040 + 8 * k).collect();
    assert_eq!(table(&X64::WIN64, IN_RDI), Some(want));
}

#[test]
fn a_table_base_in_rdi_does_not_survive_a_system_v_call() {
    assert_eq!(table(&X64, IN_RDI), None);
}

#[test]
fn a_table_base_in_r10_survives_no_call() {
    assert_eq!(table(&X64::WIN64, IN_R10), None);
    assert_eq!(table(&X64, IN_R10), None);
}

/// The Windows x64 sets, both sides: what a call keeps and what it may
/// clobber (RAX, RCX, RDX, R8-R11, XMM0-XMM5).
#[test]
fn the_windows_preserved_set_is_the_documented_one() {
    use relift_cpu_x86::regs64 as regs;
    let kept = X64::WIN64.preserved();
    assert_eq!(X64::WIN64.abi(), Abi::Win64);
    for r in [
        regs::RBX,
        regs::RSP,
        regs::RBP,
        regs::RSI,
        regs::RDI,
        regs::R12,
        regs::R13,
        regs::R14,
        regs::R15,
    ] {
        assert!(kept.contains(&r), "{r:?} is callee-saved");
    }
    for i in 6..16 {
        assert!(
            kept.contains(&Reg(regs::XMM0.0 + i)),
            "xmm{i} is callee-saved"
        );
    }
    for r in [
        regs::RAX,
        regs::RCX,
        regs::RDX,
        regs::R8,
        regs::R9,
        regs::R10,
        regs::R11,
    ] {
        assert!(!kept.contains(&r), "{r:?} is volatile");
    }
    for i in 0..6 {
        assert!(!kept.contains(&Reg(regs::XMM0.0 + i)), "xmm{i} is volatile");
    }
    assert_eq!(kept.len(), 9 + 10);
    let sysv = X64.preserved();
    assert!(!sysv.contains(&regs::RSI) && !sysv.contains(&regs::RDI));
    assert_eq!(sysv.len(), 7);
}
