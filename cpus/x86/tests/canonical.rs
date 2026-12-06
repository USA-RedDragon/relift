//! Long mode: every memory access of a lifted x86-64 instruction checks
//! that its linear address is canonical before it reaches memory, and
//! faults #SS for a stack access, #GP for any other, as the Sail model
//! does. The stack instructions matter most: push, pop, call and ret
//! address through rsp with no ModR/M operand, and a canonical rsp at the
//! edge of a half (0xffff800000000000, 0x00007ffffffffff8) gives a
//! non-canonical address. A guest built with an address table
//! (`RL_ADDR_TABLE`) indexes bits 47:36 only, so an unchecked
//! 0xffff7ffffffffff8 would reach slot 0x7ff instead of faulting.

use relift_cpu_x86::lift::{FAULT_BASE, lift_bytes64};
use relift_ir::Op;

/// The fault vectors the lifted block guards before its first store or
/// load: #SS is 12, #GP 13.
fn guards(code: &[u8]) -> Vec<u32> {
    let b = lift_bytes64(code, 0x1000).expect("lifts").block;
    b.insts
        .iter()
        .filter_map(|i| match i.op {
            Op::Guard(_, code) if code >= FAULT_BASE => Some(code - FAULT_BASE),
            _ => None,
        })
        .collect()
}

#[test]
fn stack_accesses_fault_ss_on_a_non_canonical_address() {
    let mut missing = Vec::new();
    for (name, code) in [
        ("push rax", &[0x50][..]),
        ("pop rax", &[0x58]),
        ("call rel32", &[0xe8, 0, 0, 0, 0]),
        ("ret", &[0xc3]),
        ("push imm8", &[0x6a, 1]),
        ("pushfq", &[0x9c]),
        ("leave", &[0xc9]),
    ] {
        let g = guards(code);
        if !g.contains(&12) {
            missing.push(format!("{name}: guards {g:?}"));
        }
    }
    assert!(missing.is_empty(), "no #SS guard: {}", missing.join("; "));
}

#[test]
fn other_accesses_fault_gp_on_a_non_canonical_address() {
    for (name, code) in [
        ("mov eax, [rax]", &[0x8b, 0x00][..]),
        ("mov [rbx], ecx", &[0x89, 0x0b]),
        ("add [rax], eax", &[0x01, 0x00]),
    ] {
        let g = guards(code);
        assert!(g.contains(&13), "{name}: guards {g:?}, no #GP");
    }
}
