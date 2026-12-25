//! The machine the tests run the lifter on: the IR interpreter with every
//! address a device, so each data access reaches [`Bus`], which serves it
//! from a sparse memory and logs it with its clock.

use std::cell::{Cell, RefCell};
use std::collections::HashMap;

use relift_cpu_s1c88::{HALF, Lifted, Options, lift_bytes, physical, regs};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, IoMap, Reg};

/// The address space: every byte a device.
pub fn map() -> IoMap {
    IoMap {
        ranges: Vec::new(),
        default: AddrClass::Device,
    }
}

/// The lifting options of the tests.
pub fn opts() -> Options {
    Options::new(map())
}

/// One data access: write, address, value, clock.
pub type Access = (bool, u32, u8, u64);

/// The bus: sparse memory (absent bytes read `fill`), the clock and the
/// accesses and intrinsics seen.
#[derive(Default)]
pub struct Bus {
    pub mem: RefCell<HashMap<u32, u8>>,
    pub fill: Cell<u8>,
    pub clock: Cell<u64>,
    pub log: RefCell<Vec<Access>>,
    pub calls: RefCell<Vec<(&'static str, Vec<u128>)>>,
}

impl Bus {
    pub fn peek(&self, a: u32) -> u8 {
        self.mem
            .borrow()
            .get(&(a & 0xFF_FFFF))
            .copied()
            .unwrap_or(self.fill.get())
    }

    pub fn poke(&self, a: u32, v: u8) {
        self.mem.borrow_mut().insert(a & 0xFF_FFFF, v);
    }
}

struct Dev<'a>(&'a Bus, IoMap);

impl Devices for Dev<'_> {
    fn tick(&mut self, cycles: u64) {
        self.0.clock.set(self.0.clock.get() + cycles);
    }

    fn map(&self) -> &IoMap {
        &self.1
    }

    fn io_read(&mut self, _m: &mut dyn GuestMemory, addr: u64, b: &mut [u8]) -> Result<(), Fault> {
        for (i, x) in b.iter_mut().enumerate() {
            let a = (addr as u32).wrapping_add(i as u32);
            *x = self.0.peek(a);
            self.0
                .log
                .borrow_mut()
                .push((false, a & 0xFF_FFFF, *x, self.0.clock.get()));
        }
        Ok(())
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, d: &[u8]) -> Result<(), Fault> {
        for (i, x) in d.iter().enumerate() {
            let a = (addr as u32).wrapping_add(i as u32);
            self.0.poke(a, *x);
            self.0
                .log
                .borrow_mut()
                .push((true, a & 0xFF_FFFF, *x, self.0.clock.get()));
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

struct Calls<'a>(&'a Bus);

impl Intrinsics for Calls<'_> {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        self.0.calls.borrow_mut().push((name, args.to_vec()));
        Ok(0)
    }
}

struct NoMemory;

impl GuestMemory for NoMemory {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        Err(Fault {
            addr,
            size: buf.len() as u32,
            write: false,
        })
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        Err(Fault {
            addr,
            size: data.len() as u32,
            write: true,
        })
    }
}

/// A CPU on the bus.
pub struct Cpu {
    pub st: State,
    pub bus: Bus,
    map: IoMap,
}

impl Default for Cpu {
    fn default() -> Cpu {
        Cpu::new()
    }
}

impl Cpu {
    pub fn new() -> Cpu {
        Cpu {
            st: State::new(regs::DECLS.len()),
            bus: Bus::default(),
            map: map(),
        }
    }

    pub fn set(&mut self, r: Reg, v: u128) {
        self.st.regs[r.index()] = v;
    }

    pub fn get(&self, r: Reg) -> u128 {
        self.st.regs[r.index()]
    }

    pub fn sc(&self) -> u8 {
        regs::SC_BITS
            .iter()
            .fold(0u8, |acc, r| (acc << 1) | (self.get(*r) as u8 & 1))
    }

    pub fn set_sc(&mut self, v: u8) {
        for (i, r) in regs::SC_BITS.iter().enumerate() {
            self.set(*r, u128::from(v >> (7 - i) & 1));
        }
    }

    /// Runs a lifted block and gives the next block address.
    pub fn run(&mut self, l: &Lifted) -> u64 {
        interp::run_verified(
            &l.block,
            &mut self.st,
            &mut NoMemory,
            &mut Calls(&self.bus),
            &mut Dev(&self.bus, self.map.clone()),
        )
        .expect("runs")
        .next
    }

    /// Lifts and runs the instruction at block address `at` (with its
    /// taken continuation) and gives the next block address.
    pub fn step(&mut self, at: u64) -> u64 {
        let mut pc = at;
        loop {
            let bytes: Vec<u8> = (0..4)
                .map(|i| self.bus.peek(physical(at) + i as u32))
                .collect();
            let l = lift_bytes(&bytes, pc, &opts()).expect("lifts");
            let next = self.run(&l);
            if next == HALF | at && pc != next {
                pc = next;
                continue;
            }
            return next;
        }
    }
}
