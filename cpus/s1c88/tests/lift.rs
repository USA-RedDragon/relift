//! The S1C88 lifter on the IR interpreter: every template lifts to a block
//! that verifies, undefined opcodes fail to lift, and instructions of each
//! kind (ALU with the decimal and unpack modes, MLT and DIV, the code
//! banks on branches, calls and returns, INT, the exception entries, HALT
//! and SLP, the writes of SC) give the state, clock and exit the Epson
//! manual gives, its own examples where it has them.

mod common;

use common::{Cpu, opts};
use relift_cpu_s1c88::{
    BANK0, ENTRIES, ENTRY, Group, HALF, HALT, LEVEL, LiftError, SLEEP, block_of, has_template,
    lift_bytes, logical, regs,
};

fn bytes(g: Group, code: u8, rest: [u8; 3]) -> Vec<u8> {
    match g {
        Group::Base => vec![code, rest[0], rest[1], rest[2]],
        Group::Ce => vec![0xCE, code, rest[0], rest[1]],
        Group::Cf => vec![0xCF, code, rest[0], rest[1]],
        Group::Accept => unreachable!(),
    }
}

#[test]
fn every_template_lifts_and_verifies() {
    let mut n = 0;
    for g in Group::PAGES {
        for code in 0..=255u8 {
            if g == Group::Base && relift_cpu_s1c88::page(code) != Group::Base {
                continue;
            }
            for at in [0x0100u64, 0x7FFE, 0x1_8000 | 0x1234, 0x7F_8000 | 0x7FFD] {
                let b = bytes(g, code, [0x85, 0x12, 0xF0]);
                let r = lift_bytes(&b, at, &opts());
                if !has_template(g, code) {
                    assert_eq!(
                        r.err(),
                        Some(LiftError::Undefined(g, code)),
                        "{g:?} {code:#04x}"
                    );
                    continue;
                }
                let l = r.unwrap_or_else(|e| panic!("{g:?} {code:#04x} at {at:#x}: {e}"));
                l.block
                    .verify()
                    .unwrap_or_else(|e| panic!("{g:?} {code:#04x}: {e:?}"));
                if l.split {
                    let t = lift_bytes(&b, HALF | at, &opts()).expect("taken half lifts");
                    t.block.verify().expect("taken half verifies");
                }
                n += 1;
            }
        }
    }
    for e in 0..ENTRIES {
        let l = lift_bytes(&[], ENTRY + u64::from(e), &opts()).expect("entry lifts");
        l.block.verify().expect("entry verifies");
    }
    assert_eq!(n, 608 * 4);
}

#[test]
fn block_addresses_follow_the_bank() {
    assert_eq!(block_of(0x1234, 9), 0x1234);
    assert_eq!(block_of(0x9234, 0), BANK0 | 0x1234);
    assert_eq!(logical(BANK0 | 0x1234), (0x9234, 0));
    assert_eq!(block_of(0x9234, 2), 0x1_1234);
    assert_eq!(logical(0x1_1234), (0x9234, 2));
    assert_eq!(logical(0x1234), (0x1234, 0));
    assert_eq!(
        lift_bytes(&[0xFF], ENTRY + 128, &opts()).err(),
        Some(LiftError::Address(ENTRY + 128))
    );
}

fn load(cpu: &mut Cpu, at: u32, code: &[u8]) {
    for (i, b) in code.iter().enumerate() {
        cpu.bus.poke(at + i as u32, *b);
    }
}

/// ADC A,B with each mode: the manual's example table.
#[test]
fn decimal_and_unpack_add() {
    for (sc, a, b, c, r, nvcz) in [
        (0x00u8, 0x18u8, 0x25u8, 0u8, 0x3Du8, 0b0000u8),
        (0x00, 0x30, 0xD0, 0, 0x00, 0b0011),
        (0x00, 0x30, 0x50, 0, 0x80, 0b1100),
        (0x10, 0x18, 0x25, 1, 0x44, 0b0000),
        (0x30, 0x18, 0x25, 1, 0x04, 0b0010),
    ] {
        let mut cpu = Cpu::new();
        load(&mut cpu, 0x100, &[0x09]);
        cpu.set_sc(sc | c << 1);
        cpu.set(regs::BA, u128::from(u16::from(b) << 8 | u16::from(a)));
        assert_eq!(cpu.step(0x100), 0x101);
        assert_eq!(cpu.get(regs::BA) as u8, r, "{a:#x}+{b:#x}");
        assert_eq!(cpu.sc() & 0x0F, nvcz, "{a:#x}+{b:#x} flags");
        assert_eq!(cpu.bus.clock.get(), 8);
    }
}

