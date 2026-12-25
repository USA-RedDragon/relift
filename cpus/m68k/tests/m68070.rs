//! The SCC68070 variant on the IR interpreter: what differs from the
//! 68000, from the Philips PCB68070 datasheet (November 1985): the 32-bit
//! address, the short frame with its format word, RTE's format check and
//! the clocks of its tables.

use std::cell::RefCell;
use std::collections::BTreeMap;
use std::rc::Rc;

use relift_cpu_m68k::lift::rt::{SITE, XSITE};
use relift_cpu_m68k::{Lifted, Options, TAS, Variant, lift_bytes, regs};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, Flow, IoMap};

const V: Variant = Variant::M68070;

/// Sparse guest memory over the whole 32-bit space.
#[derive(Clone, Default)]
struct Ram(Rc<RefCell<BTreeMap<u32, u8>>>);

impl GuestMemory for Ram {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let m = self.0.borrow();
        for (k, b) in buf.iter_mut().enumerate() {
            *b = *m.get(&((addr as u32).wrapping_add(k as u32))).unwrap_or(&0);
        }
        Ok(())
    }
    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut m = self.0.borrow_mut();
        for (k, b) in data.iter().enumerate() {
            m.insert((addr as u32).wrapping_add(k as u32), *b);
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
    s: State,
    ram: Ram,
    bus: Bus,
    blocks: BTreeMap<u64, Lifted>,
}

impl Cpu {
    fn new() -> Cpu {
        let mut s = State::new(regs::file().len());
        regs::set_sr(&mut s.regs, 0x2700);
        s.regs[usize::from(regs::ISP.0)] = 0x8000;
        Cpu {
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
        opts.variant = V;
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
                    at = V.xsite_addr(at, c - XSITE)
                }
                Flow::Trap(c) if (SITE..XSITE).contains(&c) => at = V.site_addr(at, c - SITE),
                _ => return o.next,
            }
        }
    }
}

#[test]
fn addresses_are_not_cut_to_24_bits() {
    let mut c = Cpu::new();
    c.load(0x0040_0000, &[0x2010, 0x4E71]);
    c.set(regs::areg(0), 0x8000_2020);
    c.load(0x8000_2020, &[0x1234, 0x5678]);
    let pc = c.step(0x0040_0000);
    assert_eq!(pc, 0x0040_0002);
    assert_eq!(c.reg(regs::dreg(0)), 0x1234_5678);
    assert_eq!(c.bus.log, vec![(0, false, 0x8000_2020, 4)]);
}

#[test]
fn code_runs_above_16_mib() {
    let mut c = Cpu::new();
    c.load(0x0100_0400, &[0x4EF9, 0x1200, 0x0000]);
    c.load(0x1200_0000, &[0x7007]);
    let pc = c.step(0x0100_0400);
    assert_eq!(pc, 0x1200_0000);
    let pc = c.step(pc);
    assert_eq!(pc, 0x1200_0002);
    assert_eq!(c.reg(regs::dreg(0)), 7);
}

#[test]
fn a_trap_stacks_the_short_frame_with_its_format_word() {
    let mut c = Cpu::new();
    c.load(0x80, &[0x0000, 0x0600]);
    c.load(0x400, &[0x4E40]);
    let pc = c.step(0x400);
    assert_eq!(pc, 0x600);
    assert_eq!(c.reg(regs::ISP), 0x8000 - 8);
    assert_eq!(
        c.mem(0x8000 - 8, 8),
        [0x27, 0x00, 0x00, 0x00, 0x04, 0x02, 0x00, 0x80]
    );
}

