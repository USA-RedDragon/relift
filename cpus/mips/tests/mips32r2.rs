use relift_cpu_mips::mips32r2::{lift, regs};
use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};
use relift_ir::{Endian, Flow, Op, Width};

fn bytes(word: u32, endian: Endian) -> [u8; 4] {
    match endian {
        Endian::Big => word.to_be_bytes(),
        Endian::Little => word.to_le_bytes(),
    }
}

#[test]
fn startup_slice_executes_with_both_byte_orders() {
    const BASE: u32 = 0x9000_0000;
    for endian in [Endian::Big, Endian::Little] {
        let mut state = State::new(regs::file().len());
        let mut mem = FlatMemory {
            base: u64::from(BASE),
            bytes: bytes(0x8123_4567, endian).to_vec(),
        };
        let mut run = |pc, word, slot: Option<u32>| {
            let slot = slot.map(|w| bytes(w, endian));
            let lifted = lift::lift(
                pc,
                &bytes(word, endian),
                slot.as_ref().map(|w| &w[..]),
                endian,
            )
            .expect("MIPS32r2 startup word lifts");
            let block = lifted.block;
            assert_eq!(block.addr_width, Width::W32);
            assert!(
                !block
                    .insts
                    .iter()
                    .any(|i| matches!(i.op, Op::Tick(_) | Op::TickIf(..)))
            );
            let out = interp::run(&block, &mut state, &mut mem, &mut NoIntrinsics).expect("runs");
            (out.next, out.flow, state.regs.clone())
        };
        run(0x1000, 0x3c08_9000, None);
        run(0x1004, 0x2508_fffc, None);
        let (_, _, gpr) = run(0x1008, 0x8d09_0004, None);
        assert_eq!(gpr[regs::gpr(9).index()], 0x8123_4567);
        let (next, _, gpr) = run(0x100c, 0x1520_0003, Some(0x2409_0000));
        assert_eq!(next, 0x101c);
        assert_eq!(gpr[regs::gpr(9).index()], 0);
        let (next, _, gpr) = run(0x101c, 0x1520_fffb, Some(0x2409_0001));
        assert_eq!(next, 0x1024);
        assert_eq!(gpr[regs::gpr(9).index()], 1);
        let (next, _, gpr) = run(0xffff_fffc, 0x1520_fffe, Some(0x0009_5040));
        assert_eq!(next, 0xffff_fff8);
        assert_eq!(gpr[regs::gpr(10).index()], 2);
        let (_, flow, gpr) = run(0x1024, 0x8d09_0005, None);
        assert_eq!(flow, Flow::Trap(lift::ADDRESS_ERROR_LOAD));
        assert_eq!(gpr[regs::gpr(9).index()], 1);
        let (_, flow, _) = run(0x1028, 0x1520_0002, Some(0x8d09_0005));
        assert_eq!(flow, Flow::Trap(lift::ADDRESS_ERROR_LOAD | lift::IN_DELAY));
        run(0x102c, 0x2400_0001, None);
        let (_, _, gpr) = run(0x1030, 0, None);
        assert_eq!(gpr[0], 0);
        let (next, flow, _) = run(0xffff_fffc, 0x0001_234c, None);
        assert_eq!((next, flow), (0, Flow::Trap(lift::SYSCALL)));
    }
}

#[test]
fn conditional_moves_preserve_or_replace_the_destination() {
    for endian in [Endian::Big, Endian::Little] {
        for (funct, zero) in [(0x0a, true), (0x0b, false)] {
            for rt in [0, 9] {
                for rd in [0, 8, 9, 10] {
                    for predicate in [0, 0x8000_0000] {
                        let word = (8 << 21) | (rt << 16) | (rd << 11) | funct;
                        let lifted = lift::lift(0x1000, &bytes(word, endian), None, endian)
                            .unwrap_or_else(|err| panic!("conditional move {word:#010x}: {err}"));
                        let mut state = State::new(regs::file().len());
                        state.regs[8] = 0x89ab_4567;
                        state.regs[9] = predicate;
                        state.regs[10] = 42;
                        let mut want = state.regs.clone();
                        if rd != 0 && (rt == 0 || predicate == 0) == zero {
                            want[rd as usize] = want[8];
                        }
                        let mut mem = FlatMemory {
                            base: 0,
                            bytes: vec![],
                        };
                        let out =
                            interp::run(&lifted.block, &mut state, &mut mem, &mut NoIntrinsics)
                                .expect("conditional move runs");
                        assert_eq!(out.next, 0x1004);
                        assert_eq!(state.regs, want, "{endian:?} {word:#010x}");
                        assert!(!lifted.block.insts.iter().any(|i| {
                            matches!(i.op, Op::Tick(_) | Op::TickIf(..) | Op::Intrinsic(_))
                        }));
                    }
                }
            }
        }
    }
}

fn memory_word(opcode: u32, target: u32, offset: i16) -> u32 {
    (opcode << 26) | (8 << 21) | (target << 16) | u32::from(offset as u16)
}

#[test]
fn partial_words_lift_for_every_offset_and_byte_order() {
    for endian in [Endian::Big, Endian::Little] {
        for opcode in [0x22, 0x26, 0x2a, 0x2e] {
            for offset in -4..0 {
                let word = memory_word(opcode, 9, offset);
                let lifted = lift::lift(0x1000, &bytes(word, endian), None, endian)
                    .unwrap_or_else(|err| panic!("partial memory word {word:#010x}: {err}"));
                assert!(lifted.block.verify().is_ok());
            }
        }
    }
}

