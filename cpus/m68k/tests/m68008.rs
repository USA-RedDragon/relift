//! The MC68008 variant on the IR interpreter: the 68000 on an 8-bit data
//! bus and 20 address lines. The clock totals are from the Motorola
//! "M68000 8-/16-/32-Bit Microprocessors User's Manual" (M68000UM/AD),
//! Section 7 "8-Bit Instruction Execution Times", where each read or
//! write is one byte cycle of 4 clocks; each assertion names its table.

use std::cell::RefCell;
use std::collections::BTreeMap;
use std::rc::Rc;

use relift_cpu_m68k::lift::rt::{SITE, XSITE};
use relift_cpu_m68k::{Lifted, Options, TAS, Variant, lift_bytes, regs};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, Flow, IoMap, IoRange, Op, Width};

const V: Variant = Variant::M68008;

/// Sparse guest memory behind the 48-pin MC68008's 20 address lines: an
/// address wraps at 1 MB.
#[derive(Clone, Default)]
struct Ram(Rc<RefCell<BTreeMap<u32, u8>>>);

impl GuestMemory for Ram {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let m = self.0.borrow();
        for (k, b) in buf.iter_mut().enumerate() {
            *b = *m
                .get(&((addr as u32).wrapping_add(k as u32) & 0xF_FFFF))
                .unwrap_or(&0);
        }
        Ok(())
    }
    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut m = self.0.borrow_mut();
        for (k, b) in data.iter().enumerate() {
            m.insert((addr as u32).wrapping_add(k as u32) & 0xF_FFFF, *b);
        }
        Ok(())
    }
}

/// Every address a device, so each access is logged with its clock.
struct Bus {
    map: IoMap,
    now: u64,
    log: Vec<(u64, bool, u32, usize)>,
}

impl Devices for Bus {
    fn tick(&mut self, cycles: u64) {
        self.now += cycles;
    }
    fn map(&self) -> &IoMap {
        &self.map
    }
    fn io_read(
        &mut self,
        mem: &mut dyn GuestMemory,
        addr: u64,
        buf: &mut [u8],
    ) -> Result<(), Fault> {
        self.log.push((self.now, false, addr as u32, buf.len()));
        mem.read(addr, buf)
    }
    fn io_write(&mut self, mem: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        self.log.push((self.now, true, addr as u32, data.len()));
        mem.write(addr, data)
    }
    fn sync(
        &mut self,
        _state: &mut State,
        _mem: &mut dyn GuestMemory,
        _next: u64,
    ) -> Result<Option<u64>, Error> {
        Ok(None)
    }
}

struct Calls(Ram);

impl Intrinsics for Calls {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        if name == TAS {
            let a = args[0] as u32;
            let mut m = self.0.0.borrow_mut();
            let v = *m.get(&a).unwrap_or(&0);
            m.insert(a, v | 0x80);
            return Ok(u128::from(v));
        }
        Ok(0)
    }
}

struct Cpu {
    var: Variant,
    s: State,
    ram: Ram,
    bus: Bus,
    blocks: BTreeMap<u64, Lifted>,
}

impl Cpu {
    fn new() -> Cpu {
        Cpu::of(V)
    }

    fn of(var: Variant) -> Cpu {
        let mut s = State::new(regs::file().len());
        regs::set_sr(&mut s.regs, 0x2700);
        s.regs[usize::from(regs::ISP.0)] = 0x8000;
        Cpu {
            var,
            s,
            ram: Ram::default(),
            bus: Bus {
                map: IoMap {
                    ranges: Vec::new(),
                    default: AddrClass::Device,
                },
                now: 0,
                log: Vec::new(),
            },
            blocks: BTreeMap::new(),
        }
    }

    fn load(&mut self, at: u32, words: &[u16]) {
        let mut r = self.ram.clone();
        for (i, w) in words.iter().enumerate() {
            r.write(u64::from(at) + 2 * i as u64, &w.to_be_bytes())
                .unwrap();
        }
    }

    fn mem(&self, a: u32, n: usize) -> Vec<u8> {
        let mut buf = vec![0; n];
        self.ram.clone().read(u64::from(a), &mut buf).unwrap();
        buf
    }

    fn reg(&self, r: relift_ir::Reg) -> u32 {
        self.s.regs[usize::from(r.0)] as u32
    }

