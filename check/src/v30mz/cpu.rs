//! The machine around the lifted V30MZ: a 1 MiB memory and a port space
//! whose bytes not given read as the oracle's seeded fill, a clock and a
//! log of every data access. Each instruction is lifted with
//! `relift_cpu_x86_v30mz::lift_bytes` when it is reached and run on the IR
//! interpreter; the intrinsics `BUS` and `PORT` charge the oracle's bus
//! width and wait states as ares does.

use std::cell::RefCell;
use std::collections::BTreeMap;

use relift_cpu_x86_v30mz::{
    BUS, ENTRY, HALF, HALT, LiftError, Options, PORT, PORTS, lift_bytes, regs,
};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, Block, IoMap, Reg};

use crate::z80::json::J;
use crate::z80::mutate::Mutation;

/// One byte access: address (memory or port), value, kind (`r`, `w`, `i`,
/// `o`) and the clock when it happens.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Acc {
    pub addr: u32,
    pub val: u32,
    pub kind: char,
    pub t: u64,
}

/// The oracle's hash.
pub fn mix(mut x: u64) -> u64 {
    x = x.wrapping_add(0x9e37_79b9_7f4a_7c15);
    x = (x ^ (x >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
    x = (x ^ (x >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
    x ^ (x >> 31)
}

/// The oracle's bus: memory and port width (1 or 2 bytes) and speed.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Speed {
    pub mem_width: u32,
    pub mem_speed: u32,
    pub io_width: u32,
    pub io_speed: u32,
}

impl Default for Speed {
    fn default() -> Speed {
        Speed {
            mem_width: 2,
            mem_speed: 1,
            io_width: 2,
            io_speed: 1,
        }
    }
}

pub struct Bus {
    pub mem: BTreeMap<u32, u8>,
    pub ports: BTreeMap<u32, u8>,
    pub seed: u64,
    pub clock: u64,
    pub log: Vec<Acc>,
    pub halted: bool,
    pub speed: Speed,
}

impl Bus {
    pub fn peek(&self, a: u32) -> u8 {
        let a = a & 0xF_FFFF;
        self.mem
            .get(&a)
            .copied()
            .unwrap_or_else(|| mix(self.seed ^ (u64::from(a) << 8)) as u8)
    }

    fn port(&self, p: u32) -> u8 {
        let p = p & 0xFFFF;
        self.ports
            .get(&p)
            .copied()
            .unwrap_or_else(|| mix(self.seed ^ 0x5a5a_0000 ^ u64::from(p)) as u8)
    }

    fn charge(&mut self, a: u32, second: bool, width: u32, speed: u32) {
        if !second || width == 1 || a & 1 == 0 {
            self.clock += u64::from(speed);
        }
    }
}

struct Dev<'a> {
    bus: &'a RefCell<Bus>,
    map: &'a IoMap,
}

struct Intr<'a>(&'a RefCell<Bus>);

struct NoMem;

impl GuestMemory for NoMem {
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

impl Devices for Dev<'_> {
    fn tick(&mut self, cycles: u64) {
        self.bus.borrow_mut().clock += cycles;
    }

    fn map(&self) -> &IoMap {
        self.map
    }

    fn io_read(
        &mut self,
        _m: &mut dyn GuestMemory,
        addr: u64,
        buf: &mut [u8],
    ) -> Result<(), Fault> {
        let mut b = self.bus.borrow_mut();
        let a = addr as u32;
        for (i, x) in buf.iter_mut().enumerate() {
            let at = a.wrapping_add(i as u32);
            let (v, kind, at) = if at >= PORTS {
                (b.port(at - PORTS), 'i', (at - PORTS) & 0xFFFF)
            } else {
                (b.peek(at), 'r', at & 0xF_FFFF)
            };
            *x = v;
            let t = b.clock;
            b.log.push(Acc {
                addr: at,
                val: u32::from(v),
                kind,
                t,
            });
        }
        Ok(())
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut b = self.bus.borrow_mut();
        let a = addr as u32;
        for (i, x) in data.iter().enumerate() {
            let at = a.wrapping_add(i as u32);
            let (kind, at) = if at >= PORTS {
                b.ports.insert((at - PORTS) & 0xFFFF, *x);
                ('o', (at - PORTS) & 0xFFFF)
            } else {
                b.mem.insert(at & 0xF_FFFF, *x);
                ('w', at & 0xF_FFFF)
            };
            let t = b.clock;
            b.log.push(Acc {
                addr: at,
                val: u32::from(*x),
                kind,
                t,
            });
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

impl Intrinsics for Intr<'_> {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        let mut b = self.0.borrow_mut();
        let s = b.speed;
        match name {
            BUS => b.charge(args[0] as u32, args[1] != 0, s.mem_width, s.mem_speed),
            PORT => b.charge(args[0] as u32, args[1] != 0, s.io_width, s.io_speed),
            HALT => b.halted = true,
            _ => return Err(Error::UnknownIntrinsic(name)),
        }
        Ok(0)
    }
}

/// Why a step did not run.
pub enum StepError {
    /// The lifter refused the instruction.
    Lift(LiftError),
    /// The interpreter failed.
    Run(String),
}

pub struct Cpu {
    pub st: State,
    pub at: u64,
    pub bus: RefCell<Bus>,
    map: IoMap,
    opts: Options,
    pub mutation: Option<Mutation>,
}

/// The registers by the oracle's names.
pub const PLAIN: [(&str, Reg); 12] = [
    ("AX", regs::AX),
    ("CX", regs::CX),
    ("DX", regs::DX),
    ("BX", regs::BX),
    ("SP", regs::SP),
    ("BP", regs::BP),
    ("SI", regs::SI),
    ("DI", regs::DI),
    ("ES", regs::ES),
    ("CS", regs::CS),
    ("SS", regs::SS),
    ("DS", regs::DS),
];

impl Cpu {
    pub fn new() -> Cpu {
        let map = IoMap {
            ranges: Vec::new(),
            default: AddrClass::Device,
        };
        Cpu {
            st: State::new(regs::DECLS.len()),
            at: 0,
            bus: RefCell::new(Bus {
                mem: BTreeMap::new(),
                ports: BTreeMap::new(),
                seed: 0,
                clock: 0,
                log: Vec::new(),
                halted: false,
                speed: Speed::default(),
            }),
            opts: Options::new(map.clone()),
            map,
            mutation: None,
        }
    }

    fn block(&mut self, bytes: &[u8], addr: u64) -> Result<Block, StepError> {
        let l = lift_bytes(bytes, addr, &self.opts).map_err(StepError::Lift)?;
        let mut block = l.block;
        if let Some(m) = self.mutation {
            m.apply(&mut block);
        }
        Ok(block)
    }

    fn run(&mut self, block: &Block) -> Result<u64, StepError> {
        let mut dev = Dev {
            bus: &self.bus,
            map: &self.map,
        };
        let mut intr = Intr(&self.bus);
        interp::run_verified(block, &mut self.st, &mut NoMem, &mut intr, &mut dev)
            .map(|o| o.next)
            .map_err(|e| StepError::Run(e.to_string()))
    }

    /// Runs the instruction at `at` (one round of a repeat), with its taken
    /// half.
    pub fn step(&mut self) -> Result<(), StepError> {
        let cs = (self.at >> 16) as u32;
        let ip = self.at as u16;
        let bytes: Vec<u8> = {
            let b = self.bus.borrow();
            (0..16u16)
                .map(|i| b.peek((cs << 4) + u32::from(ip.wrapping_add(i))))
                .collect()
        };
        let block = self.block(&bytes, self.at)?;
        let mut next = self.run(&block)?;
        if next & HALF != 0 {
            let taken = self.block(&bytes, next)?;
            next = self.run(&taken)?;
        }
        self.at = next & 0xFFFF_FFFF;
        Ok(())
    }

    /// Takes interrupt `n`, returning to the current address.
    pub fn accept(&mut self, n: u8) -> Result<(), StepError> {
        self.set(regs::RET, self.at & 0xFFFF);
        let block = self.block(&[], ENTRY + u64::from(n))?;
        self.at = self.run(&block)? & 0xFFFF_FFFF;
        Ok(())
    }

    pub fn r(&self, r: Reg) -> u64 {
        self.st.regs[r.index()] as u64
    }

    pub fn set(&mut self, r: Reg, v: u64) {
        let w = regs::DECLS[r.index()].width;
        self.st.regs[r.index()] = u128::from(v) & w.mask();
    }

    fn psw(&self) -> u64 {
        let mut v = 0x7002;
        for (i, r) in regs::PSW_BITS.iter().enumerate() {
            if let Some(r) = r {
                v |= (self.r(*r) & 1) << (15 - i);
            }
        }
        v
    }

    /// Loads the oracle's `regs` object and memory: the given bytes, the
    /// rest the fill of `seed`.
    pub fn load(&mut self, s: &J, mem: &J, seed: u64, speed: Speed) {
        let g = |k: &str| s.get(k).map_or(0, J::num);
        self.st = State::new(regs::DECLS.len());
        for (k, r) in PLAIN {
            self.set(r, g(k));
        }
        self.at = g("CS") << 16 | (g("IP") & 0xFFFF);
        let psw = g("PSW");
        for (i, r) in regs::PSW_BITS.iter().enumerate() {
            if let Some(r) = r {
                self.set(*r, psw >> (15 - i) & 1);
            }
        }
        let mut b = self.bus.borrow_mut();
        b.mem.clear();
        b.ports.clear();
        b.seed = seed;
        b.log.clear();
        b.clock = 0;
        b.halted = g("HALT") != 0;
        b.speed = speed;
        if let J::A(m) = mem {
            for e in m {
                b.mem
                    .insert(e.idx(0).num() as u32 & 0xF_FFFF, e.idx(1).num() as u8);
            }
        }
    }

    /// The state as the oracle names it.
    pub fn dump(&self) -> Vec<(String, u64)> {
        let mut v: Vec<(String, u64)> = PLAIN
            .iter()
            .filter(|(k, _)| *k != "CS")
            .map(|(k, r)| (k.to_string(), self.r(*r)))
            .collect();
        v.push(("CS".into(), self.at >> 16 & 0xFFFF));
        v.push(("IP".into(), self.at & 0xFFFF));
        v.push(("PSW".into(), self.psw()));
        v.push(("HALT".into(), u64::from(self.bus.borrow().halted)));
        v
    }
}