fn run_memory(
    endian: Endian,
    word: u32,
    in_slot: bool,
    state: &mut State,
    mem: &mut FlatMemory,
) -> Flow {
    let (first, slot) = if in_slot {
        (0x1520_0003, Some(bytes(word, endian)))
    } else {
        (word, None)
    };
    let lifted = lift::lift(
        0x1000,
        &bytes(first, endian),
        slot.as_ref().map(|word| &word[..]),
        endian,
    )
    .unwrap_or_else(|err| panic!("memory word {word:#010x} did not lift: {err}"));
    interp::run(&lifted.block, state, mem, &mut NoIntrinsics)
        .expect("memory block runs")
        .flow
}

#[test]
fn aligned_loads_extend_values_in_both_byte_orders() {
    for endian in [Endian::Big, Endian::Little] {
        let mut state = State::new(regs::file().len());
        let mut mem = FlatMemory {
            base: 0xffff_fffc,
            bytes: bytes(0x8123_a567, endian).to_vec(),
        };
        state.regs[8] = 0xffff_fffc;
        for (opcode, offset, be, le) in [
            (0x20, 0, 0xffff_ff81, 0x67),
            (0x24, 0, 0x81, 0x67),
            (0x20, 1, 0x23, 0xffff_ffa5),
            (0x21, 0, 0xffff_8123, 0xffff_a567),
            (0x25, 0, 0x8123, 0xa567),
        ] {
            run_memory(
                endian,
                memory_word(opcode, 9, offset),
                false,
                &mut state,
                &mut mem,
            );
            assert_eq!(state.regs[9], if endian == Endian::Big { be } else { le });
        }
        run_memory(endian, memory_word(0x21, 0, 0), false, &mut state, &mut mem);
        assert_eq!(state.regs[0], 0);
    }
}

#[test]
fn aligned_stores_narrow_values_at_wrapped_addresses_in_both_byte_orders() {
    for endian in [Endian::Big, Endian::Little] {
        let mut state = State::new(regs::file().len());
        let mut mem = FlatMemory {
            base: 0,
            bytes: vec![0x55; 8],
        };
        state.regs[8] = 0xffff_ffff;
        state.regs[9] = 0x8123_a567;
        for (opcode, offset, be, le) in [
            (0x28, 2, [0x55, 0x67, 0x55, 0x55], [0x55, 0x67, 0x55, 0x55]),
            (0x29, 3, [0x55, 0x55, 0xa5, 0x67], [0x55, 0x55, 0x67, 0xa5]),
            (0x2b, 1, [0x81, 0x23, 0xa5, 0x67], [0x67, 0xa5, 0x23, 0x81]),
        ] {
            mem.bytes.fill(0x55);
            run_memory(
                endian,
                memory_word(opcode, 9, offset),
                false,
                &mut state,
                &mut mem,
            );
            let expected = if endian == Endian::Big { be } else { le };
            assert_eq!(mem.bytes, [expected, [0x55; 4]].concat());
        }
        state.regs[8] = 4;
        run_memory(endian, memory_word(0x2b, 0, -4), true, &mut state, &mut mem);
        assert_eq!(mem.bytes, [0, 0, 0, 0, 0x55, 0x55, 0x55, 0x55]);
    }
}

#[test]
fn misaligned_accesses_stop_before_touching_memory_or_destination() {
    const ADDRESS_ERROR_STORE: u32 = 0x1005;
    for endian in [Endian::Big, Endian::Little] {
        let mut state = State::new(regs::file().len());
        let mut mem = FlatMemory {
            base: 0x2000,
            bytes: vec![0x55; 4],
        };
        state.regs[8] = 0x2000;
        state.regs[9] = 0x8123_a567;
        for (opcode, trap) in [
            (0x21, lift::ADDRESS_ERROR_LOAD),
            (0x25, lift::ADDRESS_ERROR_LOAD),
            (0x29, ADDRESS_ERROR_STORE),
            (0x2b, ADDRESS_ERROR_STORE),
        ] {
            for (in_slot, delay) in [(false, 0), (true, lift::IN_DELAY)] {
                let word = memory_word(opcode, 9, 3);
                assert_eq!(
                    run_memory(endian, word, in_slot, &mut state, &mut mem),
                    Flow::Trap(trap | delay)
                );
                assert_eq!(state.regs[9], 0x8123_a567);
                assert_eq!(mem.bytes, [0x55; 4]);
            }
        }
    }
}

#[test]
fn bad_forms_and_missing_delay_slots_have_named_stops() {
    let err = |word: &[u8], slot: Option<&[u8]>| match lift::lift(0x1000, word, slot, Endian::Big) {
        Ok(_) => panic!("instruction unexpectedly lifted"),
        Err(err) => err.to_string(),
    };
    assert!(err(&[0xff; 4], None).contains("unsupported MIPS32r2"));
    assert!(err(&0x1520_0001_u32.to_be_bytes(), None).contains("missing delay slot"));
    assert!(err(&0x1520_0001_u32.to_be_bytes(), Some(&[0; 3])).contains("truncated"));
    assert!(
        err(
            &0x1520_0001_u32.to_be_bytes(),
            Some(&0x1520_0001_u32.to_be_bytes())
        )
        .contains("BNE in delay slot")
    );
    assert!(
        err(
            &0x1520_0001_u32.to_be_bytes(),
            Some(&0x0000_000c_u32.to_be_bytes())
        )
        .contains("SYSCALL in delay slot")
    );
}