    fn set(&mut self, r: relift_ir::Reg, v: u32) {
        self.s.regs[usize::from(r.0)] = u128::from(v);
    }

    fn lift(&mut self, at: u64) -> &Lifted {
        let bytes = self.mem(at as u32, 10);
        let mut opts = Options::new(self.bus.map.clone());
        opts.variant = self.var;
        self.blocks
            .entry(at)
            .or_insert_with(|| lift_bytes(&bytes, at, &opts).expect("lifts"))
    }

    fn step(&mut self, mut at: u64) -> u64 {
        loop {
            let block = self.lift(at).block.clone();
            let mut calls = Calls(self.ram.clone());
            let mut ram = self.ram.clone();
            let o = interp::run_with(&block, &mut self.s, &mut ram, &mut calls, &mut self.bus)
                .expect("runs");
            match o.flow {
                Flow::Trap(c) if (XSITE..XSITE + 0x100).contains(&c) => {
                    at = self.var.xsite_addr(at, c - XSITE)
                }
                Flow::Trap(c) if (SITE..XSITE).contains(&c) => {
                    at = self.var.site_addr(at, c - SITE)
                }
                _ => return o.next,
            }
        }
    }
}

/// The clocks of one instruction at 0x400 from a fresh state.
fn clocks(words: &[u16], setup: impl FnOnce(&mut Cpu)) -> u64 {
    clocks_on(V, words, setup)
}

/// The clocks of one instruction at 0x400 on `var`.
fn clocks_on(var: Variant, words: &[u16], setup: impl FnOnce(&mut Cpu)) -> u64 {
    let mut c = Cpu::of(var);
    c.load(0x400, words);
    setup(&mut c);
    c.step(0x400);
    c.bus.now
}

/// Sets A0.
fn a0(v: u32) -> impl FnOnce(&mut Cpu) {
    move |c: &mut Cpu| c.set(regs::areg(0), v)
}

#[test]
fn moves_and_nop_follow_tables_7_2_to_7_4_7_6_and_7_13() {
    assert_eq!(clocks(&[0x4E71], |_| {}), 8, "NOP 8(2/0), Table 7-13");
    assert_eq!(
        clocks(&[0x1200], |_| {}),
        8,
        "MOVE.B D0,D1 8(2/0), Table 7-2"
    );
    assert_eq!(
        clocks(&[0x3200], |_| {}),
        8,
        "MOVE.W D0,D1 8(2/0), Table 7-3"
    );
    assert_eq!(
        clocks(&[0x2200], |_| {}),
        8,
        "MOVE.L D0,D1 8(2/0), Table 7-4"
    );
    assert_eq!(
        clocks(&[0x1010], a0(0x1000)),
        12,
        "MOVE.B (A0),D0 12(3/0), Table 7-2"
    );
    assert_eq!(
        clocks(&[0x3010], a0(0x1000)),
        16,
        "MOVE.W (A0),D0 16(4/0), Table 7-3"
    );
    assert_eq!(
        clocks(&[0x2010], a0(0x1000)),
        24,
        "MOVE.L (A0),D0 24(6/0), Table 7-4"
    );
    assert_eq!(
        clocks(&[0x2028, 0x0010], a0(0x1000)),
        32,
        "MOVE.L d16(A0),D0 32(8/0), Table 7-4"
    );
    assert_eq!(
        clocks(&[0x1080], a0(0x1000)),
        12,
        "MOVE.B D0,(A0) 12(2/1), Table 7-2"
    );
    assert_eq!(
        clocks(&[0x3080], a0(0x1000)),
        16,
        "MOVE.W D0,(A0) 16(2/2), Table 7-3"
    );
    assert_eq!(
        clocks(&[0x2080], a0(0x1000)),
        24,
        "MOVE.L D0,(A0) 24(2/4), Table 7-4"
    );
    assert_eq!(clocks(&[0x7007], |_| {}), 8, "MOVEQ 8(2/0), Table 7-6");
}

