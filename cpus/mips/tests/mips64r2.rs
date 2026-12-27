use relift_cpu_mips::mips64r2::{lift, regs};
use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};
use relift_ir::{Block, Endian, Flow, Width};

fn bytes(word: u32, endian: Endian) -> [u8; 4] {
    match endian {
        Endian::Big => word.to_be_bytes(),
        Endian::Little => word.to_le_bytes(),
    }
}

fn block(pc: u64, word: u32, slot: Option<u32>, endian: Endian, width: Width) -> Block {
    let slot = slot.map(|word| bytes(word, endian));
    lift::lift(
        pc,
        &bytes(word, endian),
        slot.as_ref().map(|b| &b[..]),
        endian,
        width,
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

#[test]
fn delays_and_unknown_words_have_named_stops() {
    use lift::LiftError;
    use relift_cpu_mips::mips64r2::decode::{self, Encoding};

    let lifted = |word: u32, slot: Option<&[u8]>| {
        lift::lift(0x1000, &word.to_be_bytes(), slot, Endian::Big, Width::W64)
    };
    let bne = 0x158d_0003u32;
    let syscall = 0x0000_000cu32;
    let outside_slice = 0x0000_0005u32;
    let nop = [0; 4];
    assert!(decode::decode(bne).expect("BNE").has_delay_slot());
    assert!(!decode::decode(syscall).expect("SYSCALL").has_delay_slot());
    assert_eq!(lifted(bne, None).err(), Some(LiftError::MissingDelaySlot));
    assert_eq!(
        lifted(bne, Some(&nop[..3])).err(),
        Some(LiftError::Truncated)
    );
    assert_eq!(
        lifted(bne, Some(&bne.to_be_bytes())).err(),
        Some(LiftError::InDelaySlot(Encoding::Bne))
    );
    assert_eq!(
        lifted(bne, Some(&syscall.to_be_bytes())).err(),
        Some(LiftError::InDelaySlot(Encoding::Syscall))
    );
    for result in [
        lifted(outside_slice, None),
        lifted(bne, Some(&outside_slice.to_be_bytes())),
    ] {
        let err = result.err().expect("outside startup slice");
        assert_eq!(err, LiftError::Unsupported(outside_slice));
        assert_eq!(err.to_string(), "unsupported MIPS64r2 word 0x00000005");
    }
    let lifted = lifted(bne, Some(&nop)).expect("branch and nop");
    assert_eq!(lifted.encs, [Encoding::Bne, Encoding::Sll]);
    assert!(
        lifted
            .block
            .insts
            .iter()
            .all(|i| !matches!(i.op, relift_ir::Op::Tick(..) | relift_ir::Op::TickIf(..)))
    );
}

#[test]
fn stack_bytes_follow_endian_and_misaligned_delay_load_traps() {
    for endian in [Endian::Big, Endian::Little] {
        for (word, width, data, expected) in [
            (
                0x8fac_0000,
                Width::W32,
                vec![0x80, 0x12, 0x34, 0x80],
                match endian {
                    Endian::Big => 0xffff_ffff_8012_3480,
                    Endian::Little => 0xffff_ffff_8034_1280,
                },
            ),
            (
                0xdfac_0000,
                Width::W64,
                vec![0x81, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc, 0xde],
                match endian {
                    Endian::Big => 0x8112_3456_789a_bcde,
                    Endian::Little => 0xdebc_9a78_5634_1281,
                },
            ),
        ] {
            let mut state = State::new(regs::file().len());
            let mut mem = FlatMemory {
                base: 0x2000,
                bytes: data,
            };
            let load = block(0x1000, word, None, endian, width);
            state.regs[29] = 0x2000;
            interp::run(&load, &mut state, &mut mem, &mut NoIntrinsics).expect("aligned load");
            assert_eq!(state.regs[12], expected);
            state.regs[29] = 0x2001;
            let fault = interp::run(&load, &mut state, &mut mem, &mut NoIntrinsics)
                .expect("alignment trap");
            assert_eq!(fault.flow, Flow::Trap(lift::ADDRESS_ERROR_LOAD));
            let branch = block(0x1000, 0x1400_0003, Some(word), endian, width);
            let fault = interp::run(&branch, &mut state, &mut mem, &mut NoIntrinsics)
                .expect("slot alignment trap");
            assert_eq!(
                fault.flow,
                Flow::Trap(lift::ADDRESS_ERROR_LOAD | lift::IN_DELAY)
            );
            assert_eq!(state.regs[12], expected);
        }
    }
}

#[test]
fn wide_pc_wraps_entering_delay_slot() {
    let branch = block(u64::MAX - 3, 0x1400_0003, Some(0), Endian::Big, Width::W64);
    let mut state = State::new(regs::file().len());
    let mut mem = FlatMemory {
        base: 0,
        bytes: vec![],
    };
    let exit = interp::run(&branch, &mut state, &mut mem, &mut NoIntrinsics).expect("wraps");
    assert_eq!(exit.next, 4);
}
