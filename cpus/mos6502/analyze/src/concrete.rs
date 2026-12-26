//! The build-time concrete run: the machine from RESET on the IR
//! interpreter, with its devices, interrupts and a script of inputs, for a
//! bounded number of instructions. It is never part of a program run: it
//! gives discovery the code that exists only once loaders, decompressors,
//! copy loops and the system's own boot have run (each RAM code version with
//! the RAM it ran in), the computed transfers taken and the RAM vectors set.
//!
//! Interrupts are polled at every instruction boundary
//! ([`ConcreteMachine::interrupt`]); IRQ is taken only while I is clear, so a
//! program that parks in `JMP *` and does its work in NMI runs as on the
//! machine. Every bus cycle goes through [`crate::Machine::access`] with its
//! index in the instruction, whether the cycle before was a write, and on a
//! write to ROM the byte the ROM drives (bus conflicts).

use std::cell::RefCell;
use std::collections::{BTreeMap, BTreeSet, HashMap};

use relift_cpu_mos6502::{ENTRY, JAM, Options, POLL, STP, WAI, lift_bytes, matched_bytes, regs};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{Block, Flow, IoMap, Next, Op};
use relift_ramcode::{Place, Recorder, Recording};

use crate::eval::InitRam;
use crate::machine::{BusCycle, ConcreteMachine, Entry, RamView, SourceId, SourceKind};
use crate::walk::{Load, Seed};

/// How long the run goes and what it is fed.
#[derive(Clone, Debug)]
pub struct Plan<A> {
    /// Instructions from RESET.
    pub budget: u64,
    /// Inputs, each delivered once the clock passes its cycle.
    pub script: Vec<(u64, A)>,
    /// The most RAM snapshots kept (one per RAM code version first
    /// entered).
    pub snapshots: usize,
}

/// What the run did besides the seed.
#[derive(Clone, Debug, Default)]
pub struct Ran {
    /// Instructions run.
    pub steps: u64,
    /// Machine cycles run.
    pub cycles: u64,
    /// Interrupts taken: IRQ, NMI, RESET.
    pub interrupts: [u64; 3],
    /// Distinct RAM code versions entered.
    pub versions: usize,
    /// The RAM instructions run and the RAM stores made.
    pub recording: Recording,
    /// Why the run ended early, if it did.
    pub stop: Option<String>,
}

#[derive(Default)]
struct Ram {
    bytes: HashMap<SourceId, Vec<u8>>,
}

impl RamView for Ram {
    fn get(&self, src: SourceId, off: u32) -> u8 {
        self.bytes
            .get(&src)
            .and_then(|v| v.get(off as usize))
            .copied()
            .unwrap_or(0)
    }

    fn set(&mut self, src: SourceId, off: u32, v: u8) {
        let b = self.bytes.entry(src).or_default();
        if b.len() <= off as usize {
            b.resize(off as usize + 1, 0);
        }
        b[off as usize] = v;
    }
}

struct Inner<'a, M: ConcreteMachine> {
    m: &'a mut M,
    ctl: M::Ctl,
    ram: Ram,
    cycle: u64,
    last: BTreeMap<u16, u8>,
    index: u8,
    prev_write: bool,
    rec: Recording,
    poll_i: Option<bool>,
    halted: Option<&'static str>,
}

impl<M: ConcreteMachine> Inner<'_, M> {
    fn byte_of(&self, src: SourceId, off: u32) -> u8 {
        match self.m.source_kind(src) {
            SourceKind::Ram => self.ram.get(src, off),
            SourceKind::Rom => self
                .m
                .rom(src)
                .and_then(|r| r.get(off as usize))
                .copied()
                .unwrap_or(0xFF),
            _ => 0xFF,
        }
    }

    fn peek(&self, a: u16) -> u8 {
        let (src, off) = self.m.fetch_page(&self.ctl, (a >> 8) as u8).at(a);
        self.byte_of(src, off)
    }

    fn bus(&mut self, addr: u16, write: bool, data: Option<u8>, rom: Option<u8>) {
        let c = BusCycle {
            addr,
            write,
            data,
            index: self.index,
            prev_write: self.prev_write,
            rom,
        };
        self.ctl = self.m.access(&self.ctl, c).ctl;
        self.index = self.index.saturating_add(1);
        self.prev_write = write;
    }

    fn read(&mut self, a: u16) -> u8 {
        let (src, off) = self.m.read_page(&self.ctl, (a >> 8) as u8).at(a);
        let v = match self.m.source_kind(src) {
            SourceKind::Io => self.m.io_read(&mut self.ctl, a, self.cycle, &mut self.ram),
            _ => self.byte_of(src, off),
        };
        self.bus(a, false, Some(v), None);
        v
    }

    fn write(&mut self, a: u16, v: u8) {
        if let Some(p) = self.m.write_page(&self.ctl, (a >> 8) as u8) {
            let (src, off) = p.at(a);
            self.ram.set(src, off, v);
            self.last.insert(a, v);
            self.rec.stored(
                Place {
                    src: src.0,
                    ctx: 0,
                    off: u64::from(off),
                },
                v,
            );
        }
        let (src, off) = self.m.read_page(&self.ctl, (a >> 8) as u8).at(a);
        let rom = match self.m.source_kind(src) {
            SourceKind::Io => {
                self.m
                    .io_write(&mut self.ctl, a, v, self.cycle, &mut self.ram);
                None
            }
            SourceKind::Rom => self.m.rom(src).and_then(|r| r.get(off as usize)).copied(),
            _ => None,
        };
        self.bus(a, true, Some(v), rom);
    }
}