#[test]
fn arithmetic_follows_tables_7_1_and_7_5_to_7_8() {
    assert_eq!(
        clocks(&[0xD081], |_| {}),
        12,
        "ADD.L D1,D0 12(2/0), Table 7-5 note **"
    );
    assert_eq!(
        clocks(&[0xD0BC, 0x0001, 0x0000], |_| {}),
        28,
        "ADD.L #,D0: 12(2/0) plus #<data> long 16(4/0), Tables 7-5 and 7-1"
    );
    assert_eq!(
        clocks(&[0x0680, 0x0001, 0x0000], |_| {}),
        28,
        "ADDI.L #,D0 28(6/0), Table 7-6"
    );
    assert_eq!(
        clocks(&[0x5280], |_| {}),
        12,
        "ADDQ.L #1,D0 12(2/0), Table 7-6"
    );
    assert_eq!(clocks(&[0x4280], |_| {}), 10, "CLR.L D0 10(2/0), Table 7-7");
    assert_eq!(
        clocks(&[0xE388], |_| {}),
        14,
        "LSL.L #1,D0 12+2n(2/0), Table 7-8"
    );
    assert_eq!(clocks(&[0x4840], |_| {}), 8, "SWAP 8(2/0), Table 7-13");
    assert_eq!(clocks(&[0xC340], |_| {}), 10, "EXG 10(2/0), Table 7-13");
}

#[test]
fn mulu_and_muls_take_42_plus_2n_per_table_7_5() {
    assert_eq!(
        clocks(&[0xC0C1], |_| {}),
        42,
        "MULU D1,D0, no one bits, Table 7-5"
    );
    assert_eq!(
        clocks(&[0xC0C1], |c| c.set(regs::dreg(1), 0xFFFF)),
        74,
        "MULU D1,D0, 16 one bits: the 74(2/0) maximum, Table 7-5"
    );
    assert_eq!(
        clocks(&[0xC1C1], |c| c.set(regs::dreg(1), 0x5555)),
        74,
        "MULS D1,D0 with $5555, the worst case, Table 7-5"
    );
}

/// Table 7-5 gives DIVU 144(2/0) and DIVS 162(2/0) as maximum base
/// values, the 68000's 140 and 158 (Table 8-4) plus one byte cycle: the
/// 68008's divide is the 68000's microcode, so each total is the 68000's
/// plus the second byte cycle of the prefetch.
#[test]
fn divu_and_divs_are_the_68000s_plus_a_byte_cycle_per_table_7_5() {
    let divu = |c: &mut Cpu| {
        c.set(regs::dreg(0), 100);
        c.set(regs::dreg(1), 7)
    };
    let d8 = clocks(&[0x80C1], divu);
    assert_eq!(d8, clocks_on(Variant::M68000, &[0x80C1], divu) + 4);
    assert!(d8 <= 144, "DIVU {d8}");
    let divs = |c: &mut Cpu| {
        c.set(regs::dreg(0), 0xFFFF_FF00);
        c.set(regs::dreg(1), 3)
    };
    let s8 = clocks(&[0x81C1], divs);
    assert_eq!(s8, clocks_on(Variant::M68000, &[0x81C1], divs) + 4);
    assert!(s8 <= 162, "DIVS {s8}");
}

#[test]
fn branches_follow_table_7_10() {
    assert_eq!(clocks(&[0x6002], |_| {}), 18, "BRA.B 18(4/0), Table 7-10");
    assert_eq!(
        clocks(&[0x6702], |_| {}),
        12,
        "BEQ.B not taken 12(2/0), Table 7-10"
    );
    assert_eq!(
        clocks(&[0x6700, 0x0010], |_| {}),
        20,
        "BEQ.W not taken 20(4/0), Table 7-10"
    );
    assert_eq!(
        clocks(&[0x6600, 0x0010], |_| {}),
        18,
        "BNE.W taken 18(4/0), Table 7-10"
    );
    assert_eq!(
        clocks(&[0x51C8, 0x0010], |c| c.set(regs::dreg(0), 5)),
        18,
        "DBF D0 counting: cc false, taken 18(4/0), Table 7-10"
    );
    assert_eq!(
        clocks(&[0x57C8, 0x0010], |c| regs::set_sr(&mut c.s.regs, 0x2704)),
        20,
        "DBEQ D0 with cc true 20(4/0), Table 7-10"
    );
    assert_eq!(
        clocks(&[0x51C8, 0x0010], |c| c.set(regs::dreg(0), 0)),
        26,
        "DBF D0 with the count expired 26(6/0), Table 7-10"
    );
    assert_eq!(
        clocks(&[0x6100, 0x0010], |_| {}),
        34,
        "BSR.W 34(4/4), Table 7-10"
    );
}

