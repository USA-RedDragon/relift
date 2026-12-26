//! The V810 lifter on the IR interpreter: every first halfword of each
//! variant lifts to a block that verifies (an illegal one to the illegal
//! instruction exception), and every kind of instruction gives the state,
//! memory, cycles and exit of the V810 manual as MAME's core reads it: the
//! flag rules, MUL, DIV and their edge cases, the bit-string instructions
//! against a bit-by-bit reference, the floating-point instructions against
//! the host's IEEE single arithmetic with the V810's flags and exceptions,
//! the NVC's additions, and the entry blocks.

use std::cell::{Cell, RefCell};

use relift_cpu_v810::{
    Bus, CACHE, Entry, FETCH, HALT, Lifted, Options, V810, Variant, decode, encodings, entry,
    lift_bytes, regs,
};
use relift_guest::Frontend;
use relift_ir::interp::{self, Devices, Error, Fault, FlatMemory, GuestMemory, Intrinsics, State};
use relift_ir::{Flow, IoMap, Reg};

const BASE: u32 = 0x1000;
const MEM: usize = 0x20000;

#[derive(Default)]
struct Machine {
    clock: Cell<u64>,
    calls: RefCell<Vec<&'static str>>,
    cache: RefCell<Icache>,
}

/// A model of the instruction cache for the tests, NEC's chapter 7: 128
/// direct-mapped blocks of 8 bytes, a valid bit per 4-byte subblock.
#[derive(Clone, PartialEq, Eq, Debug)]
struct Icache {
    tag: [u32; 128],
    valid: [u8; 128],
    clocks: u64,
    lookups: u64,
}

impl Default for Icache {
    fn default() -> Icache {
        Icache {
            tag: [0; 128],
            valid: [0; 128],
            clocks: 0,
            lookups: 0,
        }
    }
}

impl Icache {
    fn check(&mut self, a: u32, fill: u64) {
        let i = ((a >> 3) & 127) as usize;
        let sub = 1u8 << ((a >> 2) & 1);
        self.lookups += 1;
        if self.tag[i] != a >> 10 {
            self.tag[i] = a >> 10;
            self.valid[i] = 0;
        }
        if self.valid[i] & sub == 0 {
            self.valid[i] |= sub;
            self.clocks += fill;
        }
    }

    fn clear(&mut self, v: u32) {
        let (start, count) = ((v >> 20) & 0xFFF, (v >> 8) & 0xFFF);
        for i in start..(start + count).min(128) {
            self.tag[i as usize] = 0;
            self.valid[i as usize] = 0;
        }
    }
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
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        let a = |i: usize| args[i] as u32;
        match name {
            FETCH if a(3) & 2 != 0 => {
                let mut k = self.0.cache.borrow_mut();
                k.check(a(0), u64::from(a(2)));
                if a(1) == 4 && a(0) & 2 != 0 {
                    k.check(a(0) + 2, u64::from(a(2)));
                }
            }
            FETCH => self.0.clock.set(self.0.clock.get() + fetch_clocks(args)),
            CACHE => {
                if a(0) & 0x31 == 1 {
                    self.0.cache.borrow_mut().clear(a(0));
                }
                if args.len() == 4 && a(0) & 2 != 0 && a(2) & 2 != 0 {
                    self.0.cache.borrow_mut().check(a(2), u64::from(a(3)));
                }
            }
            _ => self.0.calls.borrow_mut().push(name),
        }
        Ok(0)
    }
}

/// The clocks of a [`FETCH`] with arguments `(pc, len, fill, chcw)` on a
/// machine with no cache model: 2 for a 4-byte instruction with the cache
/// off, none otherwise (every fetch a hit).
fn fetch_clocks(args: &[u128]) -> u64 {
    match args {
        [_, len, _, chcw] if chcw & 2 == 0 && *len == 4 => 2,
        _ => 0,
    }
}

struct Cpu {
    st: State,
    mem: FlatMemory,
    m: Machine,
    opts: Options,
    pc: u32,
}

impl Cpu {
    fn new(v: Variant, code: &[u16]) -> Cpu {
        let mut c = Cpu {
            st: State::new(regs::DECLS.len()),
            mem: FlatMemory {
                base: 0,
                bytes: vec![0u8; MEM],
            },
            m: Machine::default(),
            opts: Options::new(IoMap::memory(), v),
            pc: BASE,
        };
        for (i, w) in code.iter().enumerate() {
            c.w16(BASE + 2 * i as u32, *w);
        }
        c
    }

    fn set(&mut self, r: Reg, v: u32) {
        self.st.regs[r.index()] = u128::from(v);
    }

    fn get(&self, r: Reg) -> u32 {
        self.st.regs[r.index()] as u32
    }

    fn r(&self, n: u16) -> u32 {
        self.get(regs::r(n))
    }

    fn w16(&mut self, a: u32, v: u16) {
        self.mem.bytes[a as usize..a as usize + 2].copy_from_slice(&v.to_le_bytes());
    }

    fn w32(&mut self, a: u32, v: u32) {
        self.mem.bytes[a as usize..a as usize + 4].copy_from_slice(&v.to_le_bytes());
    }

    fn r8(&self, a: u32) -> u8 {
        self.mem.bytes[a as usize]
    }

    fn r32(&self, a: u32) -> u32 {
        let a = a as usize;
        u32::from_le_bytes(self.mem.bytes[a..a + 4].try_into().unwrap())
    }

    fn lift(&self, pc: u64) -> Lifted {
        let a = (pc as usize) & (MEM - 1);
        let bytes = &self.mem.bytes[a..a + 4];
        lift_bytes(bytes, pc, &self.opts).expect("lifts")
    }

    fn exec(&mut self, l: &Lifted) -> (u64, Flow) {
        l.block.verify().expect("verifies");
        let o = interp::run_verified(
            &l.block,
            &mut self.st,
            &mut self.mem,
            &mut Calls(&self.m),
            &mut Dev(&self.m),
        )
        .expect("runs");
        (o.next, o.flow)
    }

    fn step(&mut self) -> (u64, Flow) {
        let l = self.lift(u64::from(self.pc));
        let (next, flow) = self.exec(&l);
        self.pc = next as u32;
        (next, flow)
    }

    fn clock(&self) -> u64 {
        self.m.clock.get()
    }

    fn psw(&self) -> u32 {
        (self.get(regs::IL) << 16)
            | (self.get(regs::NP) << 15)
            | (self.get(regs::EP) << 14)
            | (self.get(regs::AE) << 13)
            | (self.get(regs::ID) << 12)
            | (self.get(regs::FPF) << 4)
            | (self.get(regs::CY) << 3)
            | (self.get(regs::OV) << 2)
            | (self.get(regs::S) << 1)
            | self.get(regs::Z)
    }

    fn flags(&self) -> (u32, u32, u32, u32) {
        (
            self.get(regs::Z),
            self.get(regs::S),
            self.get(regs::OV),
            self.get(regs::CY),
        )
    }
}

fn f1(op: u16, r1: u16, r2: u16) -> u16 {
    (op << 10) | (r2 << 5) | (r1 & 31)
}

fn f7(r1: u16, r2: u16, sub: u16) -> [u16; 2] {
    [f1(0x3E, r1, r2), sub << 10]
}