/// Unpacked ADD A,B: the manual's three examples.
#[test]
fn unpack_add() {
    for (a, b, r, nvcz) in [
        (0x20u8, 0xD0u8, 0x00u8, 0b0001u8),
        (0x2E, 0x53, 0x01, 0b0010),
        (0xC7, 0x52, 0x09, 0b1100),
    ] {
        let mut cpu = Cpu::new();
        load(&mut cpu, 0x100, &[0x01]);
        cpu.set_sc(0x20);
        cpu.set(regs::BA, u128::from(u16::from(b) << 8 | u16::from(a)));
        cpu.step(0x100);
        assert_eq!(cpu.get(regs::BA) as u8, r);
        assert_eq!(cpu.sc() & 0x0F, nvcz, "{a:#x}+{b:#x}");
    }
}

/// NEG A: the manual's examples.
#[test]
fn negate() {
    for (sc, a, r, nvcz) in [
        (0x00u8, 0x57u8, 0xA9u8, 0b1010u8),
        (0x00, 0x00, 0x00, 0b0001),
        (0x00, 0x80, 0x80, 0b1110),
        (0x10, 0x57, 0x43, 0b0010),
        (0x30, 0x57, 0x03, 0b0010),
    ] {
        let mut cpu = Cpu::new();
        load(&mut cpu, 0x100, &[0xCE, 0xA4]);
        cpu.set_sc(sc);
        cpu.set(regs::BA, u128::from(a));
        assert_eq!(cpu.step(0x100), 0x102);
        assert_eq!(cpu.get(regs::BA) as u8, r);
        assert_eq!(cpu.sc() & 0x0F, nvcz, "NEG {a:#x}");
        assert_eq!(cpu.bus.clock.get(), 12);
    }
}

/// MLT and DIV: the manual's examples, and the zero divide's exception.
#[test]
fn multiply_and_divide() {
    for (l, a, hl, nvcz) in [
        (0x00u8, 0x64u8, 0x0000u16, 0b0001u8),
        (0x64, 0x58, 0x2260, 0b0000),
        (0xA5, 0x93, 0x5EBF, 0b0000),
        (0xC8, 0xA5, 0x80E8, 0b1000),
    ] {
        let mut cpu = Cpu::new();
        load(&mut cpu, 0x100, &[0xCE, 0xD8]);
        cpu.set_sc(0x06);
        cpu.set(regs::HL, u128::from(l));
        cpu.set(regs::BA, u128::from(a));
        cpu.step(0x100);
        assert_eq!(cpu.get(regs::HL) as u16, hl);
        assert_eq!(cpu.sc() & 0x0F, nvcz);
        assert_eq!(cpu.bus.clock.get(), 48);
    }
    for (hl, a, out, nvcz) in [
        (0x1A16u16, 0x64u8, 0x4E42u16, 0b0000u8),
        (0x332C, 0x64, 0x0083, 0b1000),
        (0x0000, 0x58, 0x0000, 0b0001),
        (0x0301, 0x02, 0x0301, 0b1100),
    ] {
        let mut cpu = Cpu::new();
        load(&mut cpu, 0x100, &[0xCE, 0xD9]);
        cpu.set(regs::HL, u128::from(hl));
        cpu.set(regs::BA, u128::from(a));
        assert_eq!(cpu.step(0x100), 0x102);
        assert_eq!(cpu.get(regs::HL) as u16, out, "{hl:#x}/{a:#x}");
        assert_eq!(cpu.sc() & 0x0F, nvcz, "{hl:#x}/{a:#x}");
        assert_eq!(cpu.bus.clock.get(), 52);
    }
    let mut cpu = Cpu::new();
    load(&mut cpu, 0x100, &[0xCE, 0xD9]);
    load(&mut cpu, 0x02, &[0x34, 0x12]);
    cpu.set(regs::HL, 0x1234);
    cpu.set(regs::SP, 0x2000);
    cpu.set(regs::CB, 3);
    assert_eq!(cpu.step(0x100), 0x1234);
    assert_eq!(cpu.get(regs::SP), 0x1FFC);
    assert_eq!(cpu.bus.peek(0x1FFF), 3);
    assert_eq!(cpu.bus.peek(0x1FFE), 0x01);
    assert_eq!(cpu.bus.peek(0x1FFD), 0x02);
    assert_eq!(cpu.bus.peek(0x1FFC), cpu.sc());
    assert_eq!(cpu.sc() & 0x0F, 0b1100);
}

