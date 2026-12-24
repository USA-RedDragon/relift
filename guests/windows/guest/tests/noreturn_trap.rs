//! A call followed by the compiler's unreachable marker (`int3` after a
//! call that never returns, MSVC's shape) carries no facts to the code
//! after it, so a jump table whose base the other path set resolves. The
//! code after the trap is still discovered and lifted.

use relift_analyze::discover;
use relift_cpu_x86::X64;
use relift_guest::{Module, Root, RootKind, Section, SectionKind};

const BASE: u64 = 0x1_8000_0000;

/// `push rbx; mov ebx, ecx; lea r14, [image base]; test edx, edx; jz chk;
/// mov r14, rdx; call fail; int3; chk: cmp ebx, 3; ja out;
/// mov eax, [r14 + rbx*4 + 0x1100]; add rax, r14; jmp rax;
/// out: xor eax, eax; pop rbx; ret`. `chk` is reached by the jump and
/// after the trap.
const CALL_INT3: &[u8] = &[
    0x53, 0x89, 0xcb, 0x4c, 0x8d, 0x35, 0xf6, 0xef, 0xff, 0xff, 0x85, 0xd2, 0x74, 0x09, 0x49, 0x89,
    0xd6, 0xe8, 0x6a, 0x00, 0x00, 0x00, 0xcc, 0x83, 0xfb, 0x03, 0x77, 0x0d, 0x41, 0x8b, 0x84, 0x9e,
    0x00, 0x11, 0x00, 0x00, 0x4c, 0x01, 0xf0, 0xff, 0xe0, 0x31, 0xc0, 0x5b, 0xc3,
];

/// The same with a `nop` in place of the `int3`: the call returns.
const CALL_NOP: &[u8] = &[
    0x53, 0x89, 0xcb, 0x4c, 0x8d, 0x35, 0xf6, 0xef, 0xff, 0xff, 0x85, 0xd2, 0x74, 0x09, 0x49, 0x89,
    0xd6, 0xe8, 0x6a, 0x00, 0x00, 0x00, 0x90, 0x83, 0xfb, 0x03, 0x77, 0x0d, 0x41, 0x8b, 0x84, 0x9e,
    0x00, 0x11, 0x00, 0x00, 0x4c, 0x01, 0xf0, 0xff, 0xe0, 0x31, 0xc0, 0x5b, 0xc3,
];

/// [`CALL_INT3`] without the `jz`: `chk` is reached only after the trap.
const ONLY_AFTER_TRAP: &[u8] = &[
    0x53, 0x89, 0xcb, 0x4c, 0x8d, 0x35, 0xf6, 0xef, 0xff, 0xff, 0x85, 0xd2, 0x66, 0x90, 0x49, 0x89,
    0xd6, 0xe8, 0x6a, 0x00, 0x00, 0x00, 0xcc, 0x83, 0xfb, 0x03, 0x77, 0x0d, 0x41, 0x8b, 0x84, 0x9e,
    0x00, 0x11, 0x00, 0x00, 0x4c, 0x01, 0xf0, 0xff, 0xe0, 0x31, 0xc0, 0x5b, 0xc3,
];

const TRAP: u64 = BASE + 0x1016;
const CHK: u64 = BASE + 0x1017;
const JMP: u64 = BASE + 0x1027;

