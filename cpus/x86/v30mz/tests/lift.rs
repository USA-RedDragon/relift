//! The V30MZ lifter on the IR interpreter: every template lifts to a block
//! that verifies with every ModRM byte, and known instructions of each kind
//! (moves, ALU and flags, the stack, far control transfers, string
//! instructions with a repeat, ports, multiply and divide with the divide
//! error, interrupts and their entries, `HLT`) give the state, clock and
//! exit that ares gives.

use std::cell::{Cell, RefCell};
use std::collections::BTreeMap;

use relift_cpu_x86_v30mz::{
    BUS, ENTRY, Group, HALF, HALT, Lifted, Options, PORT, PORTS, has_template, is_prefix,
    lift_bytes, regs,
};
use relift_ir::interp::{self, Devices, Error, Fault, FlatMemory, GuestMemory, Intrinsics, State};
use relift_ir::{IoMap, Reg};

fn map() -> IoMap {
    IoMap::memory()
}

fn opts() -> Options {
    Options::new(map())
}

/// The machine around the CPU: a clock, the ports and the intrinsics seen.
/// The bus is 16 bits wide at one clock per access, as the WonderSwan's
/// internal RAM.
#[derive(Default)]
struct Machine {
    clock: Cell<u64>,
    calls: RefCell<Vec<&'static str>>,
    ports: RefCell<BTreeMap<u32, u8>>,
}

struct Dev<'a>(&'a Machine, IoMap);

impl Devices for Dev<'_> {
    fn tick(&mut self, cycles: u64) {
        self.0.clock.set(self.0.clock.get() + cycles);
    }

    fn map(&self) -> &IoMap {
        &self.1
    }

    fn io_read(&mut self, _m: &mut dyn GuestMemory, addr: u64, b: &mut [u8]) -> Result<(), Fault> {
        for (i, x) in b.iter_mut().enumerate() {
            let p = addr as u32 - PORTS + i as u32;
            *x = self
                .0
                .ports
                .borrow()
                .get(&p)
                .copied()
                .unwrap_or(p as u8 ^ 0x5A);
        }
        Ok(())
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, d: &[u8]) -> Result<(), Fault> {
        for (i, x) in d.iter().enumerate() {
            let p = addr as u32 - PORTS + i as u32;
            self.0.ports.borrow_mut().insert(p, *x);
        }
        Ok(())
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
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        self.0.calls.borrow_mut().push(name);
        if (name == BUS || name == PORT) && (args[1] == 0 || args[0] & 1 == 0) {
            self.0.clock.set(self.0.clock.get() + 1);
        }
        Ok(0)
    }
}

struct Cpu {
    st: State,
    mem: FlatMemory,
    m: Machine,
}

impl Cpu {
    fn new(cs: u16, ip: u16, code: &[u8]) -> Cpu {
        let mut bytes = vec![0u8; 0x10_0000];
        let base = (usize::from(cs) << 4) + usize::from(ip);
        bytes[base..base + code.len()].copy_from_slice(code);
        let mut c = Cpu {
            st: State::new(regs::DECLS.len()),
            mem: FlatMemory { base: 0, bytes },
            m: Machine::default(),
        };
        c.set(regs::CS, u128::from(cs));
        c.set(regs::SS, 0x0100);
        c.set(regs::SP, 0x0800);
        c
    }

    fn set(&mut self, r: Reg, v: u128) {
        self.st.regs[r.index()] = v;
    }

    fn get(&self, r: Reg) -> u128 {
        self.st.regs[r.index()]
    }

    fn run(&mut self, l: &Lifted) -> u64 {
        let map = map();
        interp::run_verified(
            &l.block,
            &mut self.st,
            &mut self.mem,
            &mut Calls(&self.m),
            &mut Dev(&self.m, map),
        )
        .expect("runs")
        .next
    }

    /// Lifts and runs the instruction at `cs:ip` (with its taken
    /// continuation) and gives the next block address.
    fn step(&mut self, cs: u16, ip: u16) -> u64 {
        let pc = u64::from(cs) << 16 | u64::from(ip);
        let mut at = pc;
        loop {
            let bytes: Vec<u8> = (0..16u16)
                .map(|i| {
                    self.mem.bytes
                        [((usize::from(cs) << 4) + usize::from(ip.wrapping_add(i))) & 0xF_FFFF]
                })
                .collect();
            let l = lift_bytes(&bytes, at, &opts()).expect("lifts");
            let next = self.run(&l);
            if next == HALF | pc && at != next {
                at = next;
                continue;
            }
            return next;
        }
    }