/// DJR NZ at logical 0x9000 with NB 2 and CB 1: the manual's two examples.
#[test]
fn branches_load_the_bank() {
    let at = block_of(0x9000, 1);
    let mut cpu = Cpu::new();
    load(&mut cpu, at as u32, &[0xF5, 0xFA]);
    cpu.set(regs::NB, 2);
    cpu.set(regs::CB, 1);
    cpu.set(regs::BA, 0x0500);
    assert_eq!(cpu.step(at), block_of(0x8FFB, 2));
    assert_eq!((cpu.get(regs::CB), cpu.get(regs::NB)), (2, 2));
    assert_eq!(cpu.get(regs::BA), 0x0400);
    assert_eq!(cpu.bus.clock.get(), 16);
    let mut cpu = Cpu::new();
    load(&mut cpu, at as u32, &[0xF5, 0xFA]);
    cpu.set(regs::NB, 2);
    cpu.set(regs::CB, 1);
    cpu.set(regs::BA, 0x0100);
    assert_eq!(cpu.step(at), block_of(0x9002, 1));
    assert_eq!((cpu.get(regs::CB), cpu.get(regs::NB)), (1, 1));
    assert_eq!(cpu.get(regs::FZ), 1);
}

/// JP HL from bank 1 with NB 2 (the manual's example), and a call that
/// returns across banks.
#[test]
fn call_and_return_across_banks() {
    let at = block_of(0x9000, 1);
    let mut cpu = Cpu::new();
    load(&mut cpu, at as u32, &[0xF4]);
    cpu.set(regs::NB, 2);
    cpu.set(regs::CB, 1);
    cpu.set(regs::HL, 0x8765);
    assert_eq!(cpu.step(at), 0x1_0765);
    let at = block_of(0xA06D, 1);
    let mut cpu = Cpu::new();
    load(&mut cpu, at as u32 + 3, &[0xF2, 0x55, 0x00]);
    cpu.set(regs::NB, 2);
    cpu.set(regs::CB, 1);
    cpu.set(regs::SP, 0x2000);
    assert_eq!(cpu.step(at + 3), block_of(0xA0C7, 2));
    assert_eq!(cpu.bus.clock.get(), 24);
    assert_eq!(cpu.get(regs::SP), 0x1FFD);
    assert_eq!(
        [
            cpu.bus.peek(0x1FFF),
            cpu.bus.peek(0x1FFE),
            cpu.bus.peek(0x1FFD)
        ],
        [0x01, 0xA0, 0x73]
    );
    let ret = block_of(0xA110, 2);
    load(&mut cpu, ret as u32, &[0xF8]);
    assert_eq!(cpu.step(ret), block_of(0xA073, 1));
    assert_eq!((cpu.get(regs::CB), cpu.get(regs::NB)), (1, 1));
    assert_eq!(cpu.bus.clock.get(), 24 + 16);
}

/// CARS C taken and not taken: two blocks, the taken half pushes.
#[test]
fn conditional_call() {
    for c in [0u128, 1] {
        let mut cpu = Cpu::new();
        load(&mut cpu, 0x100, &[0xE0, 0x10]);
        cpu.set(regs::FC, c);
        cpu.set(regs::SP, 0x2000);
        cpu.set(regs::NB, 5);
        let next = cpu.step(0x100);
        if c == 1 {
            assert_eq!(next, 0x111);
            assert_eq!(cpu.get(regs::SP), 0x1FFD);
            assert_eq!(cpu.bus.clock.get(), 20);
            assert_eq!(cpu.get(regs::CB), 5);
        } else {
            assert_eq!(next, 0x102);
            assert_eq!(cpu.get(regs::SP), 0x2000);
            assert_eq!(cpu.bus.clock.get(), 8);
            assert_eq!(cpu.get(regs::NB), 0);
        }
    }
}

