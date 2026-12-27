use relift_cpu_mips::mips32r2::{lift, regs};
use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};
use relift_ir::{Endian, Flow};

const TRAP: u32 = 0x100d;
const NEG: u128 = u32::MAX as u128;

fn bytes(word: u32, endian: Endian) -> [u8; 4] {
    match endian {
        Endian::Big => word.to_be_bytes(),
        Endian::Little => word.to_le_bytes(),
    }
}

fn assert_trap(word: u32, lhs: u128, rhs: u128, taken: bool) {
    for endian in [Endian::Big, Endian::Little] {
        for in_slot in [false, true] {
            let insn = bytes(word, endian);
            let branch = bytes(0x1500_0002, endian);
            let block = if in_slot {
                lift::lift(0x1000, &branch, Some(&insn), endian)
            } else {
                lift::lift(0x1000, &insn, None, endian)
            }
            .unwrap_or_else(|err| panic!("{word:#010x}: {err}"))
            .block;
            let mut state = State::new(regs::file().len());
            state.regs[regs::gpr(8).index()] = lhs;
            state.regs[regs::gpr(9).index()] = rhs;
            let before = state.regs.clone();
            let mut mem = FlatMemory {
                base: 0,
                bytes: Vec::new(),
            };
            let out = interp::run(&block, &mut state, &mut mem, &mut NoIntrinsics).expect("runs");
            if taken {
                assert_eq!(
                    out.flow,
                    Flow::Trap(TRAP | if in_slot { lift::IN_DELAY } else { 0 })
                );
            } else {
                assert_eq!(out.flow, Flow::Jump);
                assert_eq!(
                    out.next,
                    if !in_slot {
                        0x1004
                    } else if lhs == 0 {
                        0x1008
                    } else {
                        0x100c
                    }
                );
            }
            assert_eq!(state.regs, before);
        }
    }
}

#[test]
fn register_traps_use_the_selected_signed_or_unsigned_comparison() {
    for (funct, yes, no) in [
        (0x30, (0, NEG), (NEG, 0)),
        (0x31, (NEG, 0), (0, NEG)),
        (0x32, (NEG, 0), (0, NEG)),
        (0x33, (0, NEG), (NEG, 0)),
        (0x34, (NEG, NEG), (NEG, 0)),
        (0x36, (NEG, 0), (NEG, NEG)),
    ] {
        let word = (8 << 21) | (9 << 16) | funct;
        assert_trap(word, yes.0, yes.1, true);
        assert_trap(word, no.0, no.1, false);
    }
}

#[test]
fn immediate_traps_sign_extend_even_before_unsigned_comparison() {
    for (selector, immediate, yes, no) in [
        (8, 0, 0, NEG),
        (9, 0xffff, NEG, 0),
        (10, 0, NEG, 0),
        (11, 0xffff, 0, NEG),
        (12, 0xffff, NEG, 0),
        (14, 0xffff, 0, NEG),
    ] {
        let word = (1 << 26) | (8 << 21) | (selector << 16) | immediate;
        assert_trap(word, yes, 0, true);
        assert_trap(word, no, 0, false);
    }
}
