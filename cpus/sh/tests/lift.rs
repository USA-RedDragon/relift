//! The SH-2 lifter on the IR interpreter: every one of the 65536 words lifts
//! to a block that verifies (an illegal one to the illegal instruction
//! exception, and in a delay slot to the slot illegal one), every encoding
//! gives the state, memory, issue cycles and exit of the SH-1/SH-2
//! Programming Manual, with the edge cases of its flags, and the division
//! step and the multiply-accumulates match the manual's C (with MAME's
//! reading of MAC.L's saturation) on many operands.

use std::cell::{Cell, RefCell};

use relift_cpu_sh::{
    Entry, ILLEGAL, Lifted, Options, SLEEP, SLOT_ILLEGAL, Sh, SyncPolicy, Variant, decode,
    encodings, entry, lift_bytes, regs,
};
use relift_guest::Frontend;
use relift_ir::interp::{self, Devices, Error, Fault, FlatMemory, GuestMemory, Intrinsics, State};
use relift_ir::{Endian, Flow, IoMap, Next, Op, Reg};

const BASE: u32 = 0x1000;
const STACK: u32 = 0x8000;
const VBR: u32 = 0x400;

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
    opts: Options,
    pc: u32,
}

impl Cpu {
    fn new(code: &[u16]) -> Cpu {
        let mut c = Cpu {
            st: State::new(regs::DECLS.len()),
            mem: FlatMemory {
                base: 0,
                bytes: vec![0u8; 0x10000],
            },
            m: Machine::default(),
            opts: Options::new(IoMap::memory(), Variant::Sh2),
            pc: BASE,
        };
        for (i, w) in code.iter().enumerate() {
            c.w16(BASE + 2 * i as u32, *w);
        }
        c.set(regs::SP, STACK);
        c.set(regs::VBR, VBR);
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

    fn t(&self) -> u32 {
        self.get(regs::T)
    }

    fn w8(&mut self, a: u32, v: u8) {
        self.mem.bytes[a as usize] = v;
    }

    fn w16(&mut self, a: u32, v: u16) {
        self.mem.bytes[a as usize..a as usize + 2].copy_from_slice(&v.to_be_bytes());
    }

    fn w32(&mut self, a: u32, v: u32) {
        self.mem.bytes[a as usize..a as usize + 4].copy_from_slice(&v.to_be_bytes());
    }

    fn r8(&self, a: u32) -> u8 {
        self.mem.bytes[a as usize]
    }

    fn r16(&self, a: u32) -> u16 {
        u16::from_be_bytes([self.mem.bytes[a as usize], self.mem.bytes[a as usize + 1]])
    }

    fn r32(&self, a: u32) -> u32 {
        let a = a as usize;
        u32::from_be_bytes(self.mem.bytes[a..a + 4].try_into().unwrap())
    }

    fn lift(&self, pc: u64) -> Lifted {
        let a = (pc as usize) & 0xFFFF;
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

    /// Runs one block at the current PC; gives its length and flow.
    fn step(&mut self) -> (u32, Flow) {
        let l = self.lift(u64::from(self.pc));
        let (next, flow) = self.exec(&l);
        self.pc = next as u32;
        (l.len, flow)
    }

    fn steps(&mut self, n: usize) {
        for _ in 0..n {
            self.step();
        }
    }

    fn clock(&self) -> u64 {
        self.m.clock.get()
    }

    fn sr(&self) -> u32 {
        (self.get(regs::M) << 9)
            | (self.get(regs::Q) << 8)
            | (self.get(regs::IMASK) << 4)
            | (self.get(regs::S) << 1)
            | self.get(regs::T)
    }
}

/// Runs `code` from [`BASE`] for `n` blocks after `setup`.
fn run(code: &[u16], n: usize, setup: impl FnOnce(&mut Cpu)) -> Cpu {
    let mut c = Cpu::new(code);
    setup(&mut c);
    c.steps(n);
    c
}

/// Runs one instruction with registers `rs` set; gives the CPU.
fn one(op: u16, rs: &[(u16, u32)]) -> Cpu {
    run(&[op, 0x0009], 1, |c| {
        for (n, v) in rs {
            c.set(regs::r(*n), *v);
        }
    })
}

const NOP: u16 = 0x0009;

fn rr(top: u16, n: u16, m: u16, low: u16) -> u16 {
    (top << 12) | (n << 8) | (m << 4) | low
}

#[test]
fn every_word_lifts_and_illegal_words_take_their_exception() {
    let mut legal = 0;
    let mut slot_ok = 0;
    for w in 0..=u16::MAX {
        let mut bytes = [0u8; 4];
        bytes[..2].copy_from_slice(&w.to_be_bytes());
        bytes[2..].copy_from_slice(&NOP.to_be_bytes());
        let opts = Options::new(IoMap::memory(), Variant::Sh2);
        let l = lift_bytes(&bytes, u64::from(BASE), &opts).expect("lifts");
        l.block.verify().expect("verifies");
        match decode(w, Variant::Sh2) {
            Some(_) => {
                legal += 1;
                assert_eq!(l.vector, None, "{w:#06x}");
            }
            None => assert_eq!(l.vector, Some(ILLEGAL), "{w:#06x}"),
        }
        let mut slot = [0u8; 4];
        slot[..2].copy_from_slice(&0xA010u16.to_be_bytes());
        slot[2..].copy_from_slice(&w.to_be_bytes());
        let s = lift_bytes(&slot, u64::from(BASE), &opts).expect("lifts in a slot");
        s.block.verify().expect("verifies in a slot");
        if s.vector.is_none() {
            assert_eq!(s.len, 4);
            slot_ok += 1;
        } else {
            assert_eq!(s.vector, Some(SLOT_ILLEGAL), "{w:#06x} in a slot");
        }
    }
    assert_eq!(legal, 53752);
    let branches: u32 = [
        "BT", "BF", "BTS", "BFS", "BRA", "BSR", "BRAF", "BSRF", "JMP", "JSR", "RTS", "RTE", "TRAPA",
    ]
    .iter()
    .map(|n| {
        encodings(Variant::Sh2)
            .filter(|e| e.1 == *n)
            .map(|e| 1u32 << (16 - e.2.count_ones()))
            .sum::<u32>()
    })
    .sum();
    assert_eq!(slot_ok, 53752 - branches);
    assert_eq!(branches, 4 * 256 + 2 * 4096 + 4 * 16 + 2 + 256);
}

#[test]
fn issue_cycles_are_the_manuals() {
    let two = [
        "MULL", "DMULSL", "DMULUL", "STCL_SR", "STCL_GBR", "STCL_VBR",
    ];
    let three = [
        "TSTB_gbr", "ANDB_gbr", "ORB_gbr", "XORB_gbr", "LDCL_SR", "LDCL_GBR", "LDCL_VBR", "SLEEP",
        "MACW", "MACL", "BT",
    ];
    let delayed = ["BRA", "BSR", "BRAF", "BSRF", "JMP", "JSR", "RTS"];
    for (e, name, mask, value) in encodings(Variant::Sh2) {
        let want = match name {
            n if two.contains(&n) => 2,
            n if three.contains(&n) => 3,
            n if delayed.contains(&n) => 3,
            "BTS" => 3,
            "BFS" => 2,
            "RTE" => 5,
            "TASB" => 4,
            "TRAPA" => 8,
            _ => 1,
        };
        let w = value | (0x0120 & !mask);
        let mut c = Cpu::new(&[w, NOP]);
        c.set(regs::T, 1);
        c.set(regs::r(1), 0x2000);
        c.set(regs::r(2), 0x3000);
        c.set(regs::PR, 0x1100);
        c.w32(STACK, 0x1200);
        c.step();
        assert_eq!(c.clock(), want, "{e:?} ({w:#06x})");
    }
}

#[test]
fn not_taken_branches_take_their_short_count() {
    for (w, n) in [(0x8901u16, 1), (0x8B01, 3), (0x8D01, 2), (0x8F01, 3)] {
        let c = run(&[w, NOP, NOP], 1, |c| c.set(regs::T, 0));
        assert_eq!(c.clock(), n, "{w:#06x}");
    }
}

#[test]
fn moves_of_immediates_and_registers() {
    assert_eq!(one(0xE180, &[]).r(1), 0xFFFF_FF80);
    assert_eq!(one(0xE17F, &[]).r(1), 0x7F);
    assert_eq!(one(rr(6, 2, 3, 3), &[(3, 0xDEAD_BEEF)]).r(2), 0xDEAD_BEEF);
    let c = run(&[0x0129, NOP], 1, |c| c.set(regs::T, 1));
    assert_eq!(c.r(1), 1);
    let c = run(&[0x0008, NOP], 1, |c| c.set(regs::T, 1));
    assert_eq!(c.t(), 0);
    let c = run(&[0x0018, NOP], 1, |c| c.set(regs::T, 0));
    assert_eq!(c.t(), 1);
    let c = run(&[NOP, NOP], 1, |c| c.set(regs::T, 1));
    assert_eq!((c.t(), c.pc, c.clock()), (1, BASE + 2, 1));
}

#[test]
fn r0_indexed_forms_of_every_size() {
    for (low, k) in [(4u16, 1u32), (5, 2), (6, 4)] {
        let c = one(
            rr(0, 3, 1, low),
            &[(0, 0x10), (1, 0x8182_8384), (3, 0x2000)],
        );
        match k {
            1 => assert_eq!(c.r8(0x2010), 0x84),
            2 => assert_eq!(c.r16(0x2010), 0x8384),
            _ => assert_eq!(c.r32(0x2010), 0x8182_8384),
        }
    }
    for (low, want) in [
        (0xCu16, 0xFFFF_FF81u32),
        (0xD, 0xFFFF_8182),
        (0xE, 0x8182_8384),
    ] {
        let mut c = Cpu::new(&[rr(0, 4, 3, low), NOP]);
        c.set(regs::r(0), 0x10);
        c.set(regs::r(3), 0x2000);
        c.w32(0x2010, 0x8182_8384);
        c.step();
        assert_eq!(c.r(4), want);
    }
}

#[test]
fn loads_sign_extend_and_memory_is_big_endian() {
    let mut c = Cpu::new(&[rr(6, 1, 2, 0), rr(6, 3, 2, 1), rr(6, 4, 2, 2), NOP]);
    c.set(regs::r(2), 0x2000);
    c.w32(0x2000, 0x8899_AABB);
    c.steps(3);
    assert_eq!(c.r(1), 0xFFFF_FF88);
    assert_eq!(c.r(3), 0xFFFF_8899);
    assert_eq!(c.r(4), 0x8899_AABB);
    let mut c = Cpu::new(&[rr(2, 2, 1, 2), rr(2, 3, 1, 1), rr(2, 4, 1, 0), NOP]);
    c.set(regs::r(1), 0x1122_3344);
    c.set(regs::r(2), 0x2000);
    c.set(regs::r(3), 0x2010);
    c.set(regs::r(4), 0x2020);
    c.steps(3);
    assert_eq!(c.mem.bytes[0x2000..0x2004], [0x11, 0x22, 0x33, 0x44]);
    assert_eq!(c.r16(0x2010), 0x3344);
    assert_eq!(c.r8(0x2020), 0x44);
}

#[test]
fn the_byte_order_is_the_lifters() {
    let mut c = Cpu::new(&[]);
    c.w16(BASE, 0x2212u16.swap_bytes());
    c.opts.endian = Some(Endian::Little);
    c.set(regs::r(1), 0x1122_3344);
    c.set(regs::r(2), 0x2000);
    c.step();
    assert_eq!(c.mem.bytes[0x2000..0x2004], [0x44, 0x33, 0x22, 0x11]);
    let mut o = Options::new(IoMap::memory(), Variant::Sh4);
    assert_eq!(o.byte_order(), Endian::Little);
    o.variant = Variant::Sh2;
    assert_eq!(o.byte_order(), Endian::Big);
}

#[test]
fn pre_decrement_and_post_increment() {
    for (low, k) in [(4u16, 1u32), (5, 2), (6, 4)] {
        let c = one(rr(2, 2, 1, low), &[(1, 0xAABB_CCDD), (2, 0x2010)]);
        assert_eq!(c.r(2), 0x2010 - k);
        match k {
            1 => assert_eq!(c.r8(0x200F), 0xDD),
            2 => assert_eq!(c.r16(0x200E), 0xCCDD),
            _ => assert_eq!(c.r32(0x200C), 0xAABB_CCDD),
        }
    }
    let c = one(rr(2, 2, 2, 6), &[(2, 0x2010)]);
    assert_eq!(c.r32(0x200C), 0x2010, "Rm is read before the decrement");
    for (low, k) in [(4u16, 1u32), (5, 2), (6, 4)] {
        let mut c = Cpu::new(&[rr(6, 1, 2, low), NOP]);
        c.set(regs::r(2), 0x2000);
        c.w32(0x2000, 0x8001_0203);
        c.step();
        assert_eq!(c.r(2), 0x2000 + k);
        let want = match k {
            1 => 0xFFFF_FF80,
            2 => 0xFFFF_8001,
            _ => 0x8001_0203,
        };
        assert_eq!(c.r(1), want);
    }
    let mut c = Cpu::new(&[rr(6, 2, 2, 6), NOP]);
    c.set(regs::r(2), 0x2000);
    c.w32(0x2000, 0x1234_5678);
    c.step();
    assert_eq!(c.r(2), 0x1234_5678, "the load wins when m is n");
}

#[test]
fn indexed_displacement_and_gbr_forms() {
    let c = one(rr(0, 3, 1, 6), &[(0, 0x10), (1, 0x5555_6666), (3, 0x2000)]);
    assert_eq!(c.r32(0x2010), 0x5555_6666);
    let mut c = Cpu::new(&[rr(0, 4, 3, 0xD), NOP]);
    c.set(regs::r(0), 0x10);
    c.set(regs::r(3), 0x2000);
    c.w16(0x2010, 0x8000);
    c.step();
    assert_eq!(c.r(4), 0xFFFF_8000);
    let c = one(0x1213, &[(1, 0xCAFE_F00D), (2, 0x2000)]);
    assert_eq!(c.r32(0x200C), 0xCAFE_F00D);
    let mut c = Cpu::new(&[0x5123, NOP]);
    c.set(regs::r(2), 0x2000);
    c.w32(0x200C, 0x0BAD_F00D);
    c.step();
    assert_eq!(c.r(1), 0x0BAD_F00D);
    let c = one(0x8025, &[(0, 0x1234_56AB), (2, 0x2000)]);
    assert_eq!(c.r8(0x2005), 0xAB);
    let c = one(0x8125, &[(0, 0x1234_56AB), (2, 0x2000)]);
    assert_eq!(c.r16(0x200A), 0x56AB);
    let mut c = Cpu::new(&[0x8425, 0x8525, NOP]);
    c.set(regs::r(2), 0x2000);
    c.w8(0x2005, 0x90);
    c.w16(0x200A, 0x9001);
    c.step();
    assert_eq!(c.r(0), 0xFFFF_FF90);
    c.step();
    assert_eq!(c.r(0), 0xFFFF_9001);
    for (code, k) in [(0xC002u16, 1u32), (0xC102, 2), (0xC202, 4)] {
        let mut c = Cpu::new(&[code, NOP]);
        c.set(regs::GBR, 0x2000);
        c.set(regs::r(0), 0x8182_8384);
        c.step();
        let a = 0x2000 + 2 * k;
        match k {
            1 => assert_eq!(c.r8(a), 0x84),
            2 => assert_eq!(c.r16(a), 0x8384),
            _ => assert_eq!(c.r32(a), 0x8182_8384),
        }
        let mut c = Cpu::new(&[code | 0x0400, NOP]);
        c.set(regs::GBR, 0x2000);
        c.w32(a, 0x8182_8384);
        c.step();
        let want = match k {
            1 => 0xFFFF_FF81,
            2 => 0xFFFF_8182,
            _ => 0x8182_8384,
        };
        assert_eq!(c.r(0), want);
    }
}

#[test]
fn pc_relative_operands() {
    let mut c = Cpu::new(&[0x9102, NOP]);
    c.w16(BASE + 4 + 4, 0x8001);
    c.step();
    assert_eq!(c.r(1), 0xFFFF_8001);
    let mut c = Cpu::new(&[NOP, 0xD201, NOP]);
    c.w32(((BASE + 2 + 4) & !3) + 4, 0x1357_9BDF);
    c.steps(2);
    assert_eq!(c.r(2), 0x1357_9BDF, "the PC is rounded down to a longword");
    let c = run(&[NOP, 0xC703, NOP], 2, |_| {});
    assert_eq!(c.r(0), ((BASE + 2 + 4) & !3) + 12);
}

#[test]
fn pc_relative_data_in_a_delay_slot_reads_the_target_plus_2() {
    let mut c = Cpu::new(&[0xA00E, 0xD101]);
    let target = BASE + 4 + 0x1C;
    c.w32(((target + 2) & !3) + 4, 0x2468_ACE0);
    c.step();
    assert_eq!(c.pc, target);
    assert_eq!(c.r(1), 0x2468_ACE0);
}

#[test]
fn swaps_and_extract() {
    assert_eq!(one(rr(6, 1, 2, 8), &[(2, 0x1122_3344)]).r(1), 0x1122_4433);
    assert_eq!(one(rr(6, 1, 2, 9), &[(2, 0x1122_3344)]).r(1), 0x3344_1122);
    let c = one(rr(2, 1, 2, 0xD), &[(1, 0x1122_3344), (2, 0x5566_7788)]);
    assert_eq!(c.r(1), 0x7788_1122);
}

#[test]
fn add_sub_and_their_carries() {
    assert_eq!(one(rr(3, 1, 2, 0xC), &[(1, 5), (2, 7)]).r(1), 12);
    assert_eq!(one(0x71FF, &[(1, 5)]).r(1), 4);
    let c = run(&[rr(3, 1, 2, 0xE), NOP], 1, |c| {
        c.set(regs::r(1), 0xFFFF_FFFF);
        c.set(regs::r(2), 0);
        c.set(regs::T, 1);
    });
    assert_eq!((c.r(1), c.t()), (0, 1));
    let c = run(&[rr(3, 1, 2, 0xE), NOP], 1, |c| {
        c.set(regs::r(1), 1);
        c.set(regs::r(2), 2);
        c.set(regs::T, 1);
    });
    assert_eq!((c.r(1), c.t()), (4, 0));
    for (a, b, t) in [
        (0x7FFF_FFFFu32, 1u32, 1u32),
        (0x8000_0000, 0xFFFF_FFFF, 1),
        (0x7FFF_FFFF, 0xFFFF_FFFF, 0),
        (1, 1, 0),
    ] {
        let c = one(rr(3, 1, 2, 0xF), &[(1, a), (2, b)]);
        assert_eq!(
            (c.r(1), c.t()),
            (a.wrapping_add(b), t),
            "ADDV {a:#x} {b:#x}"
        );
    }
    assert_eq!(one(rr(3, 1, 2, 8), &[(1, 5), (2, 7)]).r(1), 0xFFFF_FFFE);
    let c = run(&[rr(3, 1, 2, 0xA), NOP], 1, |c| {
        c.set(regs::r(1), 0);
        c.set(regs::r(2), 0);
        c.set(regs::T, 1);
    });
    assert_eq!((c.r(1), c.t()), (0xFFFF_FFFF, 1));
    let c = run(&[rr(3, 1, 2, 0xA), NOP], 1, |c| {
        c.set(regs::r(1), 5);
        c.set(regs::r(2), 3);
        c.set(regs::T, 1);
    });
    assert_eq!((c.r(1), c.t()), (1, 0));
    for (a, b, t) in [
        (0x8000_0000u32, 1u32, 1u32),
        (0x7FFF_FFFF, 0xFFFF_FFFF, 1),
        (0, 1, 0),
        (0x8000_0000, 0x8000_0000, 0),
    ] {
        let c = one(rr(3, 1, 2, 0xB), &[(1, a), (2, b)]);
        assert_eq!(
            (c.r(1), c.t()),
            (a.wrapping_sub(b), t),
            "SUBV {a:#x} {b:#x}"
        );
    }
    assert_eq!(one(rr(6, 1, 2, 0xB), &[(2, 1)]).r(1), 0xFFFF_FFFF);
    for (m, t, r, tt) in [
        (0u32, 0u32, 0u32, 0u32),
        (0, 1, 0xFFFF_FFFF, 1),
        (1, 0, 0xFFFF_FFFF, 1),
    ] {
        let c = run(&[rr(6, 1, 2, 0xA), NOP], 1, |c| {
            c.set(regs::r(2), m);
            c.set(regs::T, t);
        });
        assert_eq!((c.r(1), c.t()), (r, tt), "NEGC {m} {t}");
    }
}

#[test]
fn compares() {
    let cmp = |low: u16, n: u32, m: u32| one(rr(3, 1, 2, low), &[(1, n), (2, m)]).t();
    assert_eq!(cmp(0, 3, 3), 1);
    assert_eq!(cmp(0, 3, 4), 0);
    assert_eq!(cmp(2, 0xFFFF_FFFF, 1), 1);
    assert_eq!(cmp(2, 1, 1), 1);
    assert_eq!(cmp(2, 0, 1), 0);
    assert_eq!(cmp(3, 0xFFFF_FFFF, 1), 0);
    assert_eq!(cmp(3, 1, 1), 1);
    assert_eq!(cmp(6, 1, 1), 0);
    assert_eq!(cmp(6, 0x8000_0000, 1), 1);
    assert_eq!(cmp(7, 1, 0xFFFF_FFFF), 1);
    assert_eq!(cmp(7, 1, 1), 0);
    assert_eq!(one(0x8880, &[(0, 0xFFFF_FF80)]).t(), 1);
    assert_eq!(one(0x8880, &[(0, 0x80)]).t(), 0);
    assert_eq!(one(0x4111, &[(1, 0)]).t(), 1);
    assert_eq!(one(0x4111, &[(1, 0x8000_0000)]).t(), 0);
    assert_eq!(one(0x4115, &[(1, 0)]).t(), 0);
    assert_eq!(one(0x4115, &[(1, 1)]).t(), 1);
    assert_eq!(one(0x4115, &[(1, 0x8000_0000)]).t(), 0);
    let st = |n: u32, m: u32| one(rr(2, 1, 2, 0xC), &[(1, n), (2, m)]).t();
    assert_eq!(st(0x1122_3344, 0x5566_3377), 1);
    assert_eq!(st(0x1122_3344, 0x5566_7788), 0);
    assert_eq!(st(0xAA00_0000, 0xAA11_2233), 1);
}

#[test]
fn decrement_and_extends() {
    let c = one(0x4110, &[(1, 1)]);
    assert_eq!((c.r(1), c.t()), (0, 1));
    let c = one(0x4110, &[(1, 0)]);
    assert_eq!((c.r(1), c.t()), (0xFFFF_FFFF, 0));
    let x = 0x1234_8586;
    assert_eq!(one(rr(6, 1, 2, 0xE), &[(2, x)]).r(1), 0xFFFF_FF86);
    assert_eq!(one(rr(6, 1, 2, 0xF), &[(2, x)]).r(1), 0xFFFF_8586);
    assert_eq!(one(rr(6, 1, 2, 0xC), &[(2, x)]).r(1), 0x86);
    assert_eq!(one(rr(6, 1, 2, 0xD), &[(2, x)]).r(1), 0x8586);
}

/// DIV1 as the manual's C gives it: `(rn, q, t)` after one step.
fn div1_ref(rn: u32, rm: u32, q: u32, m: u32, t: u32) -> (u32, u32, u32) {
    let old_q = q;
    let mut q = u32::from(rn & 0x8000_0000 != 0);
    let mut rn = (rn << 1) | t;
    let tmp0 = rn;
    let tmp1 = match (old_q, m) {
        (0, 0) | (1, 1) => {
            rn = rn.wrapping_sub(rm);
            u32::from(rn > tmp0)
        }
        _ => {
            rn = rn.wrapping_add(rm);
            u32::from(rn < tmp0)
        }
    };
    q = match (old_q, m, q) {
        (0, 0, 0) | (0, 1, 1) | (1, 0, 0) | (1, 1, 1) => tmp1,
        _ => u32::from(tmp1 == 0),
    };
    (rn, q, u32::from(q == m))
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

#[test]
fn div1_steps_match_the_manuals_c() {
    let mut rng = Rng(0x9E37_79B9_7F4A_7C15);
    let l = Cpu::new(&[rr(3, 1, 2, 4), NOP]).lift(u64::from(BASE));
    for i in 0..4000 {
        let (rn, rm) = (rng.next(), if i % 7 == 0 { 0 } else { rng.next() });
        let (q, m, t) = (rng.next() & 1, rng.next() & 1, rng.next() & 1);
        let mut c = Cpu::new(&[]);
        c.set(regs::r(1), rn);
        c.set(regs::r(2), rm);
        c.set(regs::Q, q);
        c.set(regs::M, m);
        c.set(regs::T, t);
        c.exec(&l);
        assert_eq!(
            (c.r(1), c.get(regs::Q), c.t()),
            div1_ref(rn, rm, q, m, t),
            "DIV1 rn {rn:#x} rm {rm:#x} q {q} m {m} t {t}"
        );
    }
}

#[test]
fn division_sequences_give_the_quotients() {
    let mut code = vec![0x0019u16];
    for _ in 0..32 {
        code.push(0x4224);
        code.push(rr(3, 1, 3, 4));
    }
    code.push(0x4224);
    code.push(NOP);
    let mut rng = Rng(77);
    for _ in 0..40 {
        let d = rng.next() | 1;
        let hi = rng.next() % d;
        let lo = rng.next();
        let c = run(&code, 66, |c| {
            c.set(regs::r(1), hi);
            c.set(regs::r(2), lo);
            c.set(regs::r(3), d);
        });
        let want = ((u64::from(hi) << 32) | u64::from(lo)) / u64::from(d);
        assert_eq!(c.r(2), want as u32, "{hi:#x}:{lo:#x} / {d:#x}");
    }
    let c = run(&[rr(3, 4, 4, 4), NOP], 1, |c| {
        c.set(regs::r(4), 0x4000_0001);
        c.set(regs::T, 1);
    });
    assert_eq!(
        (c.r(4), c.get(regs::Q), c.t()),
        (0, 0, 1),
        "DIV1 Rn,Rn divides by the shifted Rn"
    );
    let c = one(rr(2, 1, 2, 7), &[(1, 0x8000_0000), (2, 1)]);
    assert_eq!((c.get(regs::Q), c.get(regs::M), c.t()), (1, 0, 1));
    let c = one(rr(2, 1, 2, 7), &[(1, 0x8000_0000), (2, 0x8000_0000)]);
    assert_eq!((c.get(regs::Q), c.get(regs::M), c.t()), (1, 1, 0));
    let c = run(&[0x0019, NOP], 1, |c| {
        c.set(regs::Q, 1);
        c.set(regs::M, 1);
        c.set(regs::T, 1);
    });
    assert_eq!((c.get(regs::Q), c.get(regs::M), c.t()), (0, 0, 0));
}

#[test]
fn multiplies() {
    let c = one(rr(0, 1, 2, 7), &[(1, 0x1234_5678), (2, 0x9ABC_DEF0)]);
    assert_eq!(c.get(regs::MACL), 0x1234_5678u32.wrapping_mul(0x9ABC_DEF0));
    let c = one(rr(2, 1, 2, 0xF), &[(1, 0xFFFF_8000), (2, 0x0001_7FFF)]);
    assert_eq!(c.get(regs::MACL), (-32768i32 * 32767) as u32);
    let c = one(rr(2, 1, 2, 0xE), &[(1, 0xFFFF_FFFF), (2, 0x0001_FFFF)]);
    assert_eq!(c.get(regs::MACL), 0xFFFE_0001);
    let c = one(rr(3, 1, 2, 0xD), &[(1, 0xFFFF_FFFF), (2, 0x7FFF_FFFF)]);
    assert_eq!(
        (c.get(regs::MACH), c.get(regs::MACL)),
        (0xFFFF_FFFF, 0x8000_0001)
    );
    let c = one(rr(3, 1, 2, 5), &[(1, 0xFFFF_FFFF), (2, 0xFFFF_FFFF)]);
    assert_eq!(
        (c.get(regs::MACH), c.get(regs::MACL)),
        (0xFFFF_FFFE, 0x0000_0001)
    );
    let c = run(&[0x0028, NOP], 1, |c| {
        c.set(regs::MACH, 5);
        c.set(regs::MACL, 6);
    });
    assert_eq!((c.get(regs::MACH), c.get(regs::MACL)), (0, 0));
}

/// MAC.W as the manual's C gives it on the SH-2.
fn macw_ref(x: u16, y: u16, mach: u32, macl: u32, s: u32) -> (u32, u32) {
    let p = i32::from(x as i16) * i32::from(y as i16);
    if s == 1 {
        let (r, ov) = (macl as i32).overflowing_add(p);
        if ov {
            (mach | 1, if p < 0 { 0x8000_0000 } else { 0x7FFF_FFFF })
        } else {
            (mach, r as u32)
        }
    } else {
        let r = ((u64::from(mach) << 32) | u64::from(macl)).wrapping_add(i64::from(p) as u64);
        ((r >> 32) as u32, r as u32)
    }
}

/// MAC.L: the 64-bit sum, saturated with S to the 48-bit range toward the
/// product's sign when it leaves it.
fn macl_ref(x: u32, y: u32, mach: u32, macl: u32, s: u32) -> (u32, u32) {
    let p = i64::from(x as i32) * i64::from(y as i32);
    let r = ((u64::from(mach) << 32) | u64::from(macl)).wrapping_add(p as u64);
    let r = if s == 1 && r > 0x0000_7FFF_FFFF_FFFF && r < 0xFFFF_8000_0000_0000 {
        if (x ^ y) >> 31 == 1 {
            0xFFFF_8000_0000_0000
        } else {
            0x0000_7FFF_FFFF_FFFF
        }
    } else {
        r
    };
    ((r >> 32) as u32, r as u32)
}

#[test]
fn multiply_accumulate_with_and_without_saturation() {
    let mut rng = Rng(5);
    let macw = Cpu::new(&[rr(4, 1, 2, 0xF), NOP]).lift(u64::from(BASE));
    let macl = Cpu::new(&[rr(0, 1, 2, 0xF), NOP]).lift(u64::from(BASE));
    for i in 0..3000 {
        let s = (i & 1) as u32;
        let (mach, macl0) = match i % 5 {
            0 => (0x0000_7FFF, 0xFFFF_FF00),
            1 => (0xFFFF_8000, 0x0000_0100),
            2 => (0, 0x7FFF_FFF0),
            _ => (rng.next(), rng.next()),
        };
        let (a, b) = (rng.next(), rng.next());
        let mut c = Cpu::new(&[]);
        c.set(regs::r(1), 0x2000);
        c.set(regs::r(2), 0x3000);
        c.w32(0x2000, a);
        c.w32(0x3000, b);
        c.set(regs::S, s);
        c.set(regs::MACH, mach);
        c.set(regs::MACL, macl0);
        c.exec(&macw);
        let want = macw_ref((a >> 16) as u16, (b >> 16) as u16, mach, macl0, s);
        assert_eq!(
            (c.get(regs::MACH), c.get(regs::MACL)),
            want,
            "MAC.W s {s} {a:#x} {b:#x} {mach:#x}:{macl0:#x}"
        );
        assert_eq!((c.r(1), c.r(2)), (0x2002, 0x3002));
        c.set(regs::r(1), 0x2000);
        c.set(regs::r(2), 0x3000);
        c.set(regs::MACH, mach);
        c.set(regs::MACL, macl0);
        c.exec(&macl);
        let want = macl_ref(a, b, mach, macl0, s);
        assert_eq!(
            (c.get(regs::MACH), c.get(regs::MACL)),
            want,
            "MAC.L s {s} {a:#x} {b:#x} {mach:#x}:{macl0:#x}"
        );
        assert_eq!((c.r(1), c.r(2)), (0x2004, 0x3004));
    }
    let mut c = Cpu::new(&[rr(4, 1, 1, 0xF), NOP]);
    c.set(regs::r(1), 0x2000);
    c.w16(0x2000, 3);
    c.w16(0x2002, 5);
    c.step();
    assert_eq!(
        (c.get(regs::MACL), c.r(1)),
        (15, 0x2004),
        "Rn and Rm the same"
    );
}

#[test]
fn logic() {
    let x = 0xF0F0_1234;
    let y = 0x0FF0_FF00;
    assert_eq!(one(rr(2, 1, 2, 9), &[(1, x), (2, y)]).r(1), x & y);
    assert_eq!(one(rr(2, 1, 2, 0xB), &[(1, x), (2, y)]).r(1), x | y);
    assert_eq!(one(rr(2, 1, 2, 0xA), &[(1, x), (2, y)]).r(1), x ^ y);
    assert_eq!(one(rr(6, 1, 2, 7), &[(2, y)]).r(1), !y);
    assert_eq!(one(0xC9F0, &[(0, 0xFFFF_FFFF)]).r(0), 0xF0);
    assert_eq!(one(0xCB80, &[(0, 0x1000_0000)]).r(0), 0x1000_0080);
    assert_eq!(one(0xCAFF, &[(0, 0xFFFF_FFFF)]).r(0), 0xFFFF_FF00);
    assert_eq!(one(rr(2, 1, 2, 8), &[(1, 0xF0), (2, 0x0F)]).t(), 1);
    assert_eq!(one(rr(2, 1, 2, 8), &[(1, 0xF0), (2, 0x1F)]).t(), 0);
    assert_eq!(one(0xC880, &[(0, 0xFFFF_FF7F)]).t(), 1);
    assert_eq!(one(0xC880, &[(0, 0x80)]).t(), 0);
    for (op, init, want, t) in [
        (0xCC0Fu16, 0xF0u8, 0xF0u8, 1u32),
        (0xCC0F, 0x01, 0x01, 0),
        (0xCD0F, 0xF5, 0x05, 9),
        (0xCF0F, 0xF0, 0xFF, 9),
        (0xCE0F, 0xFF, 0xF0, 9),
    ] {
        let mut c = Cpu::new(&[op, NOP]);
        c.set(regs::GBR, 0x2000);
        c.set(regs::r(0), 0x10);
        c.set(regs::T, 9 & 1);
        c.w8(0x2010, init);
        c.step();
        assert_eq!(c.r8(0x2010), want, "{op:#06x}");
        if t != 9 {
            assert_eq!(c.t(), t, "{op:#06x}");
        }
    }
    for (init, t) in [(0u8, 1u32), (0x7F, 0), (0x80, 0)] {
        let mut c = Cpu::new(&[0x411B, NOP]);
        c.set(regs::r(1), 0x2000);
        c.w8(0x2000, init);
        c.step();
        assert_eq!((c.r8(0x2000), c.t()), (init | 0x80, t));
    }
}

#[test]
fn shifts_and_rotates() {
    let x = 0x8000_0001u32;
    let sh = |low: u16, x: u32, t: u32| {
        let c = run(&[0x4100 | low, NOP], 1, |c| {
            c.set(regs::r(1), x);
            c.set(regs::T, t);
        });
        (c.r(1), c.t())
    };
    assert_eq!(sh(0x00, x, 0), (2, 1));
    assert_eq!(sh(0x20, x, 0), (2, 1));
    assert_eq!(sh(0x01, x, 0), (0x4000_0000, 1));
    assert_eq!(sh(0x21, x, 0), (0xC000_0000, 1));
    assert_eq!(sh(0x04, x, 0), (3, 1));
    assert_eq!(sh(0x05, x, 0), (0xC000_0000, 1));
    assert_eq!(sh(0x24, x, 0), (2, 1));
    assert_eq!(sh(0x24, 0, 1), (1, 0));
    assert_eq!(sh(0x25, x, 0), (0x4000_0000, 1));
    assert_eq!(sh(0x25, 0, 1), (0x8000_0000, 0));
    let y = 0x1234_5678u32;
    assert_eq!(sh(0x08, y, 1).0, y << 2);
    assert_eq!(sh(0x18, y, 1).0, y << 8);
    assert_eq!(sh(0x28, y, 1).0, y << 16);
    assert_eq!(sh(0x09, y, 1).0, y >> 2);
    assert_eq!(sh(0x19, y, 1).0, y >> 8);
    assert_eq!(sh(0x29, y, 1), (y >> 16, 1), "SHLR16 keeps T");
}

#[test]
fn conditional_branches() {
    let c = run(&[0x8902, NOP, NOP], 1, |c| c.set(regs::T, 1));
    assert_eq!(c.pc, BASE + 4 + 4);
    let c = run(&[0x8902, NOP, NOP], 1, |c| c.set(regs::T, 0));
    assert_eq!(c.pc, BASE + 2);
    let c = run(&[0x8BFE, NOP, NOP], 1, |c| c.set(regs::T, 0));
    assert_eq!(c.pc, BASE);
    for t in [0u32, 1] {
        let c = run(&[0x8D05, 0x7101, NOP], 1, |c| c.set(regs::T, t));
        assert_eq!(c.r(1), 1, "the slot runs either way");
        assert_eq!(c.pc, if t == 1 { BASE + 4 + 10 } else { BASE + 4 });
        let c = run(&[0x8F05, 0x7101, NOP], 1, |c| c.set(regs::T, t));
        assert_eq!(c.pc, if t == 0 { BASE + 4 + 10 } else { BASE + 4 });
    }
    let c = run(&[0x8D05, 0x0008, NOP], 1, |c| c.set(regs::T, 1));
    assert_eq!(c.pc, BASE + 14, "the condition is read before the slot");
}

#[test]
fn delayed_branches_take_their_target_before_the_slot() {
    let mut c = Cpu::new(&[0xAFFE, 0x7101]);
    let (len, flow) = c.step();
    assert_eq!((len, c.pc, c.r(1)), (4, BASE, 1));
    assert_eq!(flow, Flow::Jump);
    let mut c = Cpu::new(&[0xB010, NOP]);
    let (_, flow) = c.step();
    assert_eq!((c.pc, c.get(regs::PR)), (BASE + 4 + 0x20, BASE + 4));
    assert_eq!(
        flow,
        Flow::Call {
            ret: u64::from(BASE + 4)
        }
    );
    let c = run(&[0x0123, NOP], 1, |c| c.set(regs::r(1), 0x100));
    assert_eq!(c.pc, BASE + 4 + 0x100);
    let c = run(&[0x0103, NOP], 1, |c| c.set(regs::r(1), 0xFFFF_FFF0));
    assert_eq!((c.pc, c.get(regs::PR)), (BASE + 4 - 0x10, BASE + 4));
    let c = run(&[0x412B, 0x7104], 1, |c| c.set(regs::r(1), 0x3000));
    assert_eq!(
        (c.pc, c.r(1)),
        (0x3000, 0x3004),
        "JMP uses Rm before the slot"
    );
    let c = run(&[0x410B, NOP], 1, |c| c.set(regs::r(1), 0x3000));
    assert_eq!((c.pc, c.get(regs::PR)), (0x3000, BASE + 4));
    let mut c = Cpu::new(&[0x000B, 0x412A]);
    c.set(regs::PR, 0x3000);
    c.set(regs::r(1), 0x5000);
    let (_, flow) = c.step();
    assert_eq!(
        (c.pc, c.get(regs::PR)),
        (0x3000, 0x5000),
        "RTS reads PR first"
    );
    assert_eq!(flow, Flow::Return);
}

#[test]
fn illegal_slots_and_illegal_words() {
    for slot in [0xA000u16, 0xFFFF, 0x002B, 0xC310, 0x8900] {
        let mut c = Cpu::new(&[0xA010, slot]);
        c.w32(VBR + 4 * u32::from(SLOT_ILLEGAL), 0x3000);
        c.set(regs::T, 1);
        c.set(regs::IMASK, 0xA);
        let l = c.lift(u64::from(BASE));
        assert_eq!(l.vector, Some(SLOT_ILLEGAL), "{slot:#06x}");
        c.exec(&l);
        assert_eq!(c.r(15), STACK - 8);
        assert_eq!(c.r32(STACK - 4), 0xA1, "SR stacked");
        assert_eq!(c.r32(STACK - 8), BASE, "the branch's address stacked");
        assert_eq!(c.get(regs::IMASK), 0xA);
    }
    let mut c = Cpu::new(&[NOP, 0xFFFF]);
    c.w32(VBR + 4 * u32::from(ILLEGAL), 0x3000);
    c.steps(2);
    assert_eq!(c.pc, 0x3000);
    assert_eq!(c.r32(STACK - 8), BASE + 2);
}

#[test]
fn control_registers() {
    let c = one(0x410E, &[(1, 0xFFFF_FFFF)]);
    assert_eq!(c.sr(), 0x3F3);
    let c = run(&[0x0102, NOP], 1, |c| {
        c.set(regs::M, 1);
        c.set(regs::IMASK, 0xF);
        c.set(regs::T, 1);
    });
    assert_eq!(c.r(1), 0x2F1);
    let c = one(0x411E, &[(1, 0xABCD)]);
    assert_eq!(c.get(regs::GBR), 0xABCD);
    let c = one(0x412E, &[(1, 0x1230)]);
    assert_eq!(c.get(regs::VBR), 0x1230);
    let c = run(&[0x0112, 0x0222, NOP], 2, |c| c.set(regs::GBR, 7));
    assert_eq!((c.r(1), c.r(2)), (7, VBR));
    for (ld, st, r) in [
        (0x410Au16, 0x020Au16, regs::MACH),
        (0x411A, 0x021A, regs::MACL),
        (0x412A, 0x022A, regs::PR),
    ] {
        let c = run(&[ld, st, NOP], 2, |c| c.set(regs::r(1), 0x8765_4321));
        assert_eq!((c.get(r), c.r(2)), (0x8765_4321, 0x8765_4321));
    }
    for (pop, push, r, cyc) in [
        (0x4107u16, 0x4203u16, regs::T, 5u64),
        (0x4117, 0x4213, regs::GBR, 5),
        (0x4127, 0x4223, regs::VBR, 5),
        (0x4106, 0x4202, regs::MACH, 2),
        (0x4116, 0x4212, regs::MACL, 2),
        (0x4126, 0x4222, regs::PR, 2),
    ] {
        let mut c = Cpu::new(&[pop, push, NOP]);
        c.set(regs::r(1), 0x2000);
        c.set(regs::r(2), 0x3000);
        c.w32(0x2000, 0x0000_0301);
        c.steps(2);
        assert_eq!(c.r(1), 0x2004);
        assert_eq!(c.r(2), 0x2FFC);
        assert_eq!(c.r32(0x2FFC), 0x301, "{pop:#06x}");
        assert_eq!(c.get(r) & 1, 1);
        assert_eq!(c.clock(), cyc, "{pop:#06x} {push:#06x}");
    }
}

#[test]
fn trapa_and_rte() {
    let mut c = Cpu::new(&[0xC320, NOP]);
    c.w32(VBR + 0x80, 0x3000);
    c.set(regs::T, 1);
    c.set(regs::IMASK, 3);
    let (_, flow) = c.step();
    assert_eq!(c.pc, 0x3000);
    assert_eq!(c.r(15), STACK - 8);
    assert_eq!(c.r32(STACK - 4), 0x31);
    assert_eq!(c.r32(STACK - 8), BASE + 2);
    assert_eq!(
        flow,
        Flow::Call {
            ret: u64::from(BASE + 2)
        }
    );
    c.w16(0x3000, 0x002B);
    c.w16(0x3002, 0x7105);
    c.set(regs::T, 0);
    c.set(regs::IMASK, 0xF);
    let before = c.clock();
    let (len, flow) = c.step();
    assert_eq!((len, flow), (4, Flow::Return));
    assert_eq!(c.pc, BASE + 2);
    assert_eq!((c.t(), c.get(regs::IMASK), c.r(15)), (1, 3, STACK));
    assert_eq!(c.r(1), 5, "the slot runs");
    assert_eq!(c.clock() - before, 5);
}

#[test]
fn sleep_calls_the_per_cpu_layer() {
    let mut c = Cpu::new(&[0x001B, NOP]);
    let l = c.lift(u64::from(BASE));
    assert!(matches!(
        l.block.insts.last().map(|i| &i.op),
        Some(Op::Sync)
    ));
    c.exec(&l);
    assert_eq!(*c.m.calls.borrow(), vec![SLEEP]);
    assert_eq!(c.clock(), 3);
}

#[test]
fn entry_blocks() {
    let mut c = Cpu::new(&[]);
    c.w32(VBR + 4 * 70, 0x3000);
    c.set(regs::RET, 0x1234);
    c.set(regs::LEVEL, 0xC);
    c.set(regs::IMASK, 2);
    c.set(regs::S, 1);
    let l = c.lift(entry(Entry::Interrupt, 70));
    assert_eq!((l.len, l.vector), (0, Some(70)));
    assert!(matches!(
        l.block.insts.last().map(|i| &i.op),
        Some(Op::Sync)
    ));
    let (next, _) = c.exec(&l);
    assert_eq!(next, 0x3000);
    assert_eq!(c.r32(STACK - 4), 0x22, "the old mask is stacked");
    assert_eq!(c.r32(STACK - 8), 0x1234);
    assert_eq!(c.get(regs::IMASK), 0xC);
    let mut c = Cpu::new(&[]);
    c.w32(VBR + 4 * 9, 0x3100);
    c.set(regs::RET, 0x4444);
    c.set(regs::IMASK, 2);
    let l = c.lift(entry(Entry::Exception, 9));
    let (next, _) = c.exec(&l);
    assert_eq!((next, c.get(regs::IMASK)), (0x3100, 2));
    assert_eq!(c.clock(), 8);
    let o = Options::new(IoMap::memory(), Variant::Sh2);
    assert!(lift_bytes(&[], entry(Entry::Interrupt, 0) | 0x200, &o).is_err());
}

#[test]
fn sync_points() {
    let mut o = Options::new(IoMap::memory(), Variant::Sh2);
    let ends = |o: &Options, w: u16| {
        let mut b = [0u8; 4];
        b[..2].copy_from_slice(&w.to_be_bytes());
        b[2..].copy_from_slice(&NOP.to_be_bytes());
        let l = lift_bytes(&b, u64::from(BASE), o).unwrap();
        matches!(l.block.insts.last().map(|i| &i.op), Some(Op::Sync))
    };
    assert!(ends(&o, 0xA010));
    assert!(ends(&o, 0x410E), "LDC Rm,SR writes the mask");
    assert!(ends(&o, 0x2212), "IoStores syncs after a store");
    assert!(!ends(&o, 0x7101));
    o.sync = SyncPolicy::Blocks;
    assert!(!ends(&o, 0x2212));
    o.sync = SyncPolicy::Every;
    assert!(ends(&o, 0x7101));
}

#[test]
fn the_frontend_lifts_and_the_other_variants_are_named() {
    let f = Sh::new(IoMap::memory(), Variant::Sh2);
    let b = f.lift(&[0x71, 0x01, 0x00, 0x09], 0x100).expect("lifts");
    assert_eq!(b.exit.next, Next::Const(0x102));
    assert_eq!(f.link_register(), Some(regs::PR));
    let f = Sh::new(IoMap::memory(), Variant::Sh4);
    let b = f.lift(&[0x01, 0x71, 0x09, 0x00], 0x100).expect("lifts");
    assert_eq!(b.exit.next, Next::Const(0x102));
    assert_eq!(f.regs().len(), regs::SH4_DECLS.len());
    let o = Options::new(IoMap::memory(), Variant::Sh2);
    assert!(lift_bytes(&[0x71], 0x100, &o).is_err());
    assert!(
        lift_bytes(&[0xA0, 0x10], 0x100, &o).is_err(),
        "a slot past the bytes"
    );
    assert!(lift_bytes(&[0x00, 0x09], 0x101, &o).is_err());
}
