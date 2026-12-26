//! The TLCS-900/H lifter on the IR interpreter: every template lifts to a
//! block that verifies, with every addressing mode, undefined opcodes fail
//! to lift, and known instructions of each kind (loads, ALU and flags, the
//! register banks, block transfers, multiply and divide, conditional call
//! and return, SWI, interrupt entries, `HALT`) give the state, clock and
//! exit that the data book and ares give.

use std::cell::{Cell, RefCell};

use relift_cpu_tlcs900h::{
    ENTRIES, ENTRY, Group, HALF, HALT, IFF, LiftError, Lifted, Options, decode, has_template,
    lift_bytes, regs,
};
use relift_ir::interp::{self, Devices, Error, Fault, FlatMemory, GuestMemory, Intrinsics, State};
use relift_ir::{Flow, IoMap, Next, Op, Reg};

fn opts() -> Options {
    Options::new(IoMap::memory())
}

/// The machine around the CPU: a clock and the intrinsics seen. Memory is
/// all RAM.
#[derive(Default)]
struct Machine {
    clock: Cell<u64>,
    calls: RefCell<Vec<&'static str>>,
}

struct Dev<'a>(&'a Machine);

impl Devices for Dev<'_> {
    fn tick(&mut self, cycles: u64) {
        self.0.clock.set(self.0.clock.get() + cycles);
    }

    fn map(&self) -> &IoMap {
        static MAP: IoMap = IoMap::memory();
        &MAP
    }

    fn io_read(&mut self, _m: &mut dyn GuestMemory, addr: u64, _b: &mut [u8]) -> Result<(), Fault> {
        Err(Fault {
            addr,
            size: 1,
            write: false,
        })
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, _d: &[u8]) -> Result<(), Fault> {
        Err(Fault {
            addr,
            size: 1,
            write: true,
        })
    }

    fn sync(
        &mut self,
        _s: &mut State,
        _m: &mut dyn GuestMemory,
        _n: u64,
    ) -> Result<Option<u64>, Error> {
        Ok(None)
    }
}

struct Calls<'a>(&'a Machine);

impl Intrinsics for Calls<'_> {
    fn call(&mut self, name: &'static str, _args: &[u128]) -> Result<u128, Error> {
        self.0.calls.borrow_mut().push(name);
        Ok(0)
    }
}

struct Cpu {
    st: State,
    mem: FlatMemory,
    m: Machine,
}

impl Cpu {
    fn new(code: &[u8]) -> Cpu {
        let mut bytes = vec![0u8; 0x100_0000];
        bytes[..code.len()].copy_from_slice(code);
        Cpu {
            st: State::new(regs::DECLS.len()),
            mem: FlatMemory { base: 0, bytes },
            m: Machine::default(),
        }
    }

    fn set(&mut self, r: Reg, v: u128) {
        self.st.regs[r.index()] = v;
    }

    fn get(&self, r: Reg) -> u128 {
        self.st.regs[r.index()]
    }

    fn clock(&self) -> u64 {
        self.m.clock.get()
    }

    fn run(&mut self, l: &Lifted) -> u64 {
        interp::run_verified(
            &l.block,
            &mut self.st,
            &mut self.mem,
            &mut Calls(&self.m),
            &mut Dev(&self.m),
        )
        .expect("runs")
        .next
    }

    /// Lifts and runs the instruction at `pc` (with its taken continuation)
    /// and gives the next pc.
    fn step(&mut self, pc: u32) -> u64 {
        let mut at = u64::from(pc);
        loop {
            let a = pc as usize;
            let bytes: Vec<u8> = (0..12)
                .map(|i| self.mem.bytes[(a + i) & 0xFF_FFFF])
                .collect();
            let l = lift_bytes(&bytes, at, &opts()).expect("lifts");
            let next = self.run(&l);
            if next == HALF | u64::from(pc) && at != next {
                at = next;
                continue;
            }
            return next;
        }
    }

    fn mem32(&self, a: usize) -> u32 {
        u32::from_le_bytes(self.mem.bytes[a..a + 4].try_into().unwrap())
    }
}

/// A first byte for each page that names a register or a mode with no
/// bytes of its own.
fn first(g: Group) -> u8 {
    match g {
        Group::SrcB => 0x83,
        Group::SrcW => 0x93,
        Group::SrcL => 0xA3,
        Group::RegB => 0xC9,
        Group::RegW => 0xD8,
        Group::RegL => 0xE8,
        Group::Dst => 0xB3,
        _ => 0,
    }
}

fn lifts(bytes: &[u8]) -> Lifted {
    let l = lift_bytes(bytes, 0x4000, &opts()).unwrap_or_else(|e| panic!("{bytes:02x?}: {e}"));
    l.block.verify().expect("verifies");
    if let Next::Select { taken, .. } = l.block.exit.next
        && taken == HALF | 0x4000
    {
        let t = lift_bytes(bytes, taken, &opts()).expect("lifts the taken half");
        t.block.verify().expect("verifies");
    }
    l
}