fn bcond(c: u16, d: i32) -> u16 {
    (0b100 << 13) | (c << 9) | (d as u16 & 0x1FF)
}

/// Runs one instruction of `code` on `v` with registers `rs` set and the
/// instruction cache on, so the clocks are the instruction's own.
fn one(v: Variant, code: &[u16], rs: &[(u16, u32)]) -> Cpu {
    let mut c = Cpu::new(v, code);
    c.set(regs::CHCW, 2);
    for (n, x) in rs {
        c.set(regs::r(*n), *x);
    }
    c.step();
    c
}

fn one8(code: &[u16], rs: &[(u16, u32)]) -> Cpu {
    one(Variant::V810, code, rs)
}

#[test]
fn every_first_halfword_lifts_and_illegal_ones_take_their_exception() {
    for v in [Variant::V810, Variant::Nvc] {
        let opts = Options::new(IoMap::memory(), v);
        let mut legal = 0u32;
        for h in 0..=u16::MAX {
            for low in [0u16, 0xFFFF, 0x2C00, 0x0400] {
                let mut bytes = [0u8; 4];
                bytes[..2].copy_from_slice(&h.to_le_bytes());
                bytes[2..].copy_from_slice(&low.to_le_bytes());
                let l = lift_bytes(&bytes, u64::from(BASE), &opts).expect("lifts");
                l.block.verify().expect("verifies");
                let w = (u32::from(h) << 16) | u32::from(low);
                assert_eq!(l.illegal, decode(w, v).is_none(), "{v:?} {w:#010x}");
                if low == 0 && !l.illegal {
                    legal += 1;
                }
                if l.illegal {
                    assert_eq!(l.len, 2);
                }
            }
        }
        assert!(legal > 50000, "{v:?} {legal}");
    }
}

#[test]
fn the_entry_blocks_lift() {
    let opts = Options::new(IoMap::memory(), Variant::V810);
    for pc in [
        entry(Entry::Interrupt, 0),
        entry(Entry::Interrupt, 15),
        entry(Entry::Nmi, 0),
        entry(Entry::Fatal, 0xFF80),
        entry(Entry::AddressTrap, 0),
    ] {
        let l = lift_bytes(&[], pc, &opts).expect("lifts");
        l.block.verify().expect("verifies");
    }
    assert!(lift_bytes(&[], entry(Entry::Interrupt, 16), &opts).is_err());
}

#[test]
fn the_frontend_lifts_through_lift_bytes() {
    let f = V810::new(IoMap::memory(), Variant::Nvc);
    let b = f.lift(&[0x00, 0x00, 0, 0], 0x100).expect("lifts");
    assert_eq!(b.len, 2);
}

#[test]
fn mov_and_r0() {
    let c = one8(&[f1(0x00, 5, 6)], &[(5, 0x1234_5678)]);
    assert_eq!(c.r(6), 0x1234_5678);
    assert_eq!(c.clock(), 1);
    assert_eq!(c.pc, BASE + 2);
    let c = one8(&[f1(0x00, 5, 0)], &[(5, 7)]);
    assert_eq!(c.r(0), 0);
    let c = one8(&[f1(0x10, 0x1F, 7)], &[]);
    assert_eq!(c.r(7), 0xFFFF_FFFF);
    let c = one8(&[f1(0x10, 0x0F, 7)], &[]);
    assert_eq!(c.r(7), 15);
}

#[test]
fn add_sub_cmp_flags() {
    let c = one8(&[f1(0x01, 1, 2)], &[(1, 0x7FFF_FFFF), (2, 1)]);
    assert_eq!(c.r(2), 0x8000_0000);
    assert_eq!(c.flags(), (0, 1, 1, 0));
    let c = one8(&[f1(0x01, 1, 2)], &[(1, 0xFFFF_FFFF), (2, 1)]);
    assert_eq!(c.r(2), 0);
    assert_eq!(c.flags(), (1, 0, 0, 1));
    let c = one8(&[f1(0x02, 1, 2)], &[(1, 1), (2, 0)]);
    assert_eq!(c.r(2), 0xFFFF_FFFF);
    assert_eq!(c.flags(), (0, 1, 0, 1));
    let c = one8(&[f1(0x02, 1, 2)], &[(1, 1), (2, 0x8000_0000)]);
    assert_eq!(c.flags(), (0, 0, 1, 0));
    let c = one8(&[f1(0x03, 1, 2)], &[(1, 5), (2, 5)]);
    assert_eq!(c.r(2), 5);
    assert_eq!(c.flags(), (1, 0, 0, 0));
    let c = one8(&[f1(0x13, 0x1F, 2)], &[(2, 0)]);
    assert_eq!(c.flags(), (0, 0, 0, 1));
    let c = one8(&[f1(0x11, 0x10, 2)], &[(2, 0x10)]);
    assert_eq!(c.r(2), 0);
    assert_eq!(c.flags(), (1, 0, 0, 1));
}

#[test]
fn immediate_forms() {
    let c = one8(&[f1(0x28, 1, 2), 0x8000], &[(1, 0x10000)]);
    assert_eq!(c.r(2), 0x8000);
    assert_eq!(c.pc, BASE + 4);
    let c = one8(&[f1(0x2F, 1, 2), 0x1234], &[(1, 0x10)]);
    assert_eq!(c.r(2), 0x1234_0010);
    let c = one8(&[f1(0x29, 1, 2), 0xFFFF], &[(1, 0)]);
    assert_eq!(c.r(2), 0xFFFF_FFFF);
    assert_eq!(c.flags(), (0, 1, 0, 0));
    let c = one8(&[f1(0x2C, 1, 2), 0x8000], &[(1, 0x8000_0000)]);
    assert_eq!(c.r(2), 0x8000_8000);
    assert_eq!(c.flags(), (0, 1, 0, 0));
    let c = one8(&[f1(0x2D, 1, 2), 0xFFFF], &[(1, 0x8000_0001)]);
    assert_eq!(c.r(2), 1);
    assert_eq!(c.flags(), (0, 0, 0, 0));
    let c = one8(&[f1(0x2E, 1, 2), 0x00FF], &[(1, 0xFF)]);
    assert_eq!(c.r(2), 0);
    assert_eq!(c.flags(), (1, 0, 0, 0));
}

#[test]
fn logic_clears_ov_and_keeps_cy() {
    let mut c = Cpu::new(Variant::V810, &[f1(0x0F, 1, 2)]);
    c.set(regs::OV, 1);
    c.set(regs::CY, 1);
    c.set(regs::r(1), 0);
    c.step();
    assert_eq!(c.r(2), 0xFFFF_FFFF);
    assert_eq!(c.flags(), (0, 1, 0, 1));
    for (op, a, b, r) in [
        (0x0C, 0xF0u32, 0x0Fu32, 0xFFu32),
        (0x0D, 0xF0, 0x0F, 0),
        (0x0E, 0xFF, 0x0F, 0xF0),
    ] {
        let c = one8(&[f1(op, 1, 2)], &[(1, a), (2, b)]);
        assert_eq!(c.r(2), r);
    }
}

