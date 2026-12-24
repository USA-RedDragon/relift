//! The guest lifter (`lift_bytes`) on the IR interpreter: small programs of
//! our own words run block by block, an exception site's guard retaken at
//! its site block, every bus access recorded with the clock it starts at.

use std::cell::RefCell;
use std::collections::BTreeMap;
use std::rc::Rc;

use relift_cpu_m68k::lift::rt::{SITE, XSITE};
use relift_cpu_m68k::{
    Lifted, Options, RESET, STOP, TAS, Variant, autovector, lift_bytes, regs, site_addr, xsite_addr,
};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, Flow, IoMap, Op};

/// Guest memory: 16 MiB, shared with the intrinsics.
#[derive(Clone)]
struct Ram(Rc<RefCell<Vec<u8>>>);

impl GuestMemory for Ram {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let m = self.0.borrow();
        for (k, b) in buf.iter_mut().enumerate() {
            *b = m[(addr as usize + k) & 0xFF_FFFF];
        }
        Ok(())
    }
    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut m = self.0.borrow_mut();
        for (k, b) in data.iter().enumerate() {
            m[(addr as usize + k) & 0xFF_FFFF] = *b;
        }
        Ok(())
    }
}

/// The machine: every address a device, so each `IoLoad` and `IoStore`
/// is seen with the clock.
struct Bus {
    map: IoMap,
    now: u64,
    log: Vec<(u64, bool, u32, usize)>,
    calls: Vec<&'static str>,
}

impl Bus {
    fn new() -> Bus {
        Bus {
            map: IoMap {
                ranges: Vec::new(),
                default: AddrClass::Device,
            },
            now: 0,
            log: Vec::new(),
            calls: Vec::new(),
        }
    }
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

struct Calls(Vec<&'static str>, Ram);

impl Intrinsics for Calls {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        self.0.push(name);
        if name == TAS {
            let a = args[0] as usize & 0xFF_FFFF;
            let mut m = self.1.0.borrow_mut();
            let v = m[a];
            m[a] = v | 0x80;
            return Ok(u128::from(v));
        }
        Ok(0)
    }
}

struct Cpu {
    s: State,
    ram: Ram,
    bus: Bus,
    opts: Options,
    blocks: BTreeMap<u64, Lifted>,
}

impl Cpu {
    fn new() -> Cpu {
        let mut s = State::new(regs::file().len());
        regs::set_sr(&mut s.regs, 0x2700);
        s.regs[usize::from(regs::ISP.0)] = 0x8000;
        Cpu {
            s,
            ram: Ram(Rc::new(RefCell::new(vec![0; 1 << 24]))),
            bus: Bus::new(),
            opts: Options::new(IoMap::memory()),
            blocks: BTreeMap::new(),
        }
    }

    fn load(&mut self, at: u32, words: &[u16]) {
        let mut m = self.ram.0.borrow_mut();
        for (i, w) in words.iter().enumerate() {
            let a = at as usize + 2 * i;
            m[a..a + 2].copy_from_slice(&w.to_be_bytes());
        }
    }

    fn mem(&self, a: usize, n: usize) -> Vec<u8> {
        self.ram.0.borrow()[a..a + n].to_vec()
    }

    fn reg(&self, r: relift_ir::Reg) -> u32 {
        self.s.regs[usize::from(r.0)] as u32
    }

    fn set(&mut self, r: relift_ir::Reg, v: u32) {
        self.s.regs[usize::from(r.0)] = u128::from(v);
    }

    fn lift(&mut self, at: u64) -> &Lifted {
        let a = (at & 0xFF_FFFF) as usize;
        let bytes = self.mem(a, 10);
        let mut opts = self.opts.clone();
        opts.map = self.bus.map.clone();
        self.blocks
            .entry(at)
            .or_insert_with(|| lift_bytes(&bytes, at, &opts).expect("lifts"))
    }

    /// Runs the block at `at` and the blocks its sites retake; gives the
    /// next PC.
    fn step(&mut self, mut at: u64) -> u64 {
        loop {
            let block = self.lift(at).block.clone();
            let mut calls = Calls(Vec::new(), self.ram.clone());
            let mut ram = self.ram.clone();
            let o = interp::run_with(&block, &mut self.s, &mut ram, &mut calls, &mut self.bus)
                .expect("runs");
            self.bus.calls.extend(calls.0);
            match o.flow {
                Flow::Trap(c) if (XSITE..XSITE + 0x100).contains(&c) => {
                    at = xsite_addr(at, c - XSITE)
                }
                Flow::Trap(c) if (SITE..XSITE).contains(&c) => at = site_addr(at, c - SITE),
                _ => return o.next,
            }
        }
    }