/// The stacked status register carries the flags the MOVE set before its
/// write faulted, as on the 68000 (SingleStepTests 680x0 `MOVE.w` cases
/// with an odd destination stack N and Z from the moved word); D0 is 0,
/// so Z is set.
#[test]
fn an_address_error_stacks_the_long_format() {
    let mut c = Cpu::new();
    c.load(0x0C, &[0x0000, 0x0600]);
    c.load(0x400, &[0x3080]);
    c.set(regs::areg(0), 0x1001);
    let pc = c.step(0x400);
    assert_eq!(pc, 0x600);
    assert_eq!(c.reg(regs::ISP), 0x8000 - 34);
    let f = c.mem(0x8000 - 34, 34);
    assert_eq!(&f[0..2], [0x27, 0x04]);
    assert_eq!(&f[6..8], [0xF0, 0x0C]);
    assert_eq!(&f[20..24], [0x00, 0x00, 0x10, 0x01]);
    assert_eq!(&f[28..30], [0x30, 0x80]);
}

#[test]
fn rte_pops_a_short_frame() {
    let mut c = Cpu::new();
    c.set(regs::ISP, 0x7FF8);
    c.load(0x7FF8, &[0x2015, 0x0000, 0x0900, 0x0080]);
    c.load(0x400, &[0x4E73]);
    let pc = c.step(0x400);
    assert_eq!(pc, 0x900);
    assert_eq!(regs::sr(&c.s.regs), 0x2015);
    assert_eq!(c.reg(regs::ISP), 0x8000);
}

#[test]
fn rte_pops_a_long_frame_whole() {
    let mut c = Cpu::new();
    c.set(regs::ISP, 0x8000 - 34);
    c.load(0x8000 - 34, &[0x2000, 0x0000, 0x0A00, 0xF008]);
    c.load(0x400, &[0x4E73]);
    let pc = c.step(0x400);
    assert_eq!(pc, 0xA00);
    assert_eq!(c.reg(regs::ISP), 0x8000);
}

#[test]
fn rte_of_another_format_is_a_format_error() {
    let mut c = Cpu::new();
    c.load(0x38, &[0x0000, 0x0700]);
    c.set(regs::ISP, 0x7FF8);
    c.load(0x7FF8, &[0x2000, 0x0000, 0x0900, 0x8000]);
    c.load(0x400, &[0x4E73]);
    let pc = c.step(0x400);
    assert_eq!(pc, 0x700);
    assert_eq!(c.reg(regs::ISP), 0x7FF8 - 8);
    assert_eq!(&c.mem(0x7FF8 - 2, 2), &[0x00, 0x38]);
    assert_eq!(c.mem(0x7FF8, 8), [0x20, 0x00, 0, 0, 0x09, 0x00, 0x80, 0x00]);
}

#[test]
fn move_from_sr_runs_in_user_mode() {
    let mut c = Cpu::new();
    regs::set_sr(&mut c.s.regs, 0x0004);
    c.load(0x400, &[0x40C1]);
    let pc = c.step(0x400);
    assert_eq!(pc, 0x402);
    assert_eq!(c.reg(regs::dreg(1)) & 0xFFFF, 0x0004);
}

#[test]
fn the_vector_table_is_at_zero() {
    let mut c = Cpu::new();
    c.load(0x10, &[0x0000, 0x0800]);
    c.load(0x400, &[0x4AFC]);
    assert_eq!(c.step(0x400), 0x800);
}

/// The clocks of one instruction at 0x400 from a fresh state.
fn clocks(words: &[u16], setup: impl FnOnce(&mut Cpu)) -> u64 {
    let mut c = Cpu::new();
    c.load(0x400, words);
    setup(&mut c);
    c.step(0x400);
    c.bus.now
}