#[test]
fn setf_every_condition() {
    for z in 0..2u32 {
        for s in 0..2u32 {
            for ov in 0..2u32 {
                for cy in 0..2u32 {
                    for cond in 0..16u16 {
                        let mut c = Cpu::new(Variant::V810, &[f1(0x12, cond, 3)]);
                        c.set(regs::Z, z);
                        c.set(regs::S, s);
                        c.set(regs::OV, ov);
                        c.set(regs::CY, cy);
                        c.step();
                        let (z, s, ov, cy) = (z == 1, s == 1, ov == 1, cy == 1);
                        let t = match cond & 7 {
                            0 => ov,
                            1 => cy,
                            2 => z,
                            3 => z || cy,
                            4 => s,
                            5 => true,
                            6 => s != ov,
                            _ => z || (s != ov),
                        };
                        let t = t != (cond & 8 != 0);
                        assert_eq!(c.r(3), u32::from(t), "cond {cond}");
                    }
                }
            }
        }
    }
}

#[test]
fn shifts() {
    let c = one8(&[f1(0x14, 1, 2)], &[(2, 0x8000_0001)]);
    assert_eq!(c.r(2), 2);
    assert_eq!(c.flags(), (0, 0, 0, 1));
    let mut c = Cpu::new(Variant::V810, &[f1(0x14, 0, 2)]);
    c.set(regs::CY, 1);
    c.set(regs::r(2), 0x8000_0000);
    c.step();
    assert_eq!(c.r(2), 0x8000_0000);
    assert_eq!(c.flags(), (0, 1, 0, 0));
    let c = one8(&[f1(0x15, 1, 2)], &[(2, 0x8000_0001)]);
    assert_eq!(c.r(2), 0x4000_0000);
    assert_eq!(c.flags(), (0, 0, 0, 1));
    let c = one8(&[f1(0x17, 31, 2)], &[(2, 0x8000_0000)]);
    assert_eq!(c.r(2), 0xFFFF_FFFF);
    assert_eq!(c.flags(), (0, 1, 0, 0));
    let c = one8(&[f1(0x04, 1, 2)], &[(1, 33), (2, 3)]);
    assert_eq!(c.r(2), 6);
    let c = one8(&[f1(0x05, 1, 2)], &[(1, 0x20), (2, 3)]);
    assert_eq!(c.r(2), 3);
    assert_eq!(c.flags(), (0, 0, 0, 0));
    let c = one8(&[f1(0x07, 1, 2)], &[(1, 1), (2, 0x8000_0001)]);
    assert_eq!(c.r(2), 0xC000_0000);
    assert_eq!(c.flags(), (0, 1, 0, 1));
}

#[test]
fn multiplies() {
    let c = one8(&[f1(0x08, 1, 2)], &[(1, 0xFFFF_FFFF), (2, 0xFFFF_FFFF)]);
    assert_eq!((c.r(2), c.r(30)), (1, 0));
    assert_eq!(c.flags(), (0, 0, 0, 0));
    assert_eq!(c.clock(), 13);
    let c = one8(&[f1(0x08, 1, 2)], &[(1, 0x10000), (2, 0x10000)]);
    assert_eq!((c.r(2), c.r(30)), (0, 1));
    assert_eq!(c.flags(), (1, 0, 1, 0));
    let c = one8(&[f1(0x08, 1, 2)], &[(1, 0x8000_0000), (2, 1)]);
    assert_eq!((c.r(2), c.r(30)), (0x8000_0000, 0xFFFF_FFFF));
    assert_eq!(c.flags(), (0, 1, 0, 0));
    let c = one8(&[f1(0x0A, 1, 2)], &[(1, 0xFFFF_FFFF), (2, 0xFFFF_FFFF)]);
    assert_eq!((c.r(2), c.r(30)), (1, 0xFFFF_FFFE));
    assert_eq!(c.flags(), (0, 0, 1, 0));
    let c = one8(&[f1(0x0A, 1, 30)], &[(1, 0x10000), (30, 0x30000)]);
    assert_eq!(c.r(30), 0);
    let c = one8(&[f1(0x08, 30, 30)], &[(30, 0xFFFF_FFFE)]);
    assert_eq!(c.r(30), 4);
}

#[test]
fn divides() {
    let c = one8(&[f1(0x09, 1, 2)], &[(1, 0xFFFF_FFFD), (2, 7)]);
    assert_eq!((c.r(2), c.r(30)), (0xFFFF_FFFE, 1));
    assert_eq!(c.flags(), (0, 1, 0, 0));
    assert_eq!(c.clock(), 38);
    let c = one8(&[f1(0x09, 1, 2)], &[(1, 3), (2, 0xFFFF_FFF9)]);
    assert_eq!((c.r(2), c.r(30)), (0xFFFF_FFFE, 0xFFFF_FFFF));
    let c = one8(&[f1(0x09, 1, 2)], &[(1, 0xFFFF_FFFF), (2, 0x8000_0000)]);
    assert_eq!((c.r(2), c.r(30)), (0x8000_0000, 0));
    assert_eq!(c.flags(), (0, 1, 1, 0));
    let c = one8(&[f1(0x0B, 1, 2)], &[(1, 3), (2, 0xFFFF_FFFF)]);
    assert_eq!((c.r(2), c.r(30)), (0x5555_5555, 0));
    assert_eq!(c.flags(), (0, 0, 0, 0));
    assert_eq!(c.clock(), 36);
    let c = one8(&[f1(0x0B, 1, 30)], &[(1, 3), (30, 10)]);
    assert_eq!(c.r(30), 3);
    for op in [0x09, 0x0B] {
        let mut c = Cpu::new(Variant::V810, &[f1(op, 1, 2)]);
        c.set(regs::r(2), 9);
        c.set(regs::Z, 1);
        c.set(regs::ECR, 0x1234_0000);
        c.step();
        assert_eq!(c.pc, 0xFFFF_FF80);
        assert_eq!(c.r(2), 9);
        assert_eq!(c.get(regs::EIPC), BASE);
        assert_eq!(c.get(regs::EIPSW), 1);
        assert_eq!(c.get(regs::ECR), 0x1234_FF80);
        assert_eq!(c.psw(), 0x5001);
    }
}