/// The function, a `ret` at 0x1080 it calls, four cases (`mov eax, k;
/// pop rbx; ret`) and their table at 0x1100.
fn module(code: &[u8]) -> Module {
    let mut img = vec![0u8; 0x1200];
    img[0x1000..0x1000 + code.len()].copy_from_slice(code);
    img[0x1080] = 0xc3;
    for k in 0..4u32 {
        let at = 0x1040 + 8 * k as usize;
        img[at..at + 7].copy_from_slice(&[0xb8, k as u8 + 1, 0, 0, 0, 0x5b, 0xc3]);
        img[0x1100 + 4 * k as usize..0x1104 + 4 * k as usize]
            .copy_from_slice(&(at as u32).to_le_bytes());
    }
    Module {
        name: "noreturn".into(),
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

fn cases() -> Vec<u64> {
    (0..4).map(|k| BASE + 0x1040 + 8 * k).collect()
}

#[test]
fn a_call_then_int3_carries_no_facts_and_the_table_resolves() {
    let a = discover(&X64, &module(CALL_INT3));
    let f = &a.functions[&(BASE + 0x1000)];
    assert_eq!(f.tables.get(&JMP), Some(&cases()));
    for pc in [TRAP, CHK, JMP] {
        assert!(f.insts.contains_key(&pc), "{pc:#x} is lifted");
    }
}

#[test]
fn a_call_that_returns_still_carries_its_facts() {
    let a = discover(&X64, &module(CALL_NOP));
    let f = &a.functions[&(BASE + 0x1000)];
    assert_eq!(
        f.tables.get(&JMP),
        None,
        "r14 from the call path is unknown"
    );
}

#[test]
fn code_reached_only_after_the_trap_is_still_lifted() {
    let a = discover(&X64, &module(ONLY_AFTER_TRAP));
    let f = &a.functions[&(BASE + 0x1000)];
    for pc in [TRAP, CHK, JMP] {
        assert!(f.insts.contains_key(&pc), "{pc:#x} is lifted");
    }
    assert_eq!(f.tables.get(&JMP), None, "nothing is known after the trap");
}

/// MSVC's shape at Mono +0x3e8340: the bound check's failure path calls an
/// assertion that never returns, then `int3`, and the jump table follows
/// the `int3`. Discovery lifts the table's bytes as code past the trap; its
/// first entry (case RVA 0xe47c) decodes as `jl` into the middle of the
/// table's `lea`, an instruction that ends where the `lea` does.
/// `push rbx; mov ebx, ecx; cmp ebx, 3; ja fail; lea rcx, [image base];
/// movsxd rax, ebx; mov eax, [rcx + rax*4 + 0x1024]; add rax, rcx; jmp rax;
/// fail: call 0x1080; int3`, the table at 0x1024.
const TABLE_AFTER_TRAP: &[u8] = &[
    0x53, 0x89, 0xcb, 0x83, 0xfb, 0x03, 0x77, 0x16, 0x48, 0x8d, 0x0d, 0xf1, 0xef, 0xff, 0xff, 0x48,
    0x63, 0xc3, 0x8b, 0x84, 0x81, 0x24, 0x10, 0x00, 0x00, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xe8, 0x5d,
    0x00, 0x00, 0x00, 0xcc,
];

#[test]
fn a_table_after_the_trap_is_resolved_past_its_own_bytes_lifted_as_code() {
    let mut m = module(TABLE_AFTER_TRAP);
    m.image.resize(0xf000, 0);
    m.sections[0].size = 0xe000;
    let cases: Vec<u32> = vec![0xe47c, 0xe48c, 0xe49c, 0xe47c];
    for (k, c) in cases.iter().enumerate() {
        m.image[0x1024 + 4 * k..0x1028 + 4 * k].copy_from_slice(&c.to_le_bytes());
    }
    for &c in &cases[..3] {
        let at = c as usize;
        m.image[at..at + 7].copy_from_slice(&[0xb8, (at & 0xff) as u8, 0, 0, 0, 0x5b, 0xc3]);
    }
    let a = discover(&X64, &m);
    let f = &a.functions[&(BASE + 0x1000)];
    assert!(
        f.insts.contains_key(&(BASE + 0x1024)) && f.insts.contains_key(&(BASE + 0x100a)),
        "the table's bytes are lifted as code, and the `jl` target in the `lea`"
    );
    let want: Vec<u64> = cases.iter().map(|&c| BASE + u64::from(c)).collect();
    assert_eq!(f.tables.get(&(BASE + 0x101c)), Some(&want));
}
