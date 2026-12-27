use relift_cpu_mips::mips32r2::{lift, regs};
use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};
use relift_ir::{Block, Endian, Flow, Width};

fn bytes(word: u32, endian: Endian) -> [u8; 4] {
    match endian {
        Endian::Big => word.to_be_bytes(),
        Endian::Little => word.to_le_bytes(),
    }
}

fn block(pc: u64, word: u32, slot: Option<u32>, endian: Endian, _: Width) -> Block {
    let slot = slot.map(|word| bytes(word, endian));
    lift::lift(
        pc as u32,
        &bytes(word, endian),
        slot.as_ref().map(|b| &b[..]),
        endian,
    )
    .unwrap_or_else(|e| panic!("startup word {word:#010x}: {e}"))
    .block
}

#[test]
fn startup_wide_shift_and_add_then_signed_word_add() {
    for endian in [Endian::Big, Endian::Little] {
        for width in [Width::W32, Width::W64] {
            let mut state = State::new(regs::file().len());
            let mut mem = FlatMemory {
                base: 0,
                bytes: vec![],
            };
            state.regs[13] = 1;
            for (word, reg, expected) in [
                (0x000d_603c, 12, 0x1_0000_0000),
                (0x658c_0009, 12, 0x1_0000_0009),
                (0x000c_703e, 14, 1),
                (0x258c_0000, 12, 9),
                (0x3c05_8000, 5, 0xffff_ffff_8000_0000),
                (0x24a5_ffff, 5, 0x7fff_ffff),
                (0x24a5_0001, 5, 0xffff_ffff_8000_0000),
                (0x0005_2c38, 5, 0xffff_8000_0000_0000),
            ] {
                let block = block(0x1000, word, None, endian, width);
                interp::run(&block, &mut state, &mut mem, &mut NoIntrinsics).expect("runs");
                assert_eq!(state.regs[reg], expected, "{word:#010x}");
            }
        }
    }
}

#[test]
fn startup_stack_load_uses_abi_address_width_and_sail_data_width() {
    for endian in [Endian::Big, Endian::Little] {
        for (width, word, base, data, expected) in [
            (
                Width::W32,
                0x8fac_0004,
                0,
                vec![0x80; 4],
                0xffff_ffff_8080_8080,
            ),
            (
                Width::W64,
                0xdfac_0008,
                0x1_0000_0000,
                vec![0x81; 8],
                0x8181_8181_8181_8181,
            ),
        ] {
            let mut state = State::new(regs::file().len());
            state.regs[29] = if width == Width::W32 {
                0x1_ffff_fffc
            } else {
                0xffff_fff8
            };
            let mut mem = FlatMemory { base, bytes: data };
            let block = block(0x1000, word, None, endian, width);
            interp::run(&block, &mut state, &mut mem, &mut NoIntrinsics).expect("stack load runs");
            assert_eq!(state.regs[12], expected);
        }
    }
}

#[test]
fn branch_compares_full_gprs_before_slot_and_wraps_at_abi_width() {
    for endian in [Endian::Big, Endian::Little] {
        for width in [Width::W32, Width::W64] {
            let branch = block(0xffff_fffc, 0x158d_0003, Some(0x240c_0001), endian, width);
            assert_eq!(branch.len, 8);
            let mut state = State::new(regs::file().len());
            let mut mem = FlatMemory {
                base: 0,
                bytes: vec![],
            };
            for (lhs, next) in [(0x1_0000_0001, 12), (1, 4)] {
                state.regs[12] = lhs;
                state.regs[13] = 1;
                let exit = interp::run(&branch, &mut state, &mut mem, &mut NoIntrinsics)
                    .expect("branch runs");
                assert_eq!(
                    exit.next,
                    if width == Width::W32 {
                        next
                    } else {
                        0x1_0000_0000 + next
                    }
                );
                assert_eq!(state.regs[12], 1);
            }
        }
    }
}

#[test]
fn standalone_syscall_is_trap_zero_and_keeps_wide_continuation() {
    let block = block(0x1_0000_1000, 0x0000_000c, None, Endian::Little, Width::W64);
    assert_eq!(block.exit.flow, Flow::Trap(0));
    assert_eq!(block.exit.next, relift_ir::Next::Const(0x1_0000_1004));
}