#[test]
fn loads_stores_and_io() {
    let mut c = Cpu::new(Variant::V810, &[f1(0x30, 1, 2), 0xFFFF]);
    c.set(regs::CHCW, 2);
    c.set(regs::r(1), 0x2001);
    c.w32(0x2000, 0x8180_7F00);
    c.step();
    assert_eq!(c.r(2), 0);
    assert_eq!(c.clock(), 3);
    let mut c = Cpu::new(Variant::V810, &[f1(0x30, 1, 2), 0x0002]);
    c.set(regs::CHCW, 2);
    c.set(regs::r(1), 0x2000);
    c.w32(0x2000, 0x8180_7F00);
    c.step();
    assert_eq!(c.r(2), 0xFFFF_FF80);
    let mut c = Cpu::new(Variant::V810, &[f1(0x31, 1, 2), 0x0003]);
    c.set(regs::CHCW, 2);
    c.set(regs::r(1), 0x2000);
    c.w32(0x2000, 0x8180_7F00);
    c.step();
    assert_eq!(c.r(2), 0xFFFF_8180);
    let mut c = Cpu::new(Variant::V810, &[f1(0x33, 1, 2), 0x0003]);
    c.set(regs::CHCW, 2);
    c.set(regs::r(1), 0x2000);
    c.w32(0x2000, 0x8180_7F00);
    c.step();
    assert_eq!(c.r(2), 0x8180_7F00);
    let mut c = Cpu::new(Variant::V810, &[f1(0x39, 1, 2), 0x0002]);
    c.set(regs::CHCW, 2);
    c.set(regs::r(1), 0x2000);
    c.w32(0x2000, 0x8180_7F00);
    c.step();
    assert_eq!(c.r(2), 0x8180);
    let mut c = Cpu::new(Variant::V810, &[f1(0x37, 1, 2), 0x0007]);
    c.set(regs::CHCW, 2);
    c.set(regs::r(1), 0x2000);
    c.set(regs::r(2), 0xDEAD_BEEF);
    c.step();
    assert_eq!(c.r32(0x2004), 0xDEAD_BEEF);
    assert_eq!(c.clock(), 1);
    let mut c = Cpu::new(Variant::V810, &[f1(0x34, 1, 2), 0x0001]);
    c.set(regs::CHCW, 2);
    c.set(regs::r(1), 0x2000);
    c.set(regs::r(2), 0x1234_56AB);
    c.step();
    assert_eq!(c.r8(0x2001), 0xAB);
    assert_eq!(c.r8(0x2002), 0);
    let mut c = Cpu::new(Variant::V810, &[f1(0x3D, 1, 2), 0x0003]);
    c.set(regs::CHCW, 2);
    c.set(regs::r(1), 0x2000);
    c.set(regs::r(2), 0x1234_56AB);
    c.step();
    assert_eq!(c.r32(0x2000), 0x56AB_0000);
}

#[test]
fn caxi() {
    let mut c = Cpu::new(Variant::V810, &[f1(0x3A, 1, 2), 0x0000]);
    c.set(regs::CHCW, 2);
    c.set(regs::r(1), 0x2000);
    c.set(regs::r(2), 5);
    c.set(regs::r(30), 9);
    c.w32(0x2000, 5);
    c.step();
    assert_eq!(c.r32(0x2000), 9);
    assert_eq!(c.r(2), 5);
    assert_eq!(c.flags(), (1, 0, 0, 0));
    assert_eq!(c.clock(), 22);
    let mut c = Cpu::new(Variant::V810, &[f1(0x3A, 1, 2), 0x0000]);
    c.set(regs::CHCW, 2);
    c.set(regs::r(1), 0x2000);
    c.set(regs::r(2), 4);
    c.set(regs::r(30), 9);
    c.w32(0x2000, 5);
    c.step();
    assert_eq!(c.r32(0x2000), 5);
    assert_eq!(c.r(2), 5);
    assert_eq!(c.flags(), (0, 1, 0, 1));
}

#[test]
fn branches_and_jumps() {
    let mut c = Cpu::new(Variant::V810, &[bcond(2, -4)]);
    c.set(regs::Z, 1);
    c.step();
    assert_eq!(c.pc, BASE - 4);
    assert_eq!(c.clock(), 3);
    let c = one8(&[bcond(2, -4)], &[]);
    assert_eq!(c.pc, BASE + 2);
    assert_eq!(c.clock(), 1);
    let c = one8(&[bcond(5, 0x0FF)], &[]);
    assert_eq!(c.pc, BASE + 0xFE);
    let c = one8(&[bcond(13, 8)], &[]);
    assert_eq!(c.pc, BASE + 2);
    let c = one8(&[(0x2A << 10) | 0x3FF, 0xFFF0], &[]);
    assert_eq!(c.pc, BASE - 0x10);
    let mut c = Cpu::new(Variant::V810, &[(0x2B << 10), 0x0100]);
    let (_, flow) = c.step();
    assert_eq!(c.pc, BASE + 0x100);
    assert_eq!(c.r(31), BASE + 4);
    assert!(matches!(flow, Flow::Call { .. }));
    let mut c = Cpu::new(Variant::V810, &[f1(0x06, 31, 0)]);
    c.set(regs::r(31), 0x3003);
    let (_, flow) = c.step();
    assert_eq!(c.pc, 0x3002);
    assert_eq!(flow, Flow::Return);
    assert_eq!(c.clock(), 3);
}

#[test]
fn trap_and_reti() {
    let mut c = Cpu::new(Variant::V810, &[f1(0x18, 0x13, 0)]);
    c.set(regs::Z, 1);
    c.step();
    assert_eq!(c.pc, 0xFFFF_FFB0);
    assert_eq!(c.get(regs::EIPC), BASE + 2);
    assert_eq!(c.get(regs::ECR), 0xFFB3);
    assert_eq!(c.get(regs::EIPSW), 1);
    assert_eq!(c.psw() & 0xF000, 0x5000);
    assert_eq!(c.clock(), 15);
    let c = one8(&[f1(0x18, 0x05, 0)], &[]);
    assert_eq!(c.pc, 0xFFFF_FFA0);
    let mut c = Cpu::new(Variant::V810, &[f1(0x18, 0x01, 0)]);
    c.set(regs::EP, 1);
    c.set(regs::ECR, 0x0000_FF80);
    c.step();
    assert_eq!(c.pc, 0xFFFF_FFD0);
    assert_eq!(c.get(regs::FEPC), BASE + 2);
    assert_eq!(c.get(regs::ECR), 0xFFA1_FF80);
    assert_eq!(c.get(regs::NP), 1);
    let mut c = Cpu::new(Variant::V810, &[f1(0x19, 0, 0)]);
    c.set(regs::EIPC, 0x4000);
    c.set(regs::EIPSW, 0x0003_0005);
    c.set(regs::EP, 1);
    let (_, flow) = c.step();
    assert_eq!(c.pc, 0x4000);
    assert_eq!(c.psw(), 0x0003_0005);
    assert_eq!(flow, Flow::Return);
    assert_eq!(c.clock(), 10);
    let mut c = Cpu::new(Variant::V810, &[f1(0x19, 0, 0)]);
    c.set(regs::FEPC, 0x5000);
    c.set(regs::FEPSW, 0x4000);
    c.set(regs::NP, 1);
    c.step();
    assert_eq!(c.pc, 0x5000);
    assert_eq!(c.psw(), 0x4000);
}

#[test]
fn a_fatal_exception_is_left_to_the_runtime() {
    let mut c = Cpu::new(Variant::V810, &[f1(0x09, 1, 2)]);
    c.set(regs::NP, 1);
    c.step();
    assert_eq!(c.get(regs::FATAL), 0x1_FF80);
    assert_eq!(c.get(regs::RET), BASE);
    let l = c.lift(entry(Entry::Fatal, 0xFF80));
    c.set(regs::RET, BASE);
    c.exec(&l);
    assert_eq!(c.r32(0), 0xFFFF_FF80);
    assert_eq!(c.r32(4), 0x8000);
    assert_eq!(c.r32(8), BASE);
    assert!(c.m.calls.borrow().contains(&relift_cpu_v810::FATAL_STOP));
}

#[test]
fn halt_calls_the_runtime() {
    let c = one8(&[f1(0x1A, 0, 0)], &[]);
    assert_eq!(c.m.calls.borrow().as_slice(), &[HALT]);
    assert_eq!(c.pc, BASE + 2);
}

