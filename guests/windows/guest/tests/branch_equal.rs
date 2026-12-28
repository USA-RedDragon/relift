//! A branch taken when a register equals a constant proves the constant on
//! that edge, for the register and the copies of it made before the compare
//! (Mono +0x40d792: `mov edi, eax; cmp eax, 9; jne ...` and later
//! `jmp body` with edi as the jump table's index, one past the bound
//! check's 9 entries).

use relift_analyze::discover;
use relift_cpu_x86::X64;
use relift_guest::{Module, Root, RootKind, Section, SectionKind};

const BASE: u64 = 0x1_8000_0000;

/// `push rbx; push rdi; call 0x1080; mov edi, eax; cmp eax, 3; jne chk;
/// call 0x1080; jmp body; chk: cmp edi, 2; ja out; body: lea rdx,
/// [image base]; mov ecx, [rdx+rdi*4+0x1100]; add rcx, rdx; jmp rcx;
/// out: xor eax, eax; pop rdi; pop rbx; ret`. The bound check allows 0 to
/// 2; the way in after the `jne` falls through brings 3.
const CODE: &[u8] = &[
    0x53, 0x57, 0xe8, 0x79, 0x00, 0x00, 0x00, 0x89, 0xc7, 0x83, 0xf8, 0x03, 0x75, 0x07, 0xe8, 0x6d,
    0x00, 0x00, 0x00, 0xeb, 0x05, 0x83, 0xff, 0x02, 0x77, 0x13, 0x48, 0x8d, 0x15, 0xdf, 0xef, 0xff,
    0xff, 0x8b, 0x8c, 0xba, 0x00, 0x11, 0x00, 0x00, 0x48, 0x01, 0xd1, 0xff, 0xe1, 0x31, 0xc0, 0x5f,
    0x5b, 0xc3,
];

const JMP: u64 = BASE + 0x102b;

fn module(cmp_imm: u8) -> Module {
    let mut img = vec![0u8; 0x1200];
    img[0x1000..0x1000 + CODE.len()].copy_from_slice(CODE);
    img[0x100b] = cmp_imm;
    img[0x1080] = 0xc3;
    for k in 0..5u32 {
        let at = 0x1040 + 8 * k as usize;
        img[at..at + 8].copy_from_slice(&[0xb8, k as u8 + 1, 0, 0, 0, 0x5f, 0x5b, 0xc3]);
        img[0x1100 + 4 * k as usize..0x1104 + 4 * k as usize]
            .copy_from_slice(&(at as u32).to_le_bytes());
    }
    Module {
        name: "branch_equal".into(),
        base: BASE,
        sections: vec![Section {
            addr: BASE + 0x1000,
            size: 0xa0,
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

fn cases(n: u64) -> Vec<u64> {
    (0..n).map(|k| BASE + 0x1040 + 8 * k).collect()
}

#[test]
fn the_equal_edge_of_a_compare_bounds_a_copy_made_before_it() {
    let a = discover(&X64::WIN64, &module(3));
    assert_eq!(a.functions[&(BASE + 0x1000)].tables[&JMP], cases(4));
}

#[test]
fn a_constant_inside_the_bound_keeps_the_checks_entries() {
    let a = discover(&X64::WIN64, &module(1));
    assert_eq!(a.functions[&(BASE + 0x1000)].tables[&JMP], cases(3));
}

#[test]
fn instruction_stamp_matches_across_both_x86_modes() {
    use relift_windows::lift::frontend;
    use relift_windows::program::Isa;

    let m = module(9);
    for isa in [Isa::X64, Isa::X86] {
        let fe = frontend(isa, false);
        assert_eq!(fe.raw(&m, BASE + 0x1040), 0xb801_0000_005f_5bc3);
        assert_eq!(fe.raw(&m, BASE + 0x1200), 0);
    }
}