    fn run(&mut self, mut pc: u64, n: usize) -> u64 {
        for _ in 0..n {
            pc = self.step(pc);
        }
        pc
    }
}

#[test]
fn a_straight_line_block_runs_with_each_access_at_its_clock() {
    let mut c = Cpu::new();
    c.load(
        0x400,
        &[0x7005, 0x2200, 0xD240, 0x31C1, 0x1000, 0x3438, 0x1000],
    );
    let pc = c.run(0x400, 5);
    assert_eq!(pc, 0x40E);
    assert_eq!(c.reg(regs::dreg(0)), 5);
    assert_eq!(c.reg(regs::dreg(1)), 10);
    assert_eq!(c.reg(regs::dreg(2)), 10);
    assert_eq!(c.mem(0x1000, 2), [0, 10]);
    assert_eq!(c.bus.now, 4 + 4 + 4 + 12 + 12);
    assert_eq!(
        c.bus.log,
        vec![(16, true, 0x1000, 2), (28, false, 0x1000, 2)]
    );
    let b = &c.blocks[&0x406].block;
    assert!(b.insts.iter().any(|i| matches!(i.op, Op::IoStore { .. })));
    assert!(b.insts.iter().all(|i| !matches!(i.op, Op::Store { .. })));
}

#[test]
fn an_address_error_is_retaken_at_its_site() {
    let mut c = Cpu::new();
    c.load(0x0C, &[0x0000, 0x0600]);
    c.load(0x400, &[0x3080]);
    c.set(regs::areg(0), 0x1001);
    c.set(regs::dreg(0), 0x1234);
    let pc = c.step(0x400);
    assert_eq!(pc, 0x600);
    assert_eq!(c.reg(regs::ISP), 0x8000 - 14);
    assert_eq!(regs::sr(&c.s.regs) & 0x2000, 0x2000);
    assert!(c.bus.log.iter().all(|(_, w, a, _)| !*w || *a != 0x1001));
    assert_eq!(c.mem(0x8000 - 6, 2), [0x27, 0x00]);
    assert!(c.blocks.keys().any(|k| *k >> 24 >= 2));
}

#[test]
fn an_autovector_entry_stacks_and_reads_the_vector_through_the_bus() {
    let mut c = Cpu::new();
    c.load(0x70, &[0x0000, 0x0800]);
    regs::set_sr(&mut c.s.regs, 0x2000);
    c.set(regs::RET, 0x1234);
    c.set(regs::LEVEL, 4);
    let pc = c.step(autovector(4));
    assert_eq!(pc, 0x800);
    assert_eq!(regs::sr(&c.s.regs), 0x2400);
    assert_eq!(c.reg(regs::ISP), 0x8000 - 6);
    assert_eq!(c.mem(0x8000 - 6, 6), [0x20, 0x00, 0, 0, 0x12, 0x34]);
    let reads: Vec<u32> = c.bus.log.iter().filter(|x| !x.1).map(|x| x.2).collect();
    assert_eq!(reads, vec![0x70]);
    assert_eq!(c.bus.now, 6 + 4 + 18 + 4 + 4 + 8 + 10);
}

#[test]
fn stop_reset_and_tas_call_their_intrinsics() {
    let mut c = Cpu::new();
    c.load(0x400, &[0x4E72, 0x2300, 0x4E70, 0x4AD0]);
    c.set(regs::areg(0), 0x2000);
    c.ram.0.borrow_mut()[0x2000] = 0x01;
    let pc = c.run(0x400, 3);
    assert_eq!(pc, 0x408);
    assert_eq!(c.bus.calls, vec![STOP, RESET, TAS]);
    assert_eq!(c.mem(0x2000, 1), [0x81]);
    assert_eq!(regs::sr(&c.s.regs), 0x2300);
    assert_eq!(c.bus.now, 4 + 4 + 132 + 14);
}

#[test]
fn other_variants_are_refused_with_their_overlay() {
    let mut o = Options::new(IoMap::memory());
    o.variant = Variant::M68EC000;
    let e = lift_bytes(&[0x4E, 0x71], 0x400, &o).err().expect("refused");
    assert!(e.to_string().contains("m68ec000.sail"), "{e}");
}