#[test]
fn system_registers() {
    let mut c = Cpu::new(Variant::V810, &[f1(0x1C, 5, 2), f1(0x1D, 5, 3)]);
    c.set(regs::r(2), 0xFFFF_FFFF);
    c.step();
    assert_eq!(c.psw(), 0x000F_F3FF);
    c.step();
    assert_eq!(c.r(3), 0x000F_F3FF);
    for (id, v, back) in [
        (0u16, 0xFFFF_FFFFu32, 0xFFFF_FFFEu32),
        (1, 0xFFFF_FFFF, 0x000F_F3FF),
        (4, 0x1234_5678, 0),
        (6, 0x1234_5678, 0),
        (7, 0x1234_5678, 0),
        (24, 0xFFFF_FFFF, 2),
        (25, 0x1235, 0x1234),
        (9, 0x1234_5678, 0),
    ] {
        let c = one8(&[f1(0x1C, id, 2), f1(0x1D, id, 3)], &[(2, v)]);
        let mut c = c;
        c.step();
        assert_eq!(c.r(3), back, "id {id}");
        assert_eq!(c.clock(), 16);
    }
    let mut c = Cpu::new(Variant::V810, &[f1(0x1D, 6, 3)]);
    c.set(regs::PIR, 0x8100);
    c.step();
    assert_eq!(c.r(3), 0x8100);
}

#[test]
fn illegal_instructions() {
    let mut c = Cpu::new(Variant::V810, &[f1(0x16, 0, 0)]);
    c.step();
    assert_eq!(c.pc, 0xFFFF_FF90);
    assert_eq!(c.get(regs::EIPC), BASE);
    assert_eq!(c.get(regs::ECR), 0xFF90);
    let mut c = Cpu::new(Variant::V810, &f7(1, 2, 0x08));
    c.step();
    assert_eq!(c.pc, 0xFFFF_FF90);
    let mut c = Cpu::new(Variant::V810, &[(0x1F << 10) | 0x04]);
    c.step();
    assert_eq!(c.pc, 0xFFFF_FF90);
}

#[test]
fn nvc_additions() {
    let mut c = Cpu::new(Variant::Nvc, &[f1(0x1E, 0, 0), f1(0x16, 0, 0)]);
    c.set(regs::CHCW, 2);
    c.step();
    assert_eq!(c.get(regs::ID), 1);
    c.step();
    assert_eq!(c.get(regs::ID), 0);
    let c = one(Variant::Nvc, &f7(0, 2, 0x08), &[(2, 0x1122_3344)]);
    assert_eq!(c.r(2), 0x1122_4433);
    let c = one(Variant::Nvc, &f7(0, 2, 0x09), &[(2, 0x1122_3344)]);
    assert_eq!(c.r(2), 0x3344_1122);
    let c = one(Variant::Nvc, &f7(1, 2, 0x0A), &[(1, 0x0000_0001)]);
    assert_eq!(c.r(2), 0x8000_0000);
    let c = one(Variant::Nvc, &f7(1, 2, 0x0A), &[(1, 0x1234_5678)]);
    assert_eq!(c.r(2), 0x1234_5678u32.reverse_bits());
    let c = one(
        Variant::Nvc,
        &f7(1, 2, 0x0C),
        &[(1, 0xAAAA_FFFE), (2, 0x5555_0003)],
    );
    assert_eq!(c.r(2), 0xFFFF_FFFA);
    assert_eq!(c.clock(), 9);
    assert_eq!(c.flags(), (0, 0, 0, 0));
    assert!(encodings(Variant::Nvc).count() > encodings(Variant::V810).count());
}

#[test]
fn entries() {
    let mut c = Cpu::new(Variant::V810, &[]);
    c.set(regs::RET, 0x7000);
    c.set(regs::Z, 1);
    c.set(regs::ECR, 0xFF80_0000);
    let l = c.lift(entry(Entry::Interrupt, 4));
    let (next, _) = c.exec(&l);
    assert_eq!(next, 0xFFFF_FE40);
    assert_eq!(c.get(regs::EIPC), 0x7000);
    assert_eq!(c.get(regs::EIPSW), 1);
    assert_eq!(c.get(regs::ECR), 0xFF80_FE40);
    assert_eq!(c.psw(), 0x0005_5001);
    assert_eq!(c.clock(), 14);
    let mut c = Cpu::new(Variant::V810, &[]);
    c.set(regs::RET, 0x7000);
    let l = c.lift(entry(Entry::Interrupt, 15));
    c.exec(&l);
    assert_eq!(c.get(regs::IL), 15);
    let mut c = Cpu::new(Variant::V810, &[]);
    c.set(regs::RET, 0x7000);
    c.set(regs::EP, 1);
    let l = c.lift(entry(Entry::Nmi, 0));
    let (next, _) = c.exec(&l);
    assert_eq!(next, 0xFFFF_FFD0);
    assert_eq!(c.get(regs::FEPC), 0x7000);
    assert_eq!(c.get(regs::FEPSW), 0x4000);
    assert_eq!(c.get(regs::ECR) >> 16, 0xFFD0);
    assert_eq!(c.psw(), 0xD000);
    let mut c = Cpu::new(Variant::V810, &[]);
    c.set(regs::RET, 0x7000);
    c.set(regs::AE, 1);
    let l = c.lift(entry(Entry::AddressTrap, 0));
    let (next, _) = c.exec(&l);
    assert_eq!(next, 0xFFFF_FFC0);
    assert_eq!(c.get(regs::EIPC), 0x7000);
    assert_eq!(c.get(regs::ECR), 0xFFC0);
    assert_eq!(c.get(regs::AE), 0);
}

/// A bit-by-bit model of the arithmetic bit-string instructions.
fn bitop_ref(mem: &mut [u8], r: &mut [u32; 32], sub: u32) {
    let get = |mem: &[u8], a: u32| {
        u32::from_le_bytes(mem[a as usize..a as usize + 4].try_into().unwrap())
    };
    let inv = (sub >> 2) & 1;
    while r[28] != 0 {
        let (sa, sb) = (r[30] & !3, r[27] & 31);
        let (da, db) = (r[29] & !3, r[26] & 31);
        let s = ((get(mem, sa) >> sb) & 1) ^ inv;
        let d = get(mem, da);
        let m = 1 << db;
        let n = match sub & 3 {
            0 => d | (s << db),
            1 => {
                if s == 0 {
                    d & !m
                } else {
                    d
                }
            }
            2 => d ^ (s << db),
            _ => (d & !m) | (s << db),
        };
        mem[da as usize..da as usize + 4].copy_from_slice(&n.to_le_bytes());
        r[28] -= 1;
        r[27] = (sb + 1) & 31;
        r[30] = if sb == 31 { sa + 4 } else { sa };
        r[26] = (db + 1) & 31;
        r[29] = if db == 31 { da + 4 } else { da };
    }
}