#[test]
fn instruction_clocks_follow_the_datasheet_tables() {
    assert_eq!(clocks(&[0x4E71], |_| {}), 7, "NOP, Table 18");
    assert_eq!(clocks(&[0x2200], |_| {}), 7, "MOVE.L D0,D1, Table 9");
    assert_eq!(
        clocks(&[0x2010], |c| c.set(regs::areg(0), 0x1000)),
        15,
        "MOVE.L (A0),D0, Table 9"
    );
    assert_eq!(
        clocks(&[0x3080], |c| c.set(regs::areg(0), 0x1000)),
        11,
        "MOVE.W D0,(A0), Table 8"
    );
    assert_eq!(clocks(&[0xD081], |_| {}), 7, "ADD.L D1,D0, Table 10");
    assert_eq!(
        clocks(&[0x0680, 0x0001, 0x0000], |_| {}),
        18,
        "ADDI.L #,D0, Table 11"
    );
    assert_eq!(clocks(&[0xC0C1], |_| {}), 76, "MULU D1,D0, Table 10");
    assert_eq!(
        clocks(&[0x80C1], |c| {
            c.set(regs::dreg(0), 100);
            c.set(regs::dreg(1), 7)
        }),
        130,
        "DIVU D1,D0, Table 10"
    );
    assert_eq!(clocks(&[0xE388], |_| {}), 16, "LSL.L #1,D0, Table 13");
    assert_eq!(
        clocks(&[0xE3A8], |c| c.set(regs::dreg(1), 5)),
        13 + 3 * 5,
        "LSL.L D1,D0, Table 13"
    );
    assert_eq!(clocks(&[0x4840], |_| {}), 7, "SWAP, Table 18");
    assert_eq!(clocks(&[0xC340], |_| {}), 13, "EXG, Table 18");
    assert_eq!(clocks(&[0x6002], |_| {}), 13, "BRA.B, Table 15");
    assert_eq!(
        clocks(&[0x6700, 0x0010], |_| {}),
        14,
        "BEQ.W not taken, Table 15"
    );
    assert_eq!(
        clocks(&[0x4ED0], |c| c.set(regs::areg(0), 0x800)),
        7,
        "JMP (A0), Table 16"
    );
    assert_eq!(
        clocks(&[0x4E90], |c| c.set(regs::areg(0), 0x800)),
        18,
        "JSR (A0), Table 16"
    );
    assert_eq!(
        clocks(&[0x4E75], |c| {
            c.set(regs::ISP, 0x7FFC);
            c.load(0x7FFC, &[0, 0x800])
        }),
        15,
        "RTS, Table 18"
    );
    assert_eq!(
        clocks(&[0x4E73], |c| {
            c.set(regs::ISP, 0x7FF8);
            c.load(0x7FF8, &[0x2700, 0, 0x800, 0x0000])
        }),
        39,
        "RTE short format, Table 18"
    );
    assert_eq!(
        clocks(&[0x4E40], |c| c.load(0x80, &[0, 0x800])),
        55,
        "TRAP as Table 19's 55"
    );
    assert_eq!(
        clocks(&[0x4AFC], |c| c.load(0x10, &[0, 0x800])),
        55,
        "ILLEGAL, Table 19"
    );
    assert_eq!(
        clocks(&[0x3080], |c| {
            c.set(regs::areg(0), 0x1001);
            c.load(0x0C, &[0, 0x800])
        }),
        158,
        "address error, Table 19"
    );
}

#[test]
fn an_interrupt_entry_takes_65_clocks_and_stacks_the_short_frame() {
    let mut c = Cpu::new();
    c.load(0x70, &[0x0000, 0x0800]);
    regs::set_sr(&mut c.s.regs, 0x2000);
    c.set(regs::RET, 0x0123_4568);
    c.set(regs::LEVEL, 4);
    let pc = c.step(V.autovector(4));
    assert_eq!(pc, 0x800);
    assert_eq!(regs::sr(&c.s.regs), 0x2400);
    assert_eq!(c.reg(regs::ISP), 0x8000 - 8);
    assert_eq!(
        c.mem(0x8000 - 8, 8),
        [0x20, 0x00, 0x01, 0x23, 0x45, 0x68, 0x00, 0x70]
    );
    assert_eq!(c.bus.now, 65);
}