#[test]
fn jumps_lea_and_movem_follow_table_7_11() {
    assert_eq!(
        clocks(&[0x4ED0], a0(0x800)),
        16,
        "JMP (A0) 16(4/0), Table 7-11"
    );
    assert_eq!(
        clocks(&[0x4E90], a0(0x800)),
        32,
        "JSR (A0) 32(4/4), Table 7-11"
    );
    assert_eq!(
        clocks(&[0x4EB9, 0x0000, 0x0800], |_| {}),
        40,
        "JSR (xxx).L 40(6/4), Table 7-11"
    );
    assert_eq!(
        clocks(&[0x43D0], a0(0x800)),
        8,
        "LEA (A0),A1 8(2/0), Table 7-11"
    );
    assert_eq!(
        clocks(&[0x43E8, 0x0010], a0(0x800)),
        16,
        "LEA d16(A0),A1 16(4/0), Table 7-11"
    );
    assert_eq!(
        clocks(&[0x4CD0, 0x0003], a0(0x1000)),
        24 + 16 * 2,
        "MOVEM.L (A0),D0-D1 24+16n(6+4n/0), Table 7-11"
    );
    assert_eq!(
        clocks(&[0x4C90, 0x0003], a0(0x1000)),
        24 + 8 * 2,
        "MOVEM.W (A0),D0-D1 24+8n(6+2n/0), Table 7-11"
    );
    assert_eq!(
        clocks(&[0x48D0, 0x0003], a0(0x1000)),
        16 + 16 * 2,
        "MOVEM.L D0-D1,(A0) 16+16n(4/4n), Table 7-11"
    );
}

#[test]
fn returns_and_status_writes_follow_table_7_13() {
    assert_eq!(
        clocks(&[0x4E75], |c| {
            c.set(regs::ISP, 0x7FFC);
            c.load(0x7FFC, &[0, 0x800])
        }),
        32,
        "RTS 32(8/0), Table 7-13"
    );
    assert_eq!(
        clocks(&[0x4E73], |c| {
            c.set(regs::ISP, 0x7FFA);
            c.load(0x7FFA, &[0x2700, 0, 0x800])
        }),
        40,
        "RTE 40(10/0), Table 7-13"
    );
    assert_eq!(
        clocks(&[0x027C, 0x2700], |_| {}),
        32,
        "ANDI to SR 32(6/0), Table 7-13"
    );
    assert_eq!(
        clocks(&[0x46C0], |c| c.set(regs::dreg(0), 0x2700)),
        18,
        "MOVE to SR 18(4/0), Table 7-13"
    );
    assert_eq!(
        clocks(&[0x4E56, 0xFFF0], |_| {}),
        32,
        "LINK 32(4/4), Table 7-13"
    );
    assert_eq!(
        clocks(&[0x4E5E], |c| c.set(regs::areg(6), 0x7000)),
        24,
        "UNLK 24(6/0), Table 7-13"
    );
    assert_eq!(clocks(&[0x4E70], |_| {}), 136, "RESET 136(2/0), Table 7-13");
}

#[test]
fn exceptions_follow_table_7_15() {
    assert_eq!(
        clocks(&[0x4E40], |c| c.load(0x80, &[0, 0x800])),
        62,
        "TRAP 62(8/6), Tables 7-10 and 7-15"
    );
    assert_eq!(
        clocks(&[0x4AFC], |c| c.load(0x10, &[0, 0x800])),
        62,
        "illegal instruction 62(8/6), Table 7-15"
    );
    assert_eq!(
        clocks(&[0x46C0], |c| {
            regs::set_sr(&mut c.s.regs, 0x0000);
            c.set(regs::USP, 0x7000);
            c.load(0x20, &[0, 0x800])
        }),
        62,
        "privilege violation 62(8/6), Table 7-15"
    );
}

/// Table 7-15's address error is 94(8/14), the 68000's 50(4/7) of Table
/// 8-14 with every read and write two byte cycles; the frame and the
/// stacked words are the 68000's. The stacked status register carries
/// the flags the MOVE set before its write faulted, as on the 68000; D0
/// is 0, so Z is set.
#[test]
fn an_address_error_stacks_the_68000s_frame_in_94_clocks() {
    let odd = |c: &mut Cpu| {
        c.set(regs::areg(0), 0x1001);
        c.load(0x0C, &[0, 0x800])
    };
    let mut c = Cpu::new();
    c.load(0x400, &[0x3080]);
    odd(&mut c);
    assert_eq!(c.step(0x400), 0x800);
    assert_eq!(c.reg(regs::ISP), 0x8000 - 14);
    assert_eq!(c.mem(0x8000 - 6, 2), [0x27, 0x04]);
    assert_eq!(c.bus.now, 94);
    assert_eq!(clocks_on(Variant::M68000, &[0x3080], odd), 50);
}