/// A bit-by-bit model of the searches, as MAME runs them.
fn search_ref(mem: &[u8], r: &mut [u32; 32], sub: u32) -> u32 {
    let get = |a: u32| u32::from_le_bytes(mem[a as usize..a as usize + 4].try_into().unwrap());
    let down = sub & 1 == 1;
    let want = (sub >> 1) & 1;
    if r[28] == 0 {
        return 1;
    }
    let mut bit = r[27] & 31;
    let mut src = r[30] & !3;
    loop {
        let data = get(src);
        while r[28] != 0 {
            if (data >> bit) & 1 == want {
                if down {
                    bit += 1;
                    if bit == 32 {
                        bit = 0;
                        src = src.wrapping_add(4);
                    }
                } else if bit == 0 {
                    bit = 31;
                    src = src.wrapping_sub(4);
                } else {
                    bit -= 1;
                }
                r[27] = bit;
                r[30] = src;
                return 0;
            }
            let mut next = false;
            if down {
                if bit == 0 {
                    bit = 31;
                    src = src.wrapping_sub(4);
                    next = true;
                } else {
                    bit -= 1;
                }
            } else {
                bit += 1;
                if bit == 32 {
                    bit = 0;
                    src = src.wrapping_add(4);
                    next = true;
                }
            }
            r[28] -= 1;
            r[29] = r[29].wrapping_add(1);
            if next {
                break;
            }
        }
        r[27] = bit;
        r[30] = src;
        if r[28] == 0 {
            return 1;
        }
    }
}

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u32 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        (self.0 >> 16) as u32
    }
}

fn run_string(c: &mut Cpu) -> usize {
    let mut n = 0;
    loop {
        n += 1;
        c.step();
        if c.pc != BASE {
            return n;
        }
        assert!(n < 10_000);
    }
}

#[test]
fn arithmetic_bit_strings_match_the_bit_by_bit_model() {
    let mut rng = Rng(0x9E37_79B9_7F4A_7C15);
    for case in 0..3000 {
        let sub = 8 + rng.next() % 8;
        let mut c = Cpu::new(Variant::V810, &[(0x1F << 10) | sub as u16]);
        for a in (0x4000..0x4100).step_by(4) {
            let x = rng.next();
            c.w32(a, x);
        }
        let mut r = [0u32; 32];
        r[26] = rng.next();
        r[27] = rng.next();
        r[28] = rng.next() % 140;
        r[29] = 0x4000 + (rng.next() % 32) * 4;
        r[30] = if case % 5 == 0 {
            r[29] + (rng.next() % 2) * 4
        } else {
            0x4000 + (rng.next() % 32) * 4
        };
        for (i, v) in r.iter().enumerate().skip(26) {
            c.set(regs::r(i as u16), *v);
        }
        let mut mem = c.mem.bytes.clone();
        let zero = r[28] == 0;
        bitop_ref(&mut mem, &mut r, sub);
        if zero {
            r[26] &= 31;
            r[27] &= 31;
            r[29] &= !3;
            r[30] &= !3;
        }
        run_string(&mut c);
        assert_eq!(
            &c.mem.bytes[0x4000..0x4100],
            &mem[0x4000..0x4100],
            "case {case} sub {sub:x}"
        );
        for (i, v) in r.iter().enumerate().skip(26) {
            assert_eq!(c.r(i as u16), *v, "case {case} r{i}");
        }
    }
}

#[test]
fn searches_match_the_bit_by_bit_model() {
    let mut rng = Rng(0x1234_5678_9ABC_DEF1);
    for case in 0..3000 {
        let sub = rng.next() % 4;
        let mut c = Cpu::new(Variant::V810, &[(0x1F << 10) | sub as u16]);
        for a in (0x4000..0x4100).step_by(4) {
            let x = match rng.next() % 3 {
                0 => 0,
                1 => u32::MAX,
                _ => rng.next(),
            };
            c.w32(a, x);
        }
        let mut r = [0u32; 32];
        r[27] = rng.next() % 32;
        r[28] = rng.next() % 120;
        r[29] = rng.next() % 1000;
        r[30] = 0x4040 + (rng.next() % 16) * 4 + (rng.next() % 4);
        for (i, v) in r.iter().enumerate().skip(27) {
            c.set(regs::r(i as u16), *v);
        }
        let z = search_ref(&c.mem.bytes, &mut r, sub);
        run_string(&mut c);
        assert_eq!(c.get(regs::Z), z, "case {case} sub {sub}");
        for (i, v) in r.iter().enumerate().skip(27) {
            assert_eq!(c.r(i as u16), *v, "case {case} sub {sub} r{i}");
        }
    }
}

#[test]
fn bit_string_cycles() {
    let mut c = Cpu::new(Variant::V810, &[(0x1F << 10) | 0x0B]);
    c.set(regs::r(28), 8);
    c.set(regs::r(29), 0x4000);
    c.set(regs::r(30), 0x4100);
    c.step();
    assert_eq!(c.pc, BASE + 2);
    assert_eq!(c.clock(), 32);
    let mut c = Cpu::new(Variant::V810, &[(0x1F << 10) | 0x0B]);
    c.set(regs::r(28), 0);
    c.step();
    assert_eq!(c.clock(), 14);
    let mut c = Cpu::new(Variant::V810, &[0x1F << 10]);
    c.set(regs::r(28), 0);
    c.step();
    assert_eq!(c.clock(), 13);
    assert_eq!(c.get(regs::Z), 1);
}

/// A V810 single: finite, not denormal (or zero).
fn normal(rng: &mut Rng) -> u32 {
    let e = 1 + rng.next() % 254;
    let e = match rng.next() % 4 {
        0 => 127 + rng.next() % 8,
        1 => 120 + rng.next() % 16,
        _ => e,
    };
    let x = (rng.next() & 0x807F_FFFF) | (e << 23);
    if rng.next().is_multiple_of(30) {
        x & 0x8000_0000
    } else {
        x
    }
}

fn reserved(x: u32) -> bool {
    let e = (x >> 23) & 0xFF;
    x & 0x7FFF_FFFF != 0 && (e == 0 || e == 0xFF)
}

/// What the V810 does for `ADDF.S`..`DIVF.S` (`k` 0 to 3) of `a` (reg2) and
/// `b` (reg1): the result written (if any), the flags FPF ORs in, and the
/// exception code taken (if any).
fn fp_ref(k: u32, a: u32, b: u32) -> (Option<u32>, u32, Option<u32>) {
    if reserved(a) || reserved(b) {
        return (None, 0x20, Some(0xFF60));
    }
    if k == 3 && b & 0x7FFF_FFFF == 0 {
        return if a & 0x7FFF_FFFF == 0 {
            (None, 0x10, Some(0xFF70))
        } else {
            (None, 0x08, Some(0xFF68))
        };
    }
    let (x, y) = (f32::from_bits(a), f32::from_bits(b));
    let r = match k {
        0 => x + y,
        1 => x - y,
        2 => x * y,
        _ => x / y,
    };
    let (dx, dy) = (f64::from(x), f64::from(y));
    let exact = match k {
        0 => dx + dy,
        1 => dx - dy,
        2 => dx * dy,
        _ => dx / dy,
    };
    let inexact = match k {
        3 => f64::from(r) * dy != dx,
        2 => f64::from(r) != exact,
        _ => {
            let (ea, eb) = ((a >> 23) & 0xFF, (b >> 23) & 0xFF);
            let far = a & 0x7FFF_FFFF != 0 && b & 0x7FFF_FFFF != 0 && ea.abs_diff(eb) > 24;
            far || f64::from(r) != exact
        }
    };
    let bits = r.to_bits();
    if (bits >> 23) & 0xFF == 0xFF {
        let scaled = (exact * 2f64.powi(-192)) as f32;
        return (Some(scaled.to_bits()), 0x05, Some(0xFF64));
    }
    let tiny =
        k >= 2 && bits & 0x7FFF_FFFF == 0x0080_0000 && exact.abs() < f64::from(f32::MIN_POSITIVE);
    if ((bits >> 23) & 0xFF == 0 && (bits & 0x7FFF_FFFF != 0 || inexact)) || tiny {
        return (Some(bits & 0x8000_0000), 0x03, None);
    }
    (Some(bits), u32::from(inexact), None)
}

