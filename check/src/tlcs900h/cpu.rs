//! The machine around the lifted TLCS-900/H: a 24-bit memory whose bytes
//! not given read as the oracle's seeded fill, a clock in states and a log
//! of every data access. Each instruction is lifted with
//! `relift_cpu_tlcs900h::lift_bytes` when it is reached and run on the IR
//! interpreter.

use std::cell::RefCell;
use std::collections::BTreeMap;

use relift_cpu_tlcs900h::{
    ENTRY, Group, HALF, HALT, IFF, LiftError, Options, decode, lift_bytes, regs,
};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, Block, IoMap, Reg};

use crate::z80::json::J;
use crate::z80::mutate::Mutation;

/// One data access: address, size in bytes, value, whether a write, and the
/// clock when it happens.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Acc {
    pub addr: u32,
    pub size: u32,
    pub val: u32,
    pub write: bool,
    pub t: u64,
}

/// The oracle's fill: the byte at `a` that no case gives.
pub fn fill(seed: u64, a: u32) -> u8 {
    let mut x = seed ^ (u64::from(a) << 8);
    x = x.wrapping_add(0x9e37_79b9_7f4a_7c15);
    x = (x ^ (x >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
    x = (x ^ (x >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
    (x ^ (x >> 31)) as u8
}

pub struct Bus {
    pub mem: BTreeMap<u32, u8>,
    pub seed: u64,
    pub clock: u64,
    pub log: Vec<Acc>,
    pub halted: bool,
}

impl Bus {
    pub fn peek(&self, a: u32) -> u8 {
        let a = a & 0xFF_FFFF;
        self.mem
            .get(&a)
            .copied()
            .unwrap_or_else(|| fill(self.seed, a))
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
        let a = addr as u32 & 0xFF_FFFF;
        let mut val = 0;
        for (i, x) in buf.iter_mut().enumerate() {
            *x = b.peek(a.wrapping_add(i as u32));
            val |= u32::from(*x) << (8 * i);
        }
        let t = b.clock;
        b.log.push(Acc {
            addr: a,
            size: buf.len() as u32,
            val,
            write: false,
            t,
        });
        Ok(())
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut b = self.bus.borrow_mut();
        let a = addr as u32 & 0xFF_FFFF;
        let mut val = 0;
        for (i, x) in data.iter().enumerate() {
            b.mem.insert(a.wrapping_add(i as u32) & 0xFF_FFFF, *x);
            val |= u32::from(*x) << (8 * i);
        }
        let t = b.clock;
        b.log.push(Acc {
            addr: a,
            size: data.len() as u32,
            val,
            write: true,
            t,
        });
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
    fn call(&mut self, name: &'static str, _args: &[u128]) -> Result<u128, Error> {
        match name {
            HALT => {
                self.0.borrow_mut().halted = true;
                Ok(0)
            }
            IFF => Ok(0),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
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
    pub pc: u32,
    pub bus: RefCell<Bus>,
    map: IoMap,
    opts: Options,
    pub mutation: Option<Mutation>,
    /// The length of the last instruction lifted at its own address.
    pub len: u32,
}

/// The flags of F from bit 7: S Z 0 H 0 V N C.
const F: [Option<Reg>; 8] = regs::F_BITS;

const FA: [Option<Reg>; 8] = [
    Some(regs::SA),
    Some(regs::ZA),
    None,
    Some(regs::HA),
    None,
    Some(regs::VA),
    Some(regs::NA),
    Some(regs::CA),
];

const BANK: [&str; 4] = ["XWA", "XBC", "XDE", "XHL"];

const PLAIN: [(&str, Reg); 13] = [
    ("XIX", regs::XIX),
    ("XIY", regs::XIY),
    ("XIZ", regs::XIZ),
    ("XSP", regs::XSP),
    ("DMAS0", regs::DMAS0),
    ("DMAS1", regs::DMAS1),
    ("DMAS2", regs::DMAS2),
    ("DMAS3", regs::DMAS3),
    ("DMAD0", regs::DMAD0),
    ("DMAD1", regs::DMAD1),
    ("DMAD2", regs::DMAD2),
    ("DMAD3", regs::DMAD3),
    ("INTNEST", regs::INTNEST),
];

const DMAM: [Reg; 4] = [regs::DMAM0, regs::DMAM1, regs::DMAM2, regs::DMAM3];

/// Whether the instruction repeats inside one step on ares: LDIR, LDDR,
/// CPIR and CPDR.
fn repeats(bytes: &[u8]) -> bool {
    matches!(
        decode(bytes),
        Ok((Group::SrcB | Group::SrcW, 0x11 | 0x13 | 0x15 | 0x17, _))
    )
}

impl Cpu {
    pub fn new() -> Cpu {
        let map = IoMap {
            ranges: Vec::new(),
            default: AddrClass::Device,
        };
        Cpu {
            st: State::new(regs::DECLS.len()),
            pc: 0,
            bus: RefCell::new(Bus {
                mem: BTreeMap::new(),
                seed: 0,
                clock: 0,
                log: Vec::new(),
                halted: false,
            }),
            opts: Options::new(map.clone()),
            map,
            mutation: None,
            len: 0,
        }
    }

    fn block(&mut self, bytes: &[u8], addr: u64) -> Result<(Block, u32), StepError> {
        let l = lift_bytes(bytes, addr, &self.opts).map_err(StepError::Lift)?;
        let mut block = l.block;
        if let Some(m) = self.mutation {
            m.apply(&mut block);
        }
        Ok((block, l.len))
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

    /// Runs one instruction; a repeat runs until it stops, as on ares.
    pub fn step(&mut self) -> Result<(), StepError> {
        let pc0 = self.pc;
        for _ in 0..0x2_0000 {
            let bytes: Vec<u8> = {
                let b = self.bus.borrow();
                (0..12).map(|i| b.peek(self.pc.wrapping_add(i))).collect()
            };
            let (block, len) = self.block(&bytes, u64::from(self.pc))?;
            self.len = len;
            let mut next = self.run(&block)?;
            if next & HALF != 0 {
                let (taken, _) = self.block(&bytes, next)?;
                next = self.run(&taken)?;
            }
            self.pc = next as u32 & 0xFF_FFFF;
            if !(repeats(&bytes) && self.pc == pc0) {
                return Ok(());
            }
        }
        Err(StepError::Run("the repeat does not end".into()))
    }

    /// Takes the interrupt of vector `4n`: entry `n`, returning to PC.
    pub fn accept(&mut self, n: u8) -> Result<(), StepError> {
        self.set(regs::PC, u64::from(self.pc));
        let (block, _) = self.block(&[], ENTRY + u64::from(n))?;
        self.pc = self.run(&block)? as u32 & 0xFF_FFFF;
        self.len = 0;
        Ok(())
    }

    pub fn r(&self, r: Reg) -> u64 {
        self.st.regs[r.index()] as u64
    }

    pub fn set(&mut self, r: Reg, v: u64) {
        let w = regs::DECLS[r.index()].width;
        self.st.regs[r.index()] = u128::from(v) & w.mask();
    }

    fn flags(&self, set: &[Option<Reg>; 8]) -> u64 {
        set.iter()
            .enumerate()
            .filter_map(|(i, r)| r.map(|r| (self.r(r) & 1) << (7 - i)))
            .fold(0, |a, b| a | b)
    }

    fn set_flags(&mut self, set: &[Option<Reg>; 8], v: u64) {
        for (i, r) in set.iter().enumerate() {
            if let Some(r) = r {
                self.set(*r, v >> (7 - i) & 1);
            }
        }
    }

    /// Loads the oracle's `regs` object and memory: the given bytes, the
    /// rest the fill of `seed`.
    pub fn load(&mut self, s: &J, mem: &J, seed: u64) {
        let g = |k: &str| s.get(k).map_or(0, J::num);
        self.st = State::new(regs::DECLS.len());
        self.pc = g("PC") as u32 & 0xFF_FFFF;
        let sr = g("SR");
        let rfp = (sr >> 8 & 3) as usize;
        for (b, bank) in regs::BANKS.chunks(4).enumerate() {
            for (i, r) in bank.iter().enumerate() {
                let v = g(&format!("{}{b}", BANK[i]));
                self.set(*r, v);
                if b == rfp {
                    self.set(regs::R32[i], v);
                }
            }
        }
        for (k, r) in PLAIN {
            self.set(r, g(k));
        }
        for (n, r) in DMAM.iter().enumerate() {
            self.set(*r, g(&format!("DMAC{n}")) | g(&format!("DMAM{n}")) << 16);
        }
        self.set(regs::RFP, rfp as u64);
        self.set(regs::IFF, sr >> 12 & 7);
        self.set_flags(&F, sr);
        self.set_flags(&FA, g("FP"));
        let mut b = self.bus.borrow_mut();
        b.mem.clear();
        b.seed = seed;
        b.log.clear();
        b.clock = 0;
        b.halted = g("HALT") != 0;
        if let J::A(m) = mem {
            for e in m {
                b.mem
                    .insert(e.idx(0).num() as u32 & 0xFF_FFFF, e.idx(1).num() as u8);
            }
        }
    }

    /// The state as the oracle names it.
    pub fn dump(&self) -> Vec<(String, u64)> {
        let rfp = self.r(regs::RFP) as usize;
        let mut v = Vec::new();
        for (b, bank) in regs::BANKS.chunks(4).enumerate() {
            for (i, r) in bank.iter().enumerate() {
                let r = if b == rfp { regs::R32[i] } else { *r };
                v.push((format!("{}{b}", BANK[i]), self.r(r)));
            }
        }
        for (k, r) in PLAIN {
            v.push((k.to_string(), self.r(r)));
        }
        for (n, r) in DMAM.iter().enumerate() {
            v.push((format!("DMAC{n}"), self.r(*r) & 0xFFFF));
            v.push((format!("DMAM{n}"), self.r(*r) >> 16));
        }
        v.push(("PC".into(), u64::from(self.pc)));
        let sr = self.flags(&F) | (rfp as u64) << 8 | 1 << 11 | self.r(regs::IFF) << 12 | 1 << 15;
        v.push(("SR".into(), sr));
        v.push(("FP".into(), self.flags(&FA)));
        v.push(("HALT".into(), u64::from(self.bus.borrow().halted)));
        v
    }
}