    fn byte(&self, a: usize) -> u8 {
        self.mem.bytes[a]
    }

    fn word(&self, a: usize) -> u16 {
        u16::from_le_bytes([self.mem.bytes[a], self.mem.bytes[a + 1]])
    }
}

#[test]
fn every_template_lifts_with_every_modrm() {
    let mut n = 0;
    for op in (0..=255u8).filter(|c| !is_prefix(*c)) {
        assert!(has_template(Group::Base, op), "{op:#04x}");
        for m in 0..=255u8 {
            let bytes = [
                op, m, 0x12, 0x34, 0x56, 0x78, 0x9A, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            ];
            let l = lift_bytes(&bytes, 0x1234_0100, &opts())
                .unwrap_or_else(|e| panic!("{op:02x} {m:02x}: {e}"));
            l.block
                .verify()
                .unwrap_or_else(|e| panic!("{op:02x} {m:02x}: {e:?}"));
            n += 1;
        }
    }
    for v in 0..=255u64 {
        let l = lift_bytes(&[], ENTRY + v, &opts()).expect("entry lifts");
        l.block.verify().unwrap();
    }
    assert_eq!(n, 249 * 256);
}

#[test]
fn prefixes_and_lengths() {
    let l = lift_bytes(&[0x26, 0xF3, 0xA4], 0x0010_0000, &opts()).unwrap();
    assert_eq!(l.len, 3);
    let l = lift_bytes(&[0x8B, 0x87, 0x34, 0x12], 0, &opts()).unwrap();
    assert_eq!(l.len, 4);
    let l = lift_bytes(&[0xD8, 0x00], 0, &opts()).unwrap();
    assert_eq!(l.len, 2);
    assert!(lift_bytes(&[0x2E], 0, &opts()).is_err());
}

#[test]
fn moves_and_alu() {
    let mut c = Cpu::new(0x1000, 0x0010, &[0xB8, 0xFF, 0x7F, 0x05, 0x01, 0x00]);
    assert_eq!(c.step(0x1000, 0x0010), 0x1000_0013);
    assert_eq!(c.get(regs::AX), 0x7FFF);
    assert_eq!(c.m.clock.get(), 1);
    assert_eq!(c.step(0x1000, 0x0013), 0x1000_0016);
    assert_eq!(c.get(regs::AX), 0x8000);
    assert_eq!(c.get(regs::V), 1);
    assert_eq!(c.get(regs::S), 1);
    assert_eq!(c.get(regs::AC), 1);
    assert_eq!(c.get(regs::CY), 0);
}

#[test]
fn memory_operands_use_segments() {
    let mut c = Cpu::new(0x2000, 0, &[0x26, 0x88, 0x47, 0x02]);
    c.set(regs::ES, 0x0300);
    c.set(regs::BX, 0x0010);
    c.set(regs::AX, 0x00AB);
    c.step(0x2000, 0);
    assert_eq!(c.byte(0x3012), 0xAB);
    let mut c = Cpu::new(0x2000, 0, &[0x8B, 0x46, 0x00]);
    c.set(regs::SS, 0xFFFF);
    c.set(regs::BP, 0x0020);
    c.mem.bytes[0x0_0010] = 0x34;
    c.mem.bytes[0x0_0011] = 0x12;
    c.step(0x2000, 0);
    assert_eq!(c.get(regs::AX), 0x1234);
}

#[test]
fn stack_and_far_calls() {
    let mut c = Cpu::new(0x1000, 0x0100, &[0x9A, 0x00, 0x02, 0x00, 0x30]);
    let next = c.step(0x1000, 0x0100);
    assert_eq!(next, 0x3000_0200);
    assert_eq!(c.get(regs::CS), 0x3000);
    assert_eq!(c.get(regs::SP), 0x07FC);
    assert_eq!(c.word(0x1000 + 0x07FC), 0x0105);
    assert_eq!(c.word(0x1000 + 0x07FE), 0x1000);
    let mut c = Cpu::new(0x1000, 0, &[0x60, 0x61]);
    c.set(regs::AX, 1);
    c.set(regs::DI, 8);
    c.step(0x1000, 0);
    assert_eq!(c.get(regs::SP), 0x07F0);
    c.set(regs::AX, 0);
    c.step(0x1000, 1);
    assert_eq!(c.get(regs::AX), 1);
    assert_eq!(c.get(regs::DI), 8);
    assert_eq!(c.get(regs::SP), 0x0800);
}