/// Table 7-15's interrupt is 72(9/6) against the 68000's 44(5/3) (Table
/// 8-14), both with a 4-clock acknowledge: 28 clocks more, the three
/// frame writes and the four vector and refill reads one byte cycle
/// longer each. The acknowledge is the autovectored one of `m68000.sail`.
#[test]
fn an_interrupt_entry_is_28_clocks_longer_than_the_68000s() {
    let setup = |c: &mut Cpu| {
        c.load(0x70, &[0x0000, 0x0800]);
        regs::set_sr(&mut c.s.regs, 0x2000);
        c.set(regs::RET, 0x0001_2344);
        c.set(regs::LEVEL, 4);
    };
    let mut c = Cpu::new();
    setup(&mut c);
    assert_eq!(c.step(V.autovector(4)), 0x800);
    assert_eq!(regs::sr(&c.s.regs), 0x2400);
    assert_eq!(c.reg(regs::ISP), 0x8000 - 6);
    assert_eq!(c.mem(0x8000 - 6, 6), [0x20, 0x00, 0x00, 0x01, 0x23, 0x44]);
    let mut c0 = Cpu::of(Variant::M68000);
    setup(&mut c0);
    c0.step(Variant::M68000.autovector(4));
    assert_eq!(c.bus.now, c0.bus.now + 28);
}

/// The word read is two byte cycles at clocks 0 and 4.
#[test]
fn a_data_access_at_0x1ffffe_reaches_0x0ffffe() {
    let mut c = Cpu::new();
    c.load(0x400, &[0x3010]);
    c.set(regs::areg(0), 0x1F_FFFE);
    c.load(0x0F_FFFE, &[0xBEEF]);
    assert_eq!(c.step(0x400), 0x402);
    assert_eq!(c.reg(regs::dreg(0)) & 0xFFFF, 0xBEEF);
    assert_eq!(
        c.bus.log,
        vec![(0, false, 0x0F_FFFE, 1), (4, false, 0x0F_FFFF, 1)]
    );
}

/// A long at 0x0ffffe takes its last two byte cycles from 0 and 1.
#[test]
fn a_long_at_0x0ffffe_wraps_its_byte_cycles_to_0() {
    let mut c = Cpu::new();
    c.load(0x400, &[0x2010]);
    c.set(regs::areg(0), 0x0F_FFFE);
    let mut r = c.ram.clone();
    r.write(0x0F_FFFE, &[0x12, 0x34]).unwrap();
    r.write(0, &[0x56, 0x78]).unwrap();
    c.step(0x400);
    assert_eq!(c.reg(regs::dreg(0)), 0x1234_5678);
    let addrs: Vec<u32> = c.bus.log.iter().map(|x| x.2).collect();
    assert_eq!(addrs, vec![0x0F_FFFE, 0x0F_FFFF, 0, 1]);
}

#[test]
fn code_runs_across_the_wrap_in_24_clocks_per_table_7_4() {
    let mut c = Cpu::new();
    c.load(0x0F_FFFC, &[0x203C, 0x1234]);
    c.load(0, &[0x5678, 0x4E71]);
    assert_eq!(c.step(0x0F_FFFC), 0x2);
    assert_eq!(c.reg(regs::dreg(0)), 0x1234_5678);
    assert_eq!(c.bus.now, 24);
    assert_eq!(c.step(0x2), 0x4);
}

#[test]
fn a_jump_target_is_cut_to_20_bits() {
    let mut c = Cpu::new();
    c.load(0x400, &[0x4EF9, 0x0012, 0x0800]);
    assert_eq!(c.step(0x400), 0x2_0800);
}

#[test]
fn tas_reaches_memory_through_20_address_lines() {
    let mut c = Cpu::new();
    c.load(0x400, &[0x4AD0]);
    c.set(regs::areg(0), 0x10_2000);
    c.ram.0.borrow_mut().insert(0x2000, 0x01);
    c.step(0x400);
    assert_eq!(c.mem(0x2000, 1), [0x81]);
}

