use relift_cpu_mips::mips32r2::lift;
use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};
use relift_ir::{Endian, Flow, Width};

const ORDERS: [Endian; 2] = [Endian::Big, Endian::Little];

fn bytes(word: u32, endian: Endian) -> [u8; 4] {
    match endian {
        Endian::Big => word.to_be_bytes(),
        Endian::Little => word.to_le_bytes(),
    }
}

fn run(endian: Endian, state: &mut State, word: u32, slot: Option<u32>) -> Flow {
    let slot = slot.map(|word| bytes(word, endian));
    let lifted = lift::lift(
        0x1000,
        &bytes(word, endian),
        slot.as_ref().map(|word| &word[..]),
        endian,
    )
    .unwrap_or_else(|err| panic!("word {word:#010x} slot {slot:?} did not lift: {err}"));
    let mut mem = FlatMemory {
        base: 0,
        bytes: Vec::new(),
    };
    interp::run(&lifted.block, state, &mut mem, &mut NoIntrinsics)
        .expect("arithmetic runs")
        .flow
}

fn check_pair(endian: Endian, opcode: u32, lhs: u32, rhs: u32, hi: u32, lo: u32) {
    let mut state = State::new(34);
    state.regs[8] = u128::from(lhs);
    state.regs[9] = u128::from(rhs);
    state.regs[32] = 0x4444;
    state.regs[33] = 0x5555;
    run(endian, &mut state, (8 << 21) | (9 << 16) | opcode, None);
    let expected = [u128::from(hi), u128::from(lo)];
    assert_eq!([state.regs[32], state.regs[33]], expected);
    run(endian, &mut state, 0x0000_5010, None);
    run(endian, &mut state, 0x0000_5812, None);
    assert_eq!([state.regs[10], state.regs[11]], expected);
    assert_eq!(
        [state.regs[8], state.regs[9]],
        [u128::from(lhs), u128::from(rhs)]
    );
}

#[test]
fn moves_use_distinct_32_bit_hi_lo_slots_and_leave_zero_unchanged() {
    for endian in ORDERS {
        let mut state = State::new(34);
        state.regs[8] = 0x8123_4567;
        state.regs[9] = 0xfedc_ba98;
        run(endian, &mut state, 0x0100_0011, None);
        run(endian, &mut state, 0x1400_0001, Some(0x0120_0013));
        run(endian, &mut state, 0x0000_0010, None);
        run(endian, &mut state, 0x0000_5010, None);
        run(endian, &mut state, 0x0000_5812, None);
        assert_eq!(state.regs[0], 0);
        assert_eq!(&state.regs[10..12], &[0x8123_4567, 0xfedc_ba98]);
        assert_eq!(&state.regs[32..34], &[0x8123_4567, 0xfedc_ba98]);
        let declarations = relift_cpu_mips::mips32r2::regs::file().decls();
        assert_eq!(declarations.len(), 34);
        assert_eq!(
            (declarations[32].name, declarations[32].width),
            ("HI", Width::W32)
        );
        assert_eq!(
            (declarations[33].name, declarations[33].width),
            ("LO", Width::W32)
        );
    }
}

#[test]
fn multiply_keeps_both_halves_of_signed_and_unsigned_products() {
    for endian in ORDERS {
        check_pair(endian, 0x18, u32::MAX - 6, 3, u32::MAX, 0xffff_ffeb);
        check_pair(endian, 0x19, u32::MAX, u32::MAX, 0xffff_fffe, 1);
    }
}

#[test]
fn divide_uses_round_toward_zero_for_signed_and_unsigned_values() {
    for endian in ORDERS {
        check_pair(endian, 0x1a, 0xffff_fff9, 3, u32::MAX, 0xffff_fffe);
        check_pair(endian, 0x1a, 7, 0xffff_fffd, 1, 0xffff_fffe);
        check_pair(endian, 0x1b, 0xffff_fff9, 3, 0, 0x5555_5553);
    }
}

#[test]
fn signed_divide_overflow_keeps_the_low_word_of_sails_quotient() {
    for endian in ORDERS {
        check_pair(endian, 0x1a, 0x8000_0000, u32::MAX, 0, 0x8000_0000);
    }
}

#[test]
fn zero_divisor_stops_without_writing_hi_or_lo() {
    const DIVISION_BY_ZERO: u32 = 0x2000;
    for endian in ORDERS {
        for opcode in [0x1a, 0x1b] {
            let mut state = State::new(34);
            state.regs[8] = 0xffff_ffe9;
            state.regs[32] = 0x4444;
            state.regs[33] = 0x5555;
            let word = (8 << 21) | (9 << 16) | opcode;
            assert_eq!(
                run(endian, &mut state, word, None),
                Flow::Trap(DIVISION_BY_ZERO)
            );
            assert_eq!(&state.regs[32..34], &[0x4444, 0x5555]);
            assert_eq!(
                run(endian, &mut state, 0x1400_0001, Some(word)),
                Flow::Trap(DIVISION_BY_ZERO | lift::IN_DELAY),
            );
            assert_eq!(&state.regs[32..34], &[0x4444, 0x5555]);
        }
    }
}