#[test]
fn repeated_string_moves_loop_on_themselves() {
    let mut c = Cpu::new(0x1000, 0x0000, &[0xF3, 0xA4]);
    c.set(regs::DS, 0x2000);
    c.set(regs::ES, 0x3000);
    c.set(regs::SI, 0);
    c.set(regs::DI, 0);
    c.set(regs::CX, 3);
    c.mem.bytes[0x20000..0x20003].copy_from_slice(&[1, 2, 3]);
    let mut rounds = 0;
    loop {
        let next = c.step(0x1000, 0);
        rounds += 1;
        if next != 0x1000_0000 {
            assert_eq!(next, 0x1000_0002);
            break;
        }
        assert_eq!(c.get(regs::REP), 1);
    }
    assert_eq!(rounds, 3);
    assert_eq!(&c.mem.bytes[0x30000..0x30003], &[1, 2, 3]);
    assert_eq!(c.get(regs::CX), 0);
    assert_eq!(c.get(regs::REP), 0);
    let mut c = Cpu::new(0x1000, 0x0000, &[0xF3, 0xA4]);
    c.set(regs::CX, 0);
    assert_eq!(c.step(0x1000, 0), 0x1000_0002);
    assert_eq!(c.m.clock.get(), 7);
}

#[test]
fn ports_are_their_own_space() {
    let mut c = Cpu::new(0x1000, 0, &[0xE6, 0xB5, 0xED]);
    c.set(regs::AX, 0x0042);
    c.step(0x1000, 0);
    assert_eq!(c.m.ports.borrow().get(&0xB5), Some(&0x42));
    c.set(regs::DX, 0x00B5);
    c.m.ports.borrow_mut().insert(0xB6, 0x99);
    c.step(0x1000, 2);
    assert_eq!(c.get(regs::AX), 0x9942);
}

#[test]
fn divide_error_takes_int0() {
    let mut c = Cpu::new(0x1000, 0, &[0xF6, 0xF3]);
    c.mem.bytes[0..4].copy_from_slice(&[0x00, 0x05, 0x00, 0x40]);
    c.set(regs::AX, 0x1234);
    c.set(regs::BX, 0);
    c.set(regs::IE, 1);
    let next = c.step(0x1000, 0);
    assert_eq!(next, 0x4000_0500);
    assert_eq!(c.get(regs::AX), 0x1234);
    assert_eq!(c.get(regs::IE), 0);
    assert_eq!(c.word(0x1000 + 0x07FA), 0x0002);
    let mut c = Cpu::new(0x1000, 0, &[0xF6, 0xF3]);
    c.set(regs::AX, 0x0107);
    c.set(regs::BX, 2);
    assert_eq!(c.step(0x1000, 0), 0x1000_0002);
    assert_eq!(c.get(regs::AX), 0x0183);
}

#[test]
fn interrupt_entries_and_halt() {
    let mut c = Cpu::new(0x1000, 0, &[0xF4]);
    c.step(0x1000, 0);
    assert!(c.m.calls.borrow().contains(&HALT));
    let mut c = Cpu::new(0x1000, 0, &[]);
    c.mem.bytes[0x20..0x24].copy_from_slice(&[0x10, 0x00, 0x00, 0x50]);
    c.set(regs::RET, 0x0123);
    c.set(regs::IE, 1);
    let l = lift_bytes(&[], ENTRY + 8, &opts()).unwrap();
    assert_eq!(c.run(&l), 0x5000_0010);
    assert_eq!(c.get(regs::CS), 0x5000);
    assert_eq!(c.word(0x1000 + 0x07FA), 0x0123);
    assert_eq!(c.word(0x1000 + 0x07FC), 0x1000);
    assert_eq!(c.get(regs::IE), 0);
}

#[test]
fn shifts_take_the_count_mod_32() {
    let mut c = Cpu::new(0x1000, 0, &[0xD2, 0xE0]);
    c.set(regs::AX, 0x0001);
    c.set(regs::CX, 0x0021);
    c.step(0x1000, 0);
    assert_eq!(c.get(regs::AX), 0x0002);
}