/// The names match the runtime's `RL_M68K_VARIANTS` row of the MC68008:
/// the 68000's entry base and shifts over a 20-bit instruction address.
#[test]
fn block_names_are_the_68000s_on_20_bits() {
    let m = Variant::M68000;
    assert_eq!(V.addr_mask(), 0xF_FFFF);
    assert_eq!(V.shift(), 24);
    assert_eq!(V.entry(28), m.entry(28));
    assert_eq!(V.halt(), relift_cpu_m68k::lift::HALT);
    assert_eq!(V.site_addr(0x1F_FFFE, 1), m.site_addr(0x0F_FFFE, 1));
    assert_eq!(V.site_addr(0xF_FFFE, 0), 0x20F_FFFE);
    assert_eq!(V.xsite_addr(0x300_0400, 0), m.xsite_addr(0x300_0400, 0));
    assert_eq!(V.overlay(), Some("cpus/m68k/sail/m68008.sail"));
    assert!(V.generated());
}

/// The QL's I/O page: byte-wide devices at 0x18000-0x1BFFF, memory
/// elsewhere.
fn ql_map() -> IoMap {
    IoMap {
        ranges: vec![IoRange {
            first: 0x1_8000,
            last: 0x1_BFFF,
            read: AddrClass::Device,
            write: AddrClass::Device,
        }],
        default: AddrClass::Memory,
    }
}

/// Runs `words` at 0x400 with A0 = `a`, the device's bytes at `a` set to
/// `data`, over the QL map; gives the machine.
fn on_device(words: &[u16], a: u32, data: &[u8]) -> Cpu {
    let mut c = Cpu::new();
    c.bus.map = ql_map();
    c.load(0x400, words);
    c.set(regs::areg(0), a);
    c.ram.clone().write(u64::from(a), data).unwrap();
    c.step(0x400);
    c
}

/// A word read from a device is two byte cycles, the even address first
/// [UM 4.1.1: "two or four read cycles to access a word or long word",
/// A0 selecting the byte; Figure 2-7: byte 0 is the high-order byte],
/// 4 clocks apart: MOVE.W (A0),D0 is 16(4/0) [UM 7-3].
#[test]
fn a_word_read_from_a_device_is_two_byte_cycles() {
    let c = on_device(&[0x3010], 0x1_8020, &[0x12, 0x34]);
    assert_eq!(c.reg(regs::dreg(0)) & 0xFFFF, 0x1234);
    assert_eq!(
        c.bus.log,
        vec![(0, false, 0x1_8020, 1), (4, false, 0x1_8021, 1)]
    );
    assert_eq!(c.bus.now, 16);
}

/// A long read from a device is four byte cycles upward from its address,
/// the high byte first: MOVE.L (A0),D0 is 24(6/0) [UM 7-4].
#[test]
fn a_long_read_from_a_device_is_four_byte_cycles() {
    let c = on_device(&[0x2010], 0x1_8020, &[0x12, 0x34, 0x56, 0x78]);
    assert_eq!(c.reg(regs::dreg(0)), 0x1234_5678);
    assert_eq!(
        c.bus.log,
        vec![
            (0, false, 0x1_8020, 1),
            (4, false, 0x1_8021, 1),
            (8, false, 0x1_8022, 1),
            (12, false, 0x1_8023, 1),
        ]
    );
    assert_eq!(c.bus.now, 24);
}

/// A word write to a device is two byte cycles [UM 4.1.2: "two write
/// cycles for a word write operation"], high byte at the even address
/// first: MOVE.W D0,(A0) is 16(2/2) [UM 7-3].
#[test]
fn a_word_write_to_a_device_is_two_byte_cycles() {
    let mut c = Cpu::new();
    c.bus.map = ql_map();
    c.load(0x400, &[0x3080]);
    c.set(regs::areg(0), 0x1_8020);
    c.set(regs::dreg(0), 0xABCD);
    c.step(0x400);
    assert_eq!(c.mem(0x1_8020, 2), [0xAB, 0xCD]);
    let w: Vec<(u64, u32)> = c.bus.log.iter().map(|x| (x.0, x.2)).collect();
    assert!(c.bus.log.iter().all(|x| x.1 && x.3 == 1), "{:?}", c.bus.log);
    assert_eq!(w, vec![(0, 0x1_8020), (4, 0x1_8021)]);
    assert_eq!(c.bus.now, 16);
}