#[test]
fn float_arithmetic_matches_ieee_single_with_the_v810_flags() {
    let mut rng = Rng(0xDEAD_BEEF_0BAD_F00D);
    let cycles = [9, 12, 8, 44];
    for case in 0..20000 {
        let k = rng.next() % 4;
        let a = if case % 97 == 0 {
            0x7F80_0000 | (rng.next() % 3)
        } else {
            normal(&mut rng)
        };
        let b = if case % 89 == 0 {
            rng.next() % 3
        } else {
            normal(&mut rng)
        };
        let mut c = Cpu::new(Variant::V810, &f7(1, 2, 4 + k as u16));
        c.set(regs::CHCW, 2);
        c.set(regs::r(1), b);
        c.set(regs::r(2), a);
        c.step();
        let (r, f, exc) = fp_ref(k, a, b);
        assert_eq!(c.r(2), r.unwrap_or(a), "case {case} k {k} {a:#x} {b:#x}");
        assert_eq!(c.get(regs::FPF), f, "case {case} k {k} {a:#x} {b:#x}");
        assert_eq!(c.clock(), cycles[k as usize]);
        match exc {
            Some(code) => {
                assert_eq!(c.pc, 0xFFFF_FF60);
                assert_eq!(c.get(regs::ECR) & 0xFFFF, code);
                assert_eq!(c.get(regs::EIPC), BASE);
                assert_eq!((c.get(regs::EIPSW) >> 4) & 0x3F, f);
            }
            None => {
                assert_eq!(c.pc, BASE + 4);
                let r = r.unwrap();
                let zero = r & 0x7FFF_FFFF == 0;
                let neg = !zero && r >> 31 == 1;
                assert_eq!(
                    c.flags(),
                    (u32::from(zero), u32::from(neg), 0, u32::from(neg))
                );
            }
        }
    }
}

#[test]
fn float_compare_and_conversions() {
    let c = one8(&f7(1, 2, 0), &[(1, 0x8000_0000), (2, 0)]);
    assert_eq!(c.flags(), (1, 0, 0, 0));
    let c = one8(
        &f7(1, 2, 0),
        &[(1, 1.5f32.to_bits()), (2, (-2.0f32).to_bits())],
    );
    assert_eq!(c.flags(), (0, 1, 0, 1));
    assert_eq!(c.r(2), (-2.0f32).to_bits());
    assert_eq!(c.clock(), 7);
    let c = one8(&f7(1, 2, 0), &[(1, 1), (2, 0)]);
    assert_eq!(c.pc, 0xFFFF_FF60);
    let c = one8(&f7(1, 2, 2), &[(1, 0x0100_0001)]);
    assert_eq!(c.r(2), (0x0100_0001 as f32).to_bits());
    assert_eq!(c.get(regs::FPF), 1);
    assert_eq!(c.clock(), 5);
    let c = one8(&f7(1, 2, 2), &[(1, 0xFFFF_FFFF)]);
    assert_eq!(c.r(2), (-1.0f32).to_bits());
    assert_eq!(c.flags(), (0, 1, 0, 1));
    assert_eq!(c.get(regs::FPF), 0);
    let mut rng = Rng(77);
    for _ in 0..5000 {
        let a = normal(&mut rng);
        let x = f32::from_bits(a);
        for (sub, trunc) in [(3u16, false), (11, true)] {
            let mut c = Cpu::new(Variant::V810, &f7(1, 2, sub));
            c.set(regs::CHCW, 2);
            c.set(regs::r(1), a);
            c.set(regs::r(2), 0x5555);
            c.set(regs::CY, 1);
            c.step();
            let v = if trunc {
                x.trunc()
            } else {
                x.round_ties_even()
            };
            if (-2147483648.0..2147483648.0).contains(&f64::from(v)) {
                let i = v as i32 as u32;
                assert_eq!(c.r(2), i, "{a:#x}");
                assert_eq!(c.get(regs::FPF), u32::from(v != x), "{a:#x}");
                assert_eq!(c.flags(), (u32::from(i == 0), i >> 31, 0, 1));
                assert_eq!(c.clock(), if trunc { 8 } else { 9 });
            } else {
                assert_eq!(c.r(2), 0x5555, "{a:#x}");
                assert_eq!(c.pc, 0xFFFF_FF60);
                assert_eq!(c.get(regs::ECR), 0xFF70);
                assert_eq!(c.get(regs::FPF), 0x10);
            }
        }
    }
}

#[test]
fn float_underflow_and_overflow() {
    let tiny = f32::MIN_POSITIVE.to_bits();
    let c = one8(&f7(1, 2, 6), &[(1, 0x3F00_0000), (2, tiny)]);
    assert_eq!(c.r(2), 0);
    assert_eq!(c.get(regs::FPF), 3);
    assert_eq!(c.flags(), (1, 0, 0, 0));
    assert_eq!(c.pc, BASE + 4);
    let big = f32::MAX.to_bits();
    let c = one8(&f7(1, 2, 4), &[(1, big), (2, big)]);
    assert_eq!(c.pc, 0xFFFF_FF60);
    assert_eq!(c.get(regs::ECR), 0xFF64);
    assert_eq!(c.get(regs::FPF), 5);
    assert_eq!(
        c.r(2),
        (((f64::from(f32::MAX) * 2.0) * 2f64.powi(-192)) as f32).to_bits()
    );
}

/// The table walk of the Virtual Boy's VSU cases (`ld.w`, `cmp`, `be` not
/// taken, `ld.h`, `ld.h`, `st.b`, `add`, `cmp`, `be` taken) on the console's
/// 16-bit bus takes NEC's clocks (table 5-11 of U10082EJ1V0UM00): a lone
/// `ld.w` 5, then `ld.h` 3 and 2 after a load, a branch 3 taken and 1 not,
/// the rest 1, so 18 per pass and its `st.b` writes 18 clocks apart. On a
/// 32-bit bus the `ld.w` takes 2 clocks less. With the instruction cache off
/// (CHCW.ICE clear, as after reset) each of the four 32-bit instructions takes
/// 2 more to fetch its second halfword: 26.
#[test]
fn a_table_walk_takes_necs_clocks_per_pass() {
    let pass = |bus: Bus, cache: bool| {
        let code = [
            f1(0x33, 10, 11),
            0x0000,
            f1(0x13, 0, 11),
            bcond(0x2, 0x40),
            f1(0x31, 10, 12),
            0x0004,
            f1(0x31, 10, 13),
            0x0006,
            f1(0x34, 11, 12),
            0x0000,
            f1(0x11, 8, 10),
            f1(0x13, 0, 13),
            bcond(0x2, -24),
        ];
        let mut c = Cpu::new(Variant::Nvc, &code);
        c.opts.bus = bus;
        c.set(regs::CHCW, if cache { 2 } else { 0 });
        c.set(regs::r(10), 0x4000);
        for k in 0..4u32 {
            c.w32(0x4000 + 8 * k, 0x8000 + k);
            c.w32(0x4004 + 8 * k, 0x0000_0055);
        }
        let mut writes = Vec::new();
        for _ in 0..27 {
            let at = c.pc;
            c.step();
            if at == BASE + 16 {
                writes.push(c.clock());
            }
        }
        assert_eq!(writes.len(), 3, "{writes:?}");
        (writes[1] - writes[0], writes[2] - writes[1])
    };
    assert_eq!(pass(Bus::Halves, true), (18, 18));
    assert_eq!(pass(Bus::Words, true), (16, 16));
    assert_eq!(pass(Bus::Halves, false), (26, 26));
}

