use relift_cpu_mips::mips32r2::{lift, regs};
use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};
use relift_ir::{Endian, Flow};

fn execute(endian: Endian, word: u32, lhs: u32, rhs: u32) -> (Flow, u128) {
    let bytes = match endian {
        Endian::Big => word.to_be_bytes(),
        Endian::Little => word.to_le_bytes(),
    };
    let block = lift::lift(0x1000, &bytes, None, endian)
        .unwrap_or_else(|error| panic!("{word:#010x}: {error}"))
        .block;
    let mut state = State::new(regs::file().len());
    state.regs[8] = u128::from(lhs);
    state.regs[9] = u128::from(rhs);
    state.regs[10] = 0x1234_5678;
    let mut memory = FlatMemory {
        base: 0,
        bytes: Vec::new(),
    };
    let result = interp::run(&block, &mut state, &mut memory, &mut NoIntrinsics).expect("runs");
    (result.flow, state.regs[10])
}

#[test]
fn word_arithmetic_logic_and_comparisons_preserve_low_bits() {
    let register = (8 << 21) | (9 << 16) | (10 << 11);
    let immediate = (8 << 21) | (10 << 16);
    let cases: [(u32, u32, u32, u32); 21] = [
        (register | 0x20, 100, 23, 123),
        (register | 0x21, 0xffff_ffff, 2, 1),
        (register | 0x22, 100, 23, 77),
        (register | 0x23, 1, 2, 0xffff_ffff),
        (register | 0x24, 0x0101_0101, 0x0100_0100, 0x0100_0100),
        (register | 0x25, 0x0101_0101, 0x1100_1100, 0x1101_1101),
        (register | 0x26, 0x0101_0101, 0x1100_1100, 0x1001_1001),
        (register | 0x27, 0x0101_0101, 0x1100_1100, 0xeefe_eefe),
        (register | 0x2a, u32::MAX, 1, 1),
        (register | 0x2b, u32::MAX, 1, 0),
        ((8 << 26) | immediate | 0xfffe, 10, 0, 8),
        ((10 << 26) | immediate | 0xffff, 0xffff_fffe, 0, 1),
        ((11 << 26) | immediate | 0xffff, 0x8000_0000, 0, 1),
        ((12 << 26) | immediate | 0x8001, 0xffff_ffff, 0, 0x8001),
        ((13 << 26) | immediate | 0x8001, 0x1000_0000, 0, 0x1000_8001),
        ((14 << 26) | immediate | 0x8001, 0xffff_0000, 0, 0xffff_8001),
        ((28 << 26) | register | 2, 0x8000_0001, 3, 0x8000_0003),
        (
            (28 << 26) | (8 << 21) | (10 << 16) | (10 << 11) | 0x20,
            0,
            0,
            32,
        ),
        (
            (28 << 26) | (8 << 21) | (10 << 16) | (10 << 11) | 0x20,
            0x0000_1000,
            0,
            19,
        ),
        (
            (28 << 26) | (8 << 21) | (10 << 16) | (10 << 11) | 0x21,
            u32::MAX,
            0,
            32,
        ),
        (
            (28 << 26) | (8 << 21) | (10 << 16) | (10 << 11) | 0x21,
            0xffff_0fff,
            0,
            16,
        ),
    ];
    for endian in [Endian::Big, Endian::Little] {
        for (word, lhs, rhs, expected) in cases {
            assert_eq!(
                execute(endian, word, lhs, rhs),
                (Flow::Jump, u128::from(expected)),
                "{word:#010x}"
            );
        }
    }
}

#[test]
fn signed_overflow_stops_before_writing_the_destination() {
    let register = (8 << 21) | (9 << 16) | (10 << 11);
    let immediate = (8 << 26) | (8 << 21) | (10 << 16);
    for endian in [Endian::Big, Endian::Little] {
        for (word, lhs, rhs) in [
            (register | 0x20, 0x7fff_ffff, 1),
            (register | 0x20, 0x8000_0000, u32::MAX),
            (register | 0x22, 0x8000_0000, 1),
            (register | 0x22, 0x7fff_ffff, u32::MAX),
            (immediate | 1, 0x7fff_ffff, 0),
            (immediate | 0xffff, 0x8000_0000, 0),
        ] {
            assert_eq!(
                execute(endian, word, lhs, rhs),
                (Flow::Trap(0x100c), 0x1234_5678),
                "{word:#010x}"
            );
        }
    }
}