/// INT [20H] at 0x9000 with NB 2 (the manual's example) and RETE back.
#[test]
fn software_interrupt_and_return() {
    let at = block_of(0x9000, 1);
    let mut cpu = Cpu::new();
    load(&mut cpu, at as u32, &[0xFC, 0x20]);
    load(&mut cpu, 0x20, &[0xCD, 0xAB]);
    cpu.set(regs::NB, 2);
    cpu.set(regs::CB, 1);
    cpu.set(regs::SP, 0x0000);
    cpu.set(regs::EP, 3);
    cpu.set_sc(0x5A);
    assert_eq!(cpu.step(at), block_of(0xABCD, 2));
    assert_eq!(cpu.get(regs::SP), 0xFFFC);
    assert_eq!(
        [0xFFFCu32, 0xFFFD, 0xFFFE, 0xFFFF].map(|a| cpu.bus.peek(a)),
        [0x5A, 0x02, 0x90, 0x01]
    );
    assert_eq!(cpu.bus.clock.get(), 32);
    let h = block_of(0xABCD, 2);
    load(&mut cpu, h as u32, &[0xF9]);
    cpu.set_sc(0);
    assert_eq!(cpu.step(h), at + 2);
    assert_eq!(cpu.sc(), 0x5A);
    assert_eq!(cpu.get(regs::SP), 0);
    assert!(
        cpu.bus
            .calls
            .borrow()
            .iter()
            .any(|(n, a)| *n == LEVEL && a[0] == 1)
    );
}

/// An exception entry: CB, the return address and SC pushed, the level
/// set, the vector read in bank 0.
#[test]
fn exception_entry() {
    let mut cpu = Cpu::new();
    load(&mut cpu, 0x0C, &[0x02, 0x21]);
    cpu.set(regs::PC, 0x9123);
    cpu.set(regs::CB, 7);
    cpu.set(regs::SP, 0x1000);
    cpu.set(regs::LVL, 2);
    cpu.set_sc(0x03);
    let l = lift_bytes(&[], ENTRY + 6, &opts()).unwrap();
    assert_eq!(cpu.run(&l), 0x2102);
    assert_eq!(
        [0x0FFFu32, 0x0FFE, 0x0FFD, 0x0FFC].map(|a| cpu.bus.peek(a)),
        [7, 0x91, 0x23, 0x03]
    );
    assert_eq!(cpu.sc(), 0x83);
    assert_eq!(cpu.bus.clock.get(), 32);
}

/// HALT and SLP call the per-CPU layer after their clocks; LD SC,#nn
/// tells it the new level.
#[test]
fn halt_sleep_and_level() {
    for (code, name) in [([0xCEu8, 0xAE], HALT), ([0xCE, 0xAF], SLEEP)] {
        let mut cpu = Cpu::new();
        load(&mut cpu, 0x100, &code);
        assert_eq!(cpu.step(0x100), 0x102);
        assert_eq!(cpu.bus.calls.borrow()[0].0, name);
        assert_eq!(cpu.bus.clock.get(), 12);
    }
    let mut cpu = Cpu::new();
    load(&mut cpu, 0x100, &[0x9F, 0xC0]);
    cpu.step(0x100);
    assert_eq!(cpu.bus.calls.borrow()[0], (LEVEL, vec![3]));
}

/// The data addresses: pages, the signed displacements, [BR:ll].
#[test]
fn data_addresses() {
    let mut cpu = Cpu::new();
    load(&mut cpu, 0x100, &[0xCE, 0x40, 0xFE]);
    cpu.set(regs::IX, 0x0001);
    cpu.set(regs::XP, 0x12);
    cpu.bus.poke(0x12_FFFF, 0x5A);
    cpu.step(0x100);
    assert_eq!(cpu.get(regs::BA) as u8, 0x5A);
    assert_eq!(cpu.bus.clock.get(), 16);
    let mut cpu = Cpu::new();
    load(&mut cpu, 0x100, &[0x44, 0x34]);
    cpu.set(regs::BR, 0x56);
    cpu.set(regs::EP, 0x07);
    cpu.bus.poke(0x07_5634, 0xA5);
    cpu.step(0x100);
    assert_eq!(cpu.get(regs::BA) as u8, 0xA5);
    assert_eq!(cpu.bus.log.borrow()[0], (false, 0x07_5634, 0xA5, 8));
    assert_eq!(cpu.bus.clock.get(), 12);
}

/// Bus timing: the instruction bytes take one bus cycle each, then the
/// reads, then the writes.
#[test]
fn accesses_follow_the_fetches() {
    let mut cpu = Cpu::new();
    load(&mut cpu, 0x100, &[0xCE, 0x05, 0x11]);
    cpu.set(regs::HL, 0x3000);
    cpu.bus.poke(0x3000, 0x22);
    cpu.step(0x100);
    assert_eq!(
        *cpu.bus.log.borrow(),
        vec![(false, 0x3000, 0x22, 12), (true, 0x3000, 0x33, 16)]
    );
    assert_eq!(cpu.bus.clock.get(), 20);
}