#[test]
fn every_template_lifts() {
    let mut n = 0;
    let mut undefined = 0;
    for g in Group::PAGES {
        for code in 0..=255u8 {
            let bytes: Vec<u8> = if g == Group::Base {
                vec![code, 0, 0, 0, 0, 0, 0, 0]
            } else {
                vec![first(g), code, 0, 0, 0, 0, 0, 0]
            };
            if g == Group::Base && decode(&bytes).map(|d| d.0) != Ok(Group::Base) {
                continue;
            }
            if has_template(g, code) {
                let l = lifts(&bytes);
                assert!((1..=12).contains(&l.len), "{bytes:02x?}");
                n += 1;
            } else {
                assert_eq!(
                    lift_bytes(&bytes, 0x4000, &opts()).err(),
                    Some(LiftError::Undefined(g, code)),
                    "{bytes:02x?}"
                );
                undefined += 1;
            }
        }
    }
    assert_eq!(n + undefined, 137 + 7 * 256);
    for e in 0..ENTRIES {
        let l = lift_bytes(&[], ENTRY + u64::from(e), &opts()).expect("lifts the entry");
        l.block.verify().expect("verifies");
        assert_eq!(l.len, 0);
    }
    assert!(lift_bytes(&[], ENTRY + 64, &opts()).is_err());
    assert!(lift_bytes(&[0x00], HALF, &opts()).is_err());
    println!("{n} opcodes lift, {undefined} undefined");
}

#[test]
fn every_addressing_mode_lifts() {
    let mut n = 0;
    for p in 0x80..=0xF6u8 {
        let g = relift_cpu_tlcs900h::page(p);
        if !g.memory() {
            continue;
        }
        let code = if g == Group::Dst { 0x40 } else { 0x20 };
        let modes: Vec<Vec<u8>> = match p & 0x0F {
            _ if p < 0xC0 => vec![if p & 8 != 0 { vec![0x10] } else { vec![] }],
            0 => vec![vec![0x10]],
            1 => vec![vec![0x10, 0x20]],
            2 => vec![vec![0x10, 0x20, 0x30]],
            3 => {
                let mut v = vec![
                    vec![0xE0],
                    vec![0xF1, 0x10, 0x00],
                    vec![0x03, 0xF0, 0xE0],
                    vec![0x07, 0xF0, 0xE0],
                    vec![0x30],
                    vec![0x11, 0x10, 0x00],
                    vec![0xD4],
                ];
                if p == 0xF3 {
                    v.push(vec![0x13, 0x10, 0x00]);
                }
                v
            }
            4 | 5 => vec![vec![0xE0], vec![0xE1], vec![0xF2]],
            _ => {
                assert_eq!(
                    lift_bytes(&[p, 0, 0, 0], 0x4000, &opts()).err(),
                    Some(LiftError::Decode(relift_cpu_tlcs900h::DecodeError::Invalid))
                );
                continue;
            }
        };
        for m in modes {
            let mut bytes = vec![p];
            bytes.extend(&m);
            let code = if m.first() == Some(&0x13) { 0x20 } else { code };
            bytes.push(code);
            bytes.extend([0; 4]);
            let l = lifts(&bytes);
            assert_eq!(l.len as usize, 2 + m.len(), "{bytes:02x?}");
            n += 1;
        }
    }
    println!("{n} mode encodings lift");
    assert!(lift_bytes(&[0xC3, 0x13, 0, 0, 0x20], 0x4000, &opts()).is_err());
    assert!(lift_bytes(&[0xF3, 0x13, 0, 0, 0x40], 0x4000, &opts()).is_err());
}

#[test]
fn undefined_opcodes() {
    for bytes in [
        &[0x01u8][..],
        &[0x1F],
        &[0x50],
        &[0xA3, 0x04],
        &[0xE8, 0x06],
        &[0xC9, 0x0C],
    ] {
        assert!(
            matches!(lift_bytes(bytes, 0, &opts()), Err(LiftError::Undefined(..))),
            "{bytes:02x?}"
        );
    }
}

#[test]
fn loads_and_add() {
    let mut cpu = Cpu::new(&[0x40, 0x78, 0x56, 0x34, 0x12, 0xC9, 0xC8, 0x05]);
    assert_eq!(cpu.step(0), 5);
    assert_eq!(cpu.get(regs::XWA), 0x1234_5678);
    assert_eq!(cpu.clock(), 10);
    cpu.set(regs::XWA, 0xFB);
    assert_eq!(cpu.step(5), 8);
    assert_eq!(cpu.get(regs::XWA), 0x00);
    assert_eq!(
        (
            cpu.get(regs::ZF),
            cpu.get(regs::CF),
            cpu.get(regs::HF),
            cpu.get(regs::SF)
        ),
        (1, 1, 1, 0)
    );
    assert_eq!(cpu.clock(), 16);
}