struct MemSide<'x, 'a, M: ConcreteMachine>(&'x RefCell<Inner<'a, M>>);

/// The CPU's intrinsics in the build-time run: the interrupt poll of CLI,
/// SEI and PLP keeps the I flag from before them for the sync point; WAI
/// waits at the sync point; JAM and STP end the run.
struct Intr<'x, 'a, M: ConcreteMachine>(&'x RefCell<Inner<'a, M>>);

impl<M: ConcreteMachine> Intrinsics for Intr<'_, '_, M> {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        let mut i = self.0.borrow_mut();
        match name {
            POLL => i.poll_i = Some(args.first().copied().unwrap_or(0) != 0),
            WAI => {}
            JAM | STP => i.halted = Some(name),
            _ => return Err(Error::UnknownIntrinsic(name)),
        }
        Ok(0)
    }
}

struct DevSide<'x, 'a, M: ConcreteMachine> {
    inner: &'x RefCell<Inner<'a, M>>,
    map: IoMap,
    taken: [u64; 3],
    entered: Option<u64>,
}

impl<M: ConcreteMachine> GuestMemory for MemSide<'_, '_, M> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let mut i = self.0.borrow_mut();
        for (k, b) in buf.iter_mut().enumerate() {
            *b = i.read((addr as u16).wrapping_add(k as u16));
        }
        Ok(())
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut i = self.0.borrow_mut();
        for (k, b) in data.iter().enumerate() {
            i.write((addr as u16).wrapping_add(k as u16), *b);
        }
        Ok(())
    }
}

impl<M: ConcreteMachine> Devices for DevSide<'_, '_, M> {
    fn tick(&mut self, cycles: u64) {
        self.inner.borrow_mut().cycle += cycles;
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
        mem.read(addr, buf)
    }

    fn io_write(&mut self, mem: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        mem.write(addr, data)
    }

    fn sync(
        &mut self,
        state: &mut State,
        _mem: &mut dyn GuestMemory,
        next: u64,
    ) -> Result<Option<u64>, interp::Error> {
        if next >= ENTRY {
            return Ok(None);
        }
        let mut i = self.inner.borrow_mut();
        let cycle = i.cycle;
        let ctl = i.ctl.clone();
        let masked = i.poll_i.take().unwrap_or(state.regs[regs::FI.index()] != 0);
        let kind = match i.m.interrupt(&ctl, cycle) {
            Some(Entry::Irq) if masked => None,
            Some(e) => {
                i.m.ack(e);
                Some(e as u64)
            }
            None => None,
        };
        Ok(kind.map(|k| {
            self.taken[k as usize] += 1;
            self.entered = Some(ENTRY + k);
            state.regs[regs::PC.index()] = u128::from(next as u16);
            ENTRY + k
        }))
    }
}