/// Table 5-11, note 3: a store takes 1 clock, and 2 once two or more stores
/// ran just before it; a word on a 16-bit bus takes 4 then. OUT is the same.
/// With the cache off each store takes 2 more to fetch its second halfword.
#[test]
fn a_run_of_stores_takes_one_clock_more_from_the_third() {
    let run = |op: u16, bus: Bus, cache: bool| {
        let code = [
            f1(op, 1, 2),
            0x0000,
            f1(op, 1, 2),
            0x0004,
            f1(op, 1, 2),
            0x0008,
            f1(op, 1, 2),
            0x000C,
        ];
        let mut c = Cpu::new(Variant::Nvc, &code);
        c.opts.bus = bus;
        c.set(regs::CHCW, if cache { 2 } else { 0 });
        c.set(regs::r(1), 0x2000);
        let mut ticks = Vec::new();
        for _ in 0..4 {
            let before = c.clock();
            c.step();
            ticks.push(c.clock() - before);
        }
        ticks
    };
    assert_eq!(run(0x34, Bus::Halves, true), [1, 1, 2, 2]);
    assert_eq!(run(0x37, Bus::Halves, true), [1, 1, 4, 4]);
    assert_eq!(run(0x37, Bus::Words, true), [1, 1, 2, 2]);
    assert_eq!(run(0x3C, Bus::Halves, true), [1, 1, 2, 2]);
    assert_eq!(run(0x3F, Bus::Halves, true), [1, 1, 4, 4]);
    assert_eq!(run(0x34, Bus::Halves, false), [3, 3, 4, 4]);
}

/// The lifted fetch (each instruction checks the subblock it starts in and,
/// a 4-byte instruction starting mid-subblock, the one it crosses into)
/// charges, at every instruction, what a lookup of every halfword of every
/// instruction charges, and leaves the same tags and
/// valid bits: compared before each instruction runs, so an interrupt
/// accepted at any instruction sees the reference's clocks. The run takes a
/// loop to an aligned target, a loop over two blocks to a mid-subblock
/// target with interrupts accepted before an aligned and before a
/// mid-subblock instruction (each handler on the loop's cache indices, so it
/// evicts the loop), a call and return to mid-subblock addresses, a taken
/// branch to itself left by a handler on its index that moves EIPC, and a
/// CHCW clear in a loop.
#[test]
fn the_lifted_fetch_charges_what_a_lookup_per_halfword_charges() {
    const MOVEA: u16 = 0x28;
    const ORI: u16 = 0x2C;
    let mut c = Cpu::new(Variant::Nvc, &[]);
    c.opts.bus = Bus::Halves;
    let put = |c: &mut Cpu, at: u32, hw: &[u16]| {
        for (i, w) in hw.iter().enumerate() {
            c.w16(at + 2 * i as u32, *w);
        }
    };
    let nop = f1(0, 0, 0);
    let dec = f1(0x11, 0x1F, 1);
    let reti = f1(0x19, 0, 0);
    put(&mut c, 0x1100, &[f1(MOVEA, 0, 1), 4, dec, bcond(0xA, -2)]);
    put(
        &mut c,
        0x1108,
        &[
            f1(MOVEA, 0, 1),
            3,
            nop,
            dec,
            f1(MOVEA, 0, 2),
            0,
            bcond(0xA, -6),
        ],
    );
    let jal = 0x1146i32 - 0x1116;
    put(
        &mut c,
        0x1116,
        &[(0x2B << 10) | ((jal >> 16) as u16 & 0x3FF), jal as u16],
    );
    put(&mut c, 0x111A, &[f1(0x03, 0, 0), nop, bcond(0x2, 0)]);
    put(
        &mut c,
        0x1120,
        &[
            f1(ORI, 0, 2),
            0x8003,
            f1(MOVEA, 0, 1),
            2,
            f1(0x1C, 24, 2),
            dec,
            bcond(0xA, -4),
            nop,
        ],
    );
    put(&mut c, 0x1146, &[nop, f1(0x06, 31, 0)]);
    put(&mut c, 0x150C, &[nop, nop, nop, reti]);
    put(&mut c, 0x151C, &[f1(0x1C, 0, 5), reti]);
    c.set(regs::r(5), 0x1120);
    c.set(regs::CHCW, 2);
    c.pc = 0x1100;
    let mut reference = Icache::default();
    let (mut at_loop, mut at_self, mut steps, mut taken) = (0, 0, 0, Vec::new());
    let interrupt = |c: &mut Cpu, handler: u32| {
        let back = c.pc;
        let psw = c.psw();
        c.set(regs::EIPC, back);
        c.set(regs::EIPSW, psw);
        c.pc = handler;
    };
    while c.pc != 0x1130 {
        steps += 1;
        assert!(steps < 500, "runs away at {:#x}", c.pc);
        let before = c.pc;
        if c.pc == 0x110E {
            at_loop += 1;
            if at_loop == 2 {
                interrupt(&mut c, 0x150C);
            }
        }
        if c.pc == 0x1110 && at_loop == 3 {
            at_loop += 1;
            interrupt(&mut c, 0x150C);
        }
        if c.pc == 0x111E {
            at_self += 1;
            if at_self == 5 {
                interrupt(&mut c, 0x151C);
            }
        }
        if c.pc != before {
            taken.push((before, c.m.cache.borrow().clocks, reference.clocks));
        }
        assert_eq!(
            c.m.cache.borrow().clocks,
            reference.clocks,
            "clocks before the instruction at {:#x}",
            c.pc
        );
        let pc = c.pc;
        let h = c.mem.bytes[pc as usize] as u16 | (c.mem.bytes[pc as usize + 1] as u16) << 8;
        let len = if h >> 10 >= 0x28 { 4 } else { 2 };
        if c.get(regs::CHCW) & 2 != 0 {
            reference.check(pc, 3);
            if len == 4 {
                reference.check(pc + 2, 3);
            }
        }
        let ldsr_chcw = h >> 10 == 0x1C && h & 31 == 24;
        let value = c.r((h >> 5) & 31);
        c.step();
        if ldsr_chcw && value & 0x31 == 1 {
            reference.clear(value);
        }
    }
    let model = c.m.cache.borrow().clone();
    assert_eq!(taken.len(), 3, "{taken:x?}");
    assert!(at_loop >= 3 && at_self >= 5, "{at_loop} {at_self}");
    assert_eq!(model.clocks, reference.clocks);
    assert_eq!(model.tag, reference.tag);
    assert_eq!(model.valid, reference.valid);
    assert!(
        model.lookups < reference.lookups,
        "{} lookups against {}",
        model.lookups,
        reference.lookups
    );
    assert!(reference.clocks > 0);
}
