//! A lifted instruction loads only what it uses: the templates load at every
//! operand size and the lifter keeps the one the instruction has.

use relift_cpu_x86::lift::lift_bytes;
use relift_ir::Op;

fn loads(code: &[u8]) -> Vec<u32> {
    let b = lift_bytes(code, 0x1000).expect("lifts").block;
    b.insts
        .iter()
        .filter_map(|i| match i.op {
            Op::Load { .. } => i.width.map(|w| w.bits()),
            _ => None,
        })
        .collect()
}

#[test]
fn pop_loads_once_at_its_operand_size() {
    assert_eq!(loads(&[0x58]), [32]);
    assert_eq!(loads(&[0x66, 0x58]), [16]);
    assert_eq!(loads(&[0x5d]), [32]);
}

#[test]
fn a_load_that_feeds_the_result_stays() {
    assert_eq!(loads(&[0x8b, 0x00]), [32]);
    assert_eq!(loads(&[0x3b, 0x00]), [32]);
    assert_eq!(loads(&[0x8f, 0x00]), [32]);
    assert!(loads(&[0x89, 0xd8]).is_empty());
}

#[test]
fn rdtsc_sets_eax_and_edx_from_the_counter_intrinsic() {
    let l = lift_bytes(&[0x0f, 0x31], 0x1000).expect("lifts");
    assert_eq!(l.len, 2);
    let intrinsics = l
        .block
        .insts
        .iter()
        .filter(|i| matches!(&i.op, Op::Intrinsic(x) if x.name == "x86.rdtsc"))
        .count();
    assert_eq!(intrinsics, 1);
}

#[test]
fn rdtsc_in_long_mode_writes_zero_extended_rax_and_rdx() {
    let l = relift_cpu_x86::lift::lift_bytes64(&[0x0f, 0x31], 0x1000).expect("lifts");
    assert_eq!(l.len, 2);
    let sets: Vec<_> = l
        .block
        .insts
        .iter()
        .filter_map(|i| match i.op {
            Op::Set(r, _) => Some(r),
            _ => None,
        })
        .collect();
    use relift_cpu_x86::regs64::{RAX, RDX};
    assert_eq!(sets, [RAX, RDX]);
}

#[test]
fn cpuid_reads_four_registers_through_the_cpuid_intrinsic() {
    let l = lift_bytes(&[0x0f, 0xa2], 0x1000).expect("lifts");
    assert_eq!(l.len, 2);
    let n = l
        .block
        .insts
        .iter()
        .filter(|i| matches!(&i.op, Op::Intrinsic(x) if x.name == "x86.cpuid"))
        .count();
    assert_eq!(n, 4);
}

#[test]
fn cpuid_in_long_mode_reads_the_low_halves_and_writes_zero_extended_registers() {
    let l = relift_cpu_x86::lift::lift_bytes64(&[0x0f, 0xa2], 0x1000).expect("lifts");
    assert_eq!(l.len, 2);
    let n = l
        .block
        .insts
        .iter()
        .filter(|i| matches!(&i.op, Op::Intrinsic(x) if x.name == "x86.cpuid"))
        .count();
    assert_eq!(n, 4);
    let sets: Vec<_> = l
        .block
        .insts
        .iter()
        .filter_map(|i| match i.op {
            Op::Set(r, _) => Some(r),
            _ => None,
        })
        .collect();
    use relift_cpu_x86::regs64::{RAX, RBX, RCX, RDX};
    assert_eq!(sets, [RAX, RBX, RCX, RDX]);
}

#[test]
fn a_ten_byte_store_in_long_mode_lifts_with_64_bit_offsets() {
    for code in [&[0xdb, 0x3c, 0x24][..], &[0xdb, 0x38], &[0xdb, 0x7d, 0x00]] {
        let l = relift_cpu_x86::lift::lift_bytes64(code, 0x1000).expect("lifts");
        assert_eq!(l.len as usize, code.len());
    }
}

#[test]
fn x87_stores_to_memory_lift_in_long_mode() {
    for code in [
        &[0xd9, 0x11][..],
        &[0xd9, 0x19],
        &[0xdb, 0x19],
        &[0xdd, 0x11],
        &[0xdd, 0x1c, 0x24],
        &[0xdf, 0x3c, 0x24],
    ] {
        let l = relift_cpu_x86::lift::lift_bytes64(code, 0x1000).expect("lifts");
        assert_eq!(l.len as usize, code.len());
    }
}

/// `ret 0` and `ret 0x10` (MSVC ends functions with `C2 00 00`), generated
/// from the Sail model in both modes: the return address is popped at the
/// stack width, then the stack pointer moves past it and imm16 bytes, and
/// execution goes on at the address.
#[test]
fn ret_imm16_pops_the_return_address_and_adds_the_immediate() {
    use relift_cpu_x86::{regs, regs64};
    use relift_ir::interp::{FlatMemory, NoIntrinsics, State, run};
    for long in [true, false] {
        for (code, imm) in [
            (&[0xc2u8, 0x00, 0x00][..], 0u64),
            (&[0xc2, 0x10, 0x00][..], 0x10),
        ] {
            let l = if long {
                relift_cpu_x86::lift::lift_bytes64(code, 0x1000)
            } else {
                relift_cpu_x86::lift::lift_bytes(code, 0x1000)
            }
            .expect("lifts");
            assert_eq!(l.len, 3);
            let (sp, slot) = if long {
                (regs64::RSP.index(), 8)
            } else {
                (regs::ESP.index(), 4)
            };
            let mut bytes = vec![0u8; 0x1000];
            bytes[0x800..0x808].copy_from_slice(&0x4000_1234u64.to_le_bytes());
            let mut mem = FlatMemory {
                base: 0x8000,
                bytes,
            };
            let mut st = State::new(l.block.regs.len());
            st.regs[sp] = 0x8800;
            let out = run(&l.block, &mut st, &mut mem, &mut NoIntrinsics).expect("runs");
            assert_eq!(
                out.next, 0x4000_1234,
                "long {long}: returns to the popped address"
            );
            assert_eq!(
                st.regs[sp] as u64,
                0x8800 + slot + imm,
                "long {long}: pops the return address and imm16 bytes"
            );
        }
    }
}