/// A long write to a device is four byte cycles upward, the high byte
/// first: MOVE.L D0,(A0) is 24(2/4) [UM 7-4].
#[test]
fn a_long_write_to_a_device_is_four_byte_cycles() {
    let mut c = Cpu::new();
    c.bus.map = ql_map();
    c.load(0x400, &[0x2080]);
    c.set(regs::areg(0), 0x1_8020);
    c.set(regs::dreg(0), 0x1234_5678);
    c.step(0x400);
    assert_eq!(c.mem(0x1_8020, 4), [0x12, 0x34, 0x56, 0x78]);
    let w: Vec<(u64, u32)> = c.bus.log.iter().map(|x| (x.0, x.2)).collect();
    assert!(c.bus.log.iter().all(|x| x.1 && x.3 == 1), "{:?}", c.bus.log);
    assert_eq!(
        w,
        vec![(0, 0x1_8020), (4, 0x1_8021), (8, 0x1_8022), (12, 0x1_8023)]
    );
    assert_eq!(c.bus.now, 24);
}

/// A read-modify-write of a word on a device, ADDQ.W #1,(A0) 16(2/2)+
/// [UM 7-6] plus 8(2/0) for (An) [UM 7-1]: its two byte reads, then its
/// two byte writes, each in address order 4 clocks apart.
#[test]
fn addq_to_a_device_word_reads_then_writes_its_bytes_in_order() {
    let c = on_device(&[0x5250], 0x1_8020, &[0x12, 0xFF]);
    assert_eq!(c.mem(0x1_8020, 2), [0x13, 0x00]);
    assert_eq!(
        c.bus.log,
        vec![
            (0, false, 0x1_8020, 1),
            (4, false, 0x1_8021, 1),
            (8, true, 0x1_8020, 1),
            (12, true, 0x1_8021, 1),
        ]
    );
    assert_eq!(c.bus.now, 24);
}

/// TAS on a device is its one locked read-modify-write byte cycle [UM
/// 4.1.3: all read-modify-write cycles are byte operations], the
/// intrinsic, in the derived 18 clocks of the overlay.
#[test]
fn tas_on_a_device_is_one_byte_access() {
    let mut c = Cpu::new();
    c.bus.map = ql_map();
    c.load(0x400, &[0x4AD0]);
    c.set(regs::areg(0), 0x1_8020);
    c.step(0x400);
    assert!(c.bus.log.is_empty(), "{:?}", c.bus.log);
    assert_eq!(c.mem(0x1_8020, 1), [0x80]);
    assert_eq!(c.bus.now, 18);
}

/// An access at a constant address that the map gives as memory stays one
/// whole load, and so does every access on a map with no device.
#[test]
fn a_memory_access_stays_whole() {
    let mut c = Cpu::new();
    c.bus.map = ql_map();
    c.load(0x400, &[0x2038, 0x2000]);
    c.ram.clone().write(0x2000, &[1, 2, 3, 4]).unwrap();
    c.step(0x400);
    assert_eq!(c.reg(regs::dreg(0)), 0x0102_0304);
    assert!(c.bus.log.is_empty());
    let b = &c.blocks[&0x400].block;
    let w32 = |i: &relift_ir::Inst| i.width == Some(Width::W32);
    assert!(
        b.insts
            .iter()
            .any(|i| matches!(i.op, Op::Load { .. }) && w32(i))
    );
    assert!(!b.insts.iter().any(|i| matches!(i.op, Op::IoLoad { .. })));
    let mut m = Cpu::new();
    m.bus.map = IoMap::memory();
    m.load(0x400, &[0x2010]);
    m.set(regs::areg(0), 0x2000);
    m.step(0x400);
    let b = &m.blocks[&0x400].block;
    let loads: Vec<_> = b
        .insts
        .iter()
        .filter(|i| matches!(i.op, Op::IoLoad { .. } | Op::Load { .. }))
        .map(|i| i.width)
        .collect();
    assert_eq!(loads, vec![Some(Width::W32)]);
}

/// The same instructions on the 68000 keep one access per operand.
#[test]
fn the_68000_keeps_one_access_per_operand() {
    let mut c = Cpu::of(Variant::M68000);
    c.bus.map = ql_map();
    c.load(0x400, &[0x2010]);
    c.set(regs::areg(0), 0x1_8020);
    c.step(0x400);
    assert_eq!(c.bus.log, vec![(0, false, 0x1_8020, 4)]);
}