#[test]
fn memory_operand_and_clock() {
    let mut cpu = Cpu::new(&[0xC1, 0x00, 0x80, 0x21, 0xF1, 0x10, 0x80, 0x41]);
    cpu.mem.bytes[0x8000] = 0x9A;
    assert_eq!(cpu.step(0), 4);
    assert_eq!(cpu.get(regs::XWA) & 0xFF, 0x9A);
    assert_eq!(cpu.clock(), 10);
    cpu.set(regs::XWA, 0x77);
    assert_eq!(cpu.step(4), 8);
    assert_eq!(cpu.mem.bytes[0x8010], 0x77);
}

#[test]
fn register_banks() {
    let mut cpu = Cpu::new(&[0x0C, 0x0D, 0x17, 0x02]);
    cpu.set(regs::XWA, 0x11);
    cpu.set(regs::B1XWA, 0x22);
    assert_eq!(cpu.step(0), 1);
    assert_eq!(cpu.get(regs::RFP), 1);
    assert_eq!(cpu.get(regs::XWA), 0x22);
    assert_eq!(cpu.get(regs::B0XWA), 0x11);
    cpu.set(regs::XWA, 0x33);
    assert_eq!(cpu.step(1), 2);
    assert_eq!(cpu.get(regs::XWA), 0x11);
    assert_eq!(cpu.get(regs::B1XWA), 0x33);
    assert_eq!(cpu.step(2), 4);
    assert_eq!(cpu.get(regs::RFP), 2);
    assert_eq!(cpu.get(regs::XWA), 0);
}

#[test]
fn ldir_repeats() {
    let mut cpu = Cpu::new(&[0x83, 0x11]);
    cpu.mem.bytes[0x8000..0x8003].copy_from_slice(&[1, 2, 3]);
    cpu.set(regs::XHL, 0x8000);
    cpu.set(regs::XDE, 0x9000);
    cpu.set(regs::XBC, 3);
    assert_eq!(cpu.step(0), 0);
    assert_eq!(cpu.step(0), 0);
    assert_eq!(cpu.step(0), 2);
    assert_eq!(&cpu.mem.bytes[0x9000..0x9003], &[1, 2, 3]);
    assert_eq!(cpu.get(regs::XBC), 0);
    assert_eq!(cpu.get(regs::VF), 0);
    assert_eq!(cpu.clock(), 3 * 14 + 2);
    let l = lift_bytes(&[0x83, 0x11], 0, &opts()).expect("lifts LDIR");
    assert!(
        l.block.insts.iter().any(|i| matches!(i.op, Op::Sync)),
        "a repeat ends in a sync point, so the interrupt waiting for its end is taken right after it"
    );
}

#[test]
fn multiply_and_divide() {
    let mut cpu = Cpu::new(&[0xC9, 0x08, 11, 0xD8, 0x0A, 7, 0]);
    cpu.set(regs::XWA, 12);
    assert_eq!(cpu.step(0), 3);
    assert_eq!(cpu.get(regs::XWA), 132);
    cpu.set(regs::XWA, 100);
    assert_eq!(cpu.step(3), 7);
    assert_eq!(cpu.get(regs::XWA), 0x0002_000E);
    assert_eq!(cpu.get(regs::VF), 0);
    assert_eq!(cpu.clock(), 24 + 46);
}

#[test]
fn conditional_call_and_return() {
    let mut cpu = Cpu::new(&[0xB4, 0xE6]);
    cpu.mem.bytes[0x3000] = 0xB0;
    cpu.mem.bytes[0x3001] = 0xF6;
    cpu.set(regs::XIX, 0x3000);
    cpu.set(regs::XSP, 0x6000);
    assert_eq!(cpu.step(0), 2, "Z clear: not taken");
    assert_eq!(cpu.clock(), 8);
    cpu.set(regs::ZF, 1);
    assert_eq!(cpu.step(0), 0x3000);
    assert_eq!(cpu.clock(), 8 + 22);
    assert_eq!(cpu.get(regs::XSP), 0x5FFC);
    assert_eq!(cpu.mem32(0x5FFC), 2);
    assert_eq!(cpu.step(0x3000), 2, "RET EQ taken");
    assert_eq!(cpu.get(regs::XSP), 0x6000);
    let half = lift_bytes(&[0xB0, 0xF6], HALF | 0x3000, &opts()).expect("lifts");
    assert_eq!(half.block.exit.flow, Flow::Return);
}