/// Runs `m` from RESET (its first power-on state) with the bytes `loads`
/// put in their sources, as `plan` says.
pub fn run<M: ConcreteMachine>(
    m: &mut M,
    loads: &[Load],
    opts: &Options,
    plan: &Plan<M::Action>,
) -> (Seed<M::Ctl>, Ran) {
    let mut ram = Ram::default();
    for l in loads {
        for (k, b) in l.bytes.iter().enumerate() {
            ram.set(l.src, l.off + k as u32, *b);
        }
    }
    let Some(ctl) = m.power_on().into_iter().next() else {
        return (
            Seed::default(),
            Ran {
                stop: Some("the machine has no power-on state".into()),
                ..Ran::default()
            },
        );
    };
    let map = m.io_map();
    let cell = RefCell::new(Inner {
        m,
        ctl,
        ram,
        cycle: 0,
        last: BTreeMap::new(),
        index: 0,
        prev_write: false,
        rec: Recording::default(),
        poll_i: None,
        halted: None,
    });
    let mut seed: Seed<M::Ctl> = Seed::default();
    let mut ran = Ran::default();
    let mut taken = [0u64; 3];
    let mut cache: HashMap<(u64, [u8; 3]), Option<Block>> = HashMap::new();
    let mut versions: BTreeSet<(u16, SourceId, u32, Vec<u8>)> = BTreeSet::new();
    let mut st = State::new(regs::DECLS.len());
    st.regs[regs::S.index()] = 0xFF;
    let mut pc = ENTRY + 2;
    let mut script = 0usize;
    let mut was_ram = false;
    let mut jumped = true;
    while ran.steps < plan.budget {
        {
            let mut i = cell.borrow_mut();
            while script < plan.script.len() && plan.script[script].0 <= i.cycle {
                let Inner { m, ctl, cycle, .. } = &mut *i;
                m.input(ctl, &plan.script[script].1, *cycle);
                script += 1;
            }
            i.index = 0;
            i.prev_write = false;
        }
        let (bytes, ram_loc) = if pc >= ENTRY {
            ([0; 3], None)
        } else {
            let i = cell.borrow();
            let a = (pc & 0xFFFF) as u16;
            let p = i.m.fetch_page(&i.ctl, (a >> 8) as u8);
            let b = [
                i.peek(a),
                i.peek(a.wrapping_add(1)),
                i.peek(a.wrapping_add(2)),
            ];
            let loc = (i.m.source_kind(p.src) == SourceKind::Ram).then(|| p.at(a));
            (b, loc)
        };
        let block = cache
            .entry((pc, bytes))
            .or_insert_with(|| {
                let mut b8 = [0u8; 8];
                b8[..3].copy_from_slice(&bytes);
                lift_bytes(&b8, pc, opts).ok().map(|l| l.block)
            })
            .clone();
        let Some(block) = block else {
            ran.stop = Some(format!("no instruction lifts at {pc:#06x}"));
            break;
        };
        if let (Some((src, off)), true) = (ram_loc, pc <= 0xFFFF) {
            let a = pc as u16;
            let len = usize::from(block.len.clamp(1, 3) as u16);
            let mut b8 = [0u8; 8];
            b8[..3].copy_from_slice(&bytes);
            let mask = matched_bytes(&b8, a, opts).unwrap_or_else(|_| vec![true; len]);
            let key: Vec<u8> = bytes[..len]
                .iter()
                .enumerate()
                .map(|(k, b)| {
                    if mask.get(k).copied().unwrap_or(true) {
                        *b
                    } else {
                        0
                    }
                })
                .collect();
            let place = Place {
                src: src.0,
                ctx: 0,
                off: u64::from(off),
            };
            cell.borrow_mut()
                .rec
                .executed(place, u64::from(a), &bytes[..len]);
            let new = versions.insert((a, src, off, key));
            if new && (!was_ram || jumped) && seed.snapshots.len() < plan.snapshots {
                let i = cell.borrow();
                let mut s = InitRam::new();
                for (src, v) in &i.ram.bytes {
                    for (k, b) in v.iter().enumerate() {
                        s.insert((*src, k as u32), *b);
                    }
                }
                let snap = seed.snapshots.len();
                seed.snapshots.push(s);
                let sp = (st.regs[regs::S.index()] & 0xFF) as u8;
                seed.ram_roots.insert((a, i.ctl.clone(), snap, sp));
            }
        }
        was_ram = ram_loc.is_some();
        let dynamic = matches!(block.exit.next, Next::Dynamic(_));
        let mut dev = DevSide {
            inner: &cell,
            map: map.clone(),
            taken: [0; 3],
            entered: None,
        };
        let out = interp::run_verified(
            &block,
            &mut st,
            &mut MemSide(&cell),
            &mut Intr(&cell),
            &mut dev,
        );
        for (t, d) in taken.iter_mut().zip(dev.taken) {
            *t += d;
        }
        let o = match out {
            Ok(o) => o,
            Err(e) => {
                ran.stop = Some(format!("{e} at {pc:#06x}"));
                break;
            }
        };
        jumped = o.resume.is_some()
            || dynamic
            || !matches!(block.exit.flow, Flow::Jump)
            || block.insts.iter().any(|i| matches!(i.op, Op::Intrinsic(_)));
        if dynamic && o.resume.is_none() && o.next <= 0xFFFF {
            let i = cell.borrow();
            seed.targets.insert((o.next as u16, i.ctl.clone()));
        }
        pc = match (o.resume, dev.entered) {
            (Some(_), Some(entry)) => entry,
            _ => o.next,
        };
        ran.steps += 1;
        if let Some(h) = cell.borrow().halted {
            ran.stop = Some(format!("{h} at {:#06x}", o.next));
            break;
        }
    }
    let i = cell.into_inner();
    ran.cycles = i.cycle;
    ran.versions = versions.len();
    ran.interrupts = taken;
    ran.recording = i.rec;
    seed.last = i.last;
    (seed, ran)
}