#[test]
fn software_interrupt_and_entries() {
    let mut cpu = Cpu::new(&[0xFB]);
    cpu.mem.bytes[0xFF_FF0C..0xFF_FF10].copy_from_slice(&0x0012_3456u32.to_le_bytes());
    cpu.set(regs::XSP, 0x6000);
    cpu.set(regs::IFF, 3);
    cpu.set(regs::RFP, 1);
    assert_eq!(cpu.step(0), 0x12_3456);
    assert_eq!(cpu.clock(), 34);
    assert_eq!(cpu.get(regs::XSP), 0x6000 - 6);
    assert_eq!(cpu.mem32(0x5FFC), 1);
    let sr = u16::from_le_bytes([cpu.mem.bytes[0x5FFA], cpu.mem.bytes[0x5FFB]]);
    assert_eq!(sr, 0x8000 | 0x3000 | 0x0800 | 0x0100);
    assert_eq!(cpu.get(regs::INTNEST), 1);

    cpu.mem.bytes[0xFF_FF28..0xFF_FF2C].copy_from_slice(&0x0000_8000u32.to_le_bytes());
    cpu.set(regs::PC, 0x1234);
    let l = lift_bytes(&[], ENTRY + 10, &opts()).expect("lifts the entry");
    assert!(l.block.insts.iter().any(|i| matches!(i.op, Op::Sync)));
    assert_eq!(cpu.run(&l), 0x8000);
    assert_eq!(cpu.mem32(0x5FFA - 4), 0x1234);
    assert_eq!(cpu.get(regs::INTNEST), 2);
}

#[test]
fn ei_and_halt_call_the_cpu_layer() {
    let mut cpu = Cpu::new(&[0x06, 0x05, 0x05]);
    assert_eq!(cpu.step(0), 2);
    assert_eq!(cpu.get(regs::IFF), 5);
    assert_eq!(cpu.step(2), 3);
    assert_eq!(*cpu.m.calls.borrow(), vec![IFF, HALT]);
    assert_eq!(cpu.clock(), 6 + 12);
}

#[test]
fn shifts_and_rotates() {
    let mut cpu = Cpu::new(&[
        0xC9, 0xE8, 0x03, 0xC9, 0xEF, 0x02, 0xD9, 0xED, 0x01, 0xC9, 0xEA, 0x01,
    ]);
    cpu.set(regs::XWA, 0x81);
    assert_eq!(cpu.step(0), 3);
    assert_eq!(cpu.get(regs::XWA) & 0xFF, 0x0C, "RLC 3 of 0x81");
    assert_eq!(cpu.get(regs::CF), 0);
    cpu.set(regs::XWA, 0x07);
    assert_eq!(cpu.step(3), 6);
    assert_eq!(cpu.get(regs::XWA) & 0xFF, 0x01, "SRL 2 of 0x07");
    assert_eq!(cpu.get(regs::CF), 1);
    cpu.set(regs::XBC, 0x8001);
    assert_eq!(cpu.step(6), 9);
    assert_eq!(cpu.get(regs::XBC) & 0xFFFF, 0xC000, "SRA 1 of 0x8001");
    assert_eq!(cpu.get(regs::CF), 1);
    cpu.set(regs::XWA, 0x80);
    cpu.set(regs::CF, 0);
    assert_eq!(cpu.step(9), 12);
    assert_eq!(cpu.get(regs::XWA) & 0xFF, 0x00, "RL 1 of 0x80 through C");
    assert_eq!((cpu.get(regs::CF), cpu.get(regs::ZF)), (1, 1));
    assert_eq!(cpu.clock(), 4 * 6);
}

#[test]
fn signed_divide_and_flags() {
    let mut cpu = Cpu::new(&[0xD8, 0x0B, 0xF9, 0xFF, 0xD8, 0x0A, 0, 0]);
    cpu.set(regs::XWA, (-100i32) as u32 as u128);
    assert_eq!(cpu.step(0), 4);
    assert_eq!(cpu.get(regs::XWA), 0xFFFE_000E, "-100 / -7 = 14 rem -2");
    assert_eq!(cpu.get(regs::VF), 0);
    cpu.set(regs::XWA, 5);
    assert_eq!(cpu.step(4), 8);
    assert_eq!(cpu.get(regs::VF), 1, "divide by zero sets V");
}

#[test]
fn bank_codes() {
    let mut cpu = Cpu::new(&[0xC7, 0x31, 0x03, 0x5A, 0xC7, 0xE0, 0x03, 0x11]);
    cpu.set(regs::RFP, 0);
    assert_eq!(cpu.step(0), 4);
    assert_eq!(
        cpu.get(regs::B3XWA),
        0x5A00,
        "code 0x31: byte 1 of XWA in bank 3"
    );
    assert_eq!(cpu.step(4), 8);
    assert_eq!(cpu.get(regs::XWA) & 0xFF, 0x11);
}
