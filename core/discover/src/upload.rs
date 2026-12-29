//! Memory images a program builds at run time, recovered by running each
//! frame that writes a watched window concretely on the lifted blocks:
//! from its entry with the constant arguments of its context, unknown
//! slots at zero, until it returns. A run that needs anything it cannot
//! know (an unknown RAM byte, a window byte not yet written, a device read
//! with no stub, an exception) moves to the frames of its callers.
//! Compression needs no pattern: the decoder runs as it would on the
//! console. The guest gives its memory map, device stubs and run setup
//! through [`Map`].

use std::cell::RefCell;
use std::collections::{BTreeMap, BTreeSet};

use relift_ir::Flow;
use relift_ir::interp::{self, Error, Fault, GuestMemory, Intrinsics, State};

use crate::arch::{Arch, Kind};
use crate::engine::{Access, Engine, Fid};

mod defined;

const STEPS: u64 = 3_000_000;
const CALLER_DEPTH: u32 = 4;
const RELEASE_SNAPSHOTS: usize = 64;

/// Byte access to the machine of a run, for intrinsics that touch memory.
pub trait Bytes {
    /// The byte at CPU address `a`, or `None` when the run cannot know it.
    fn rbyte(&mut self, a: u32) -> Option<u8>;
    /// Writes `v` at CPU address `a`.
    fn wbyte(&mut self, a: u32, v: u8);
}

/// A guest's memory map, device stubs and run setup for the concrete runs.
pub trait Map {
    /// When an image was taken.
    type Moment: Copy;
    /// The moment a writer finished normally.
    fn end(&self) -> Self::Moment;
    /// The address a CPU address decodes to (its mask).
    fn addr(&self, a: u32) -> u32;
    /// The ROM byte at decoded `a`, if `a` is ROM.
    fn rom(&self, a: u32) -> Option<u8>;
    /// The bytes of RAM a run keeps.
    fn ram_len(&self) -> usize;
    /// The RAM index of decoded `a`, if `a` is RAM.
    fn ram(&self, a: u32) -> Option<usize>;
    /// The bytes of the watched window.
    fn window_len(&self) -> usize;
    /// The window index of decoded `a`, if `a` is in the window.
    fn window(&self, a: u32) -> Option<usize>;
    /// The CPU address selected by this lane of a read.
    fn read_lane(&self, start: u32, _size: usize, lane: usize) -> u32 {
        start.wrapping_add(lane as u32)
    }
    /// Whether this lane of a store reaches the bus.
    fn store_lane(&self, _start: u32, _size: usize, _lane: usize) -> bool {
        true
    }
    /// A device read at decoded `a`: its stub value, or `None`.
    fn device_read(&mut self, a: u32) -> Option<u8>;
    /// A read with the address of its lifted instruction available.
    fn device_read_at(&mut self, _pc: u32, a: u32, startup: bool) -> Option<u8> {
        if startup { None } else { self.device_read(a) }
    }
    /// An optional startup entry to replay even if an isolated writer succeeds.
    fn startup(&self) -> Option<(u32, Option<u32>)> {
        None
    }
    /// Require replay from the supplied entry, never from isolated writer frames.
    fn startup_only(&self) -> bool {
        false
    }
    /// Install the bytes known to be in RAM upon entering the supplied entry.
    fn startup_ram(&self, _write: &mut dyn FnMut(u32, u8)) {}
    /// Setup slots with defined values on fresh startup, aside from the vector stack.
    fn startup_regs(&self) -> &[usize] {
        &[]
    }
    /// An original instruction byte for checked startup replay.
    fn startup_device_write(&mut self, _addr: u32, _data: &[u8]) -> Result<(), &'static str> {
        Err("unmodeled device write")
    }

    fn startup_unknown_register(
        &mut self,
        _block: &relift_ir::Block,
        _known: &[bool],
        _partial: &[u128],
    ) {
    }

    fn startup_partial_register(&self, _slot: usize) -> bool {
        false
    }

    fn startup_dead(
        &self,
        _arch: &dyn Arch,
        _block: &relift_ir::Block,
        _known: &[bool],
        _ram: &[Option<u8>],
    ) -> bool {
        false
    }

    fn startup_intrinsic_stop(&self, _name: &'static str) -> Option<&'static str> {
        None
    }

    fn startup_boundary(&self, _state: &State) -> Option<&'static str> {
        None
    }

    fn startup_code_byte(&self, _addr: u32) -> Option<u8> {
        None
    }
    /// A device write at decoded `a`: the moment it takes an image at.
    fn device_write(&mut self, a: u32, v: u8) -> Option<Self::Moment>;
    /// Intrinsic `name` with `args` over `mem`: its value, or why the run
    /// stops (`None` for an intrinsic it does not know).
    ///
    /// # Errors
    ///
    /// The run cannot go on through this intrinsic.
    fn intrinsic(
        name: &'static str,
        args: &[u128],
        mem: &mut dyn Bytes,
    ) -> Result<u128, Option<String>>;
    /// The block address a returning run reaches.
    fn sentinel(&self) -> u64;
    /// Sets the registers of a run and stores, through `write`, what makes
    /// its return reach [`Map::sentinel`].
    fn start(&self, st: &mut State, write: &mut dyn FnMut(u32, u8));
    /// The block address a block's exit `next` goes to.
    fn next(&self, next: u64) -> u64;
}

/// One concrete run that wrote the window.
#[derive(Clone, Debug)]
pub struct Run {
    /// The frame entry the run started at.
    pub entry: u32,
    /// The constant arguments it started with: slot and value.
    pub args: Vec<(u16, u32)>,
    /// The call sites walked up from the writer, nearest first.
    pub callers: Vec<u32>,
    /// Whether unknown RAM read as zero.
    pub ram_zero: bool,
    /// `returned`, `step-limit` or why it stopped.
    pub result: String,
    /// Instructions run.
    pub steps: u64,
    /// Window bytes written.
    pub written: usize,
    /// Reads of the window (back references of a decompressor).
    pub reads_back: usize,
    /// ROM ranges read as data, start and end.
    pub rom_reads: Vec<(u32, u32)>,
}

/// Concrete evidence from an attempt to recover a release image.
#[derive(Clone, Copy, Debug, Eq, Ord, PartialEq, PartialOrd)]
pub enum ReleaseFailure {
    /// A decoded RAM byte had not been initialized in the replay.
    MissingRamContents(u32),
    /// The device or unmapped-address read at this decoded address had no modeled value.
    UnknownOrUnmodeledDeviceRead(u32),
    /// The attempt returned without a release image for this writer.
    ReturnedWithoutRelease,
    /// The attempt exhausted its instruction budget.
    StepLimit,
    /// A changed release image was omitted at the snapshot cap.
    SnapshotCap,
    /// No more specific cause was established.
    Other,
}

/// Evidence per uncovered static writer site; a site can have several reasons.
pub type ReleaseFailures = BTreeMap<u32, BTreeSet<ReleaseFailure>>;

/// A recovered image with when it was taken and the run that made it.
#[derive(Clone, Debug)]
pub struct Upload<M> {
    /// The window's bytes; bytes never written are 0.
    pub bytes: Vec<u8>,
    /// Which bytes the program wrote.
    pub mask: Vec<bool>,
    /// When it was taken.
    pub moment: M,
    /// The run.
    pub run: usize,
    /// ROM data reads before the snapshot.
    pub rom_reads: Vec<(u32, u32)>,
    /// RAM data reads before the snapshot.
    pub ram_reads: Vec<(u32, u32)>,
    /// Consecutive runs of window writes since the preceding snapshot.
    pub write_runs: usize,
    /// Replay instruction sites that wrote the window before this snapshot.
    pub writer_sites: BTreeSet<u32>,
}

struct Snapshot<M> {
    moment: M,
    window: Vec<Option<u8>>,
    rom_reads: Vec<(u32, u32)>,
    ram_reads: Vec<(u32, u32)>,
    write_runs: usize,
    writer_sites: BTreeSet<u32>,
}

#[derive(Default)]
struct ReleaseMachineTrace {
    read_failure: Option<ReleaseFailure>,
    pending_sites: BTreeSet<u32>,
    capped_sites: BTreeSet<u32>,
}

struct Machine<M: Map> {
    map: M,
    ram: Vec<Option<u8>>,
    ram_zero: bool,
    startup: bool,
    win: Vec<Option<u8>>,
    zw: usize,
    zread: usize,
    romreads: BTreeSet<u32>,
    trace_release: bool,
    ramreads: BTreeSet<u32>,
    snaps: Vec<Snapshot<M::Moment>>,
    write_runs: usize,
    last_write: Option<usize>,
    abort: Option<String>,
    pc: u32,
    zpcs: BTreeSet<u32>,
    failure_trace: Option<ReleaseMachineTrace>,
    writes: Option<BTreeSet<Access>>,
    prefix: Option<PrefixState>,
}

#[derive(Default)]
struct PrefixState {
    previous_window: Option<Vec<Option<u8>>>,
    pending_anchors: BTreeSet<usize>,
    anchors: BTreeSet<usize>,
    reason: PrefixEnd,
}

/// Why checked startup replay stopped, without guest addresses.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub enum PrefixEnd {
    #[default]
    Unsupported,
    UnknownRegister,
    UnknownSource,
    DeviceRead,
    DeviceWrite(&'static str),
    UnsafeStartup(&'static str),
    ChangedCode,
    WatchedTransfer,
    Budget,
    End,
}

/// Exact watched bytes committed by complete instructions in a startup prefix.
pub struct StartupPrefix {
    pub bytes: Vec<Option<u8>>,
    pub anchors: BTreeSet<usize>,
    pub reason: PrefixEnd,
}

impl<M: Map> Machine<M> {
    fn snapshot(&self, moment: M::Moment) -> Snapshot<M::Moment> {
        Snapshot {
            moment,
            window: self.win.clone(),
            rom_reads: if self.trace_release {
                ranges(&self.romreads)
            } else {
                Vec::new()
            },
            ram_reads: if self.trace_release {
                ranges(&self.ramreads)
            } else {
                Vec::new()
            },
            write_runs: self.write_runs,
            writer_sites: if self.trace_release {
                self.zpcs.clone()
            } else {
                BTreeSet::new()
            },
        }
    }
}

impl<M: Map> Bytes for Machine<M> {
    fn rbyte(&mut self, a: u32) -> Option<u8> {
        let a = self.map.addr(a);
        if let Some(v) = self.map.rom(a) {
            self.romreads.insert(a);
            return Some(v);
        }
        if let Some(i) = self.map.ram(a) {
            if self.trace_release {
                self.ramreads.insert(a);
            }
            let byte = self.ram[i].or(self.ram_zero.then_some(0));
            if byte.is_none()
                && let Some(trace) = &mut self.failure_trace
            {
                trace.read_failure = Some(ReleaseFailure::MissingRamContents(a));
            }
            return byte;
        }
        if let Some(i) = self.map.window(a) {
            self.zread += 1;
            return self.win[i];
        }
        let byte = self.map.device_read_at(self.pc, a, self.startup);
        if byte.is_none()
            && let Some(trace) = &mut self.failure_trace
        {
            trace.read_failure = Some(ReleaseFailure::UnknownOrUnmodeledDeviceRead(a));
        }
        byte
    }

    fn wbyte(&mut self, a: u32, v: u8) {
        let a = self.map.addr(a);
        if let Some(i) = self.map.ram(a) {
            self.ram[i] = Some(v);
            if let Some(prefix) = &mut self.prefix
                && let Some(w) = self.map.window(a)
            {
                if prefix.previous_window.is_none() {
                    prefix.previous_window = Some(self.win.clone());
                }
                self.win[w] = Some(v);
            }
            return;
        }
        if let Some(i) = self.map.window(a) {
            if self.trace_release {
                if self.last_write.and_then(|prev| prev.checked_add(1)) != Some(i) {
                    self.write_runs += 1;
                }
                self.last_write = Some(i);
            }
            if let Some(trace) = &mut self.failure_trace {
                trace.pending_sites.insert(self.pc);
            }
            self.win[i] = Some(v);
            self.zw += 1;
            self.zpcs.insert(self.pc);
            return;
        }
        if let Some(m) = self.map.device_write(a, v) {
            let at_cap = self.trace_release && self.snaps.len() >= RELEASE_SNAPSHOTS;
            if self.zw > 0 && !at_cap && self.snaps.last().is_none_or(|s| s.window != self.win) {
                self.snaps.push(self.snapshot(m));
                self.write_runs = 0;
                self.last_write = None;
            }
            if let Some(trace) = &mut self.failure_trace {
                if at_cap
                    && !trace.pending_sites.is_empty()
                    && let Some(last) = self.snaps.last()
                    && last.window != self.win
                {
                    trace
                        .capped_sites
                        .extend(self.zpcs.difference(&last.writer_sites));
                }
                trace.pending_sites.clear();
            }
        }
    }
}

struct Bus<'c, M: Map>(&'c RefCell<Machine<M>>);

impl<M: Map> GuestMemory for Bus<'_, M> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let mut m = self.0.borrow_mut();
        let len = buf.len();
        for (k, b) in buf.iter_mut().enumerate() {
            let a = m.map.read_lane(addr as u32, len, k);
            match m.rbyte(a) {
                Some(v) => *b = v,
                None => {
                    let d = m.map.addr(a);
                    m.abort = Some(format!("read of {d:06x}"));
                    return Err(Fault {
                        addr,
                        size: buf.len() as u32,
                        write: false,
                    });
                }
            }
        }
        Ok(())
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut m = self.0.borrow_mut();
        let a = m.map.addr(addr as u32);
        let pc = m.pc;
        if m.prefix.is_some()
            && (0..data.len()).any(|k| {
                let lane = m.map.addr((addr as u32).wrapping_add(k as u32));
                m.map.store_lane(a, data.len(), k) && m.map.ram(lane).is_none()
            })
        {
            let overlaps_ram = (0..data.len()).any(|k| {
                let lane = m.map.addr((addr as u32).wrapping_add(k as u32));
                m.map.store_lane(a, data.len(), k) && m.map.ram(lane).is_some()
            });
            let result = if overlaps_ram {
                Err("mixed RAM and device write")
            } else {
                m.map.startup_device_write(a, data)
            };
            let Err(reason) = result else {
                return Ok(());
            };
            m.prefix.as_mut().unwrap().reason = PrefixEnd::DeviceWrite(reason);
            return Err(Fault {
                addr,
                size: data.len() as u32,
                write: true,
            });
        }
        if data.len() >= 2
            && m.map.store_lane(a, data.len(), 0)
            && m.map.store_lane(a, data.len(), 1)
            && let Some(anchor) = m.map.window(a)
            && let Some(prefix) = &mut m.prefix
        {
            prefix.pending_anchors.insert(anchor);
        }
        if m.writes.is_some()
            && m.map.window(a).is_some()
            && let Some(writes) = &mut m.writes
        {
            writes.insert(Access {
                pc,
                addr: a,
                size: data.len() as u8,
                write: true,
                value: None,
            });
        }
        for (k, b) in data.iter().enumerate() {
            if m.map.store_lane(a, data.len(), k) {
                m.wbyte((addr as u32).wrapping_add(k as u32), *b);
            }
        }
        Ok(())
    }
}

impl<M: Map> Intrinsics for Bus<'_, M> {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        let mut m = self.0.borrow_mut();
        if m.prefix.is_some()
            && let Some(reason) = m.map.startup_intrinsic_stop(name)
        {
            m.prefix.as_mut().unwrap().reason = PrefixEnd::UnsafeStartup(reason);
            return Err(Error::UnknownIntrinsic(name));
        }
        match M::intrinsic(name, args, &mut *m) {
            Ok(v) => Ok(v),
            Err(why) => {
                if why.is_some() {
                    m.abort = why;
                }
                Err(Error::UnknownIntrinsic(name))
            }
        }
    }
}

struct ReplayOptions {
    ram_zero: bool,
    record: bool,
    trace_release: bool,
    trace_failures: bool,
    startup: bool,
    checked_prefix: bool,
}

fn run_one<M: Map>(
    arch: &dyn Arch,
    map: M,
    nregs: usize,
    entry: u32,
    args: &[(u16, u32)],
    ReplayOptions {
        ram_zero,
        record,
        trace_release,
        trace_failures,
        startup,
        checked_prefix,
    }: ReplayOptions,
) -> (Machine<M>, String, u64, ReleaseFailure) {
    let sent = map.sentinel();
    let cell = RefCell::new(Machine {
        ram: vec![None; map.ram_len()],
        win: vec![None; map.window_len()],
        map,
        ram_zero,
        startup,
        zw: 0,
        zread: 0,
        romreads: BTreeSet::new(),
        trace_release,
        ramreads: BTreeSet::new(),
        snaps: Vec::new(),
        write_runs: 0,
        last_write: None,
        abort: None,
        pc: entry,
        zpcs: BTreeSet::new(),
        failure_trace: trace_failures.then(ReleaseMachineTrace::default),
        writes: record.then(BTreeSet::new),
        prefix: checked_prefix.then(PrefixState::default),
    });
    let startup_sp = startup
        .then(|| cell.borrow().map.startup())
        .flatten()
        .map(|(_, sp)| sp);
    let mut known = startup_sp.map(|_| {
        let mut known = vec![false; nregs];
        known[usize::from(arch.sp())] = startup_sp.is_some_and(|sp| sp.is_some());
        for &r in cell.borrow().map.startup_regs() {
            known[r] = true;
        }
        known
    });
    let mut partial = checked_prefix.then(|| vec![0u128; nregs]);
    let mut st = State::new(nregs);
    for (k, v) in args {
        st.regs[usize::from(*k)] = u128::from(*v);
    }
    {
        let mut writes = Vec::new();
        cell.borrow()
            .map
            .start(&mut st, &mut |a, b| writes.push((a, b)));
        let mut m = cell.borrow_mut();
        if let Some(sp) = startup_sp {
            if let Some(sp) = sp {
                st.regs[usize::from(arch.sp())] = u128::from(sp);
            }
            writes.clear();
            m.map.startup_ram(&mut |a, b| writes.push((a, b)));
        }
        for (a, b) in writes {
            let d = m.map.addr(a);
            if let Some(i) = m.map.ram(d) {
                m.ram[i] = Some(b);
            }
        }
    }
    let mut pc = u64::from(entry);
    let mut steps = 0u64;
    let (why, end) = 'run: loop {
        if pc == sent {
            break (
                "returned".to_string(),
                ReleaseFailure::ReturnedWithoutRelease,
            );
        }
        if steps >= if checked_prefix { 1_000_000 } else { STEPS } {
            if let Some(p) = &mut cell.borrow_mut().prefix {
                p.reason = PrefixEnd::Budget;
            }
            break ("step-limit".to_string(), ReleaseFailure::StepLimit);
        }
        steps += 1;
        let Some(ins) = arch.lift(pc) else {
            let mut m = cell.borrow_mut();
            let watched = u32::try_from(pc)
                .ok()
                .and_then(|a| m.map.window(m.map.addr(a)))
                .is_some();
            if watched && let Some(p) = &mut m.prefix {
                p.reason = PrefixEnd::WatchedTransfer;
            }
            break (format!("no code at {pc:06x}"), ReleaseFailure::Other);
        };
        {
            let mut m = cell.borrow_mut();
            m.pc = pc as u32;
            if let Some(p) = &mut m.prefix {
                p.previous_window = None;
            }
            if checked_prefix
                && (ins.len == 0
                    || (0..u32::from(ins.len)).any(|k| {
                        let a = m.map.addr((pc as u32).wrapping_add(k));
                        let initial = m.map.startup_code_byte(a);
                        initial.is_none() || m.map.ram(a).and_then(|i| m.ram[i]) != initial
                    }))
            {
                m.prefix.as_mut().unwrap().reason = PrefixEnd::ChangedCode;
                break ("changed startup code".into(), ReleaseFailure::Other);
            }
            if let Some(trace) = &mut m.failure_trace {
                trace.read_failure = None;
            }
        }
        if let Some(known) = &mut known {
            if checked_prefix
                && let relift_ir::Next::Const(next) = ins.block.exit.next
                && next == pc + u64::from(ins.len)
            {
                let m = cell.borrow();
                if m.map.startup_dead(arch, &ins.block, known, &m.ram)
                    && m.map.startup_boundary(&st).is_none()
                {
                    pc = next;
                    continue;
                }
            }
            if let Some(partial) = &mut partial
                && ins
                    .block
                    .insts
                    .iter()
                    .any(|inst| matches!(inst.op, relift_ir::Op::Get(r) if !known[r.index()]))
            {
                let ok = defined::check(&cell.borrow().map, &ins.block, known, partial);
                if !ok {
                    cell.borrow_mut()
                        .map
                        .startup_unknown_register(&ins.block, known, partial);
                    cell.borrow_mut().prefix.as_mut().unwrap().reason = PrefixEnd::UnknownRegister;
                    break 'run ("startup register unknown".into(), ReleaseFailure::Other);
                }
            } else {
                for inst in &ins.block.insts {
                    match inst.op {
                        relift_ir::Op::Get(r) if !known[r.index()] => {
                            break 'run ("startup register unknown".into(), ReleaseFailure::Other);
                        }
                        relift_ir::Op::Set(r, _) => known[r.index()] = true,
                        _ => {}
                    }
                }
            }
        }
        let mut mem = Bus(&cell);
        let mut ints = Bus(&cell);
        match interp::run(&ins.block, &mut st, &mut mem, &mut ints) {
            Err(e) => {
                let mut m = cell.borrow_mut();
                let why = m.abort.take().unwrap_or_else(|| e.to_string());
                let end = m
                    .failure_trace
                    .as_ref()
                    .and_then(|t| t.read_failure)
                    .unwrap_or(ReleaseFailure::Other);
                if let Some(p) = &mut m.prefix {
                    p.reason = match end {
                        ReleaseFailure::MissingRamContents(_) => PrefixEnd::UnknownSource,
                        ReleaseFailure::UnknownOrUnmodeledDeviceRead(_) => PrefixEnd::DeviceRead,
                        _ => p.reason,
                    };
                }
                if why == "stopped" {
                    break (why, end);
                }
                break (format!("{why} at {pc:06x}"), end);
            }
            Ok(o) => {
                if let Flow::Trap(c) = o.flow {
                    break (
                        format!("exception site {c:#x} at {pc:06x}"),
                        ReleaseFailure::Other,
                    );
                }
                if checked_prefix {
                    let mut m = cell.borrow_mut();
                    let p = if let Some(reason) = m.map.startup_boundary(&st) {
                        m.prefix.as_mut().unwrap().reason = PrefixEnd::UnsafeStartup(reason);
                        break (reason.to_string(), ReleaseFailure::Other);
                    } else {
                        m.prefix.as_mut().unwrap()
                    };
                    p.previous_window = None;
                    p.anchors.append(&mut p.pending_anchors);
                }
                if Some(o.next) == arch.halt() {
                    if let Some(p) = &mut cell.borrow_mut().prefix {
                        p.reason = PrefixEnd::End;
                    }
                    break (format!("halted at {pc:06x}"), ReleaseFailure::Other);
                }
                let next = cell.borrow().map.next(o.next);
                if next == pc && ins.kind == Kind::Bra {
                    if let Some(p) = &mut cell.borrow_mut().prefix {
                        p.reason = PrefixEnd::End;
                    }
                    break ("halt-loop".to_string(), ReleaseFailure::Other);
                }
                pc = next;
            }
        }
    };
    (cell.into_inner(), why, steps, end)
}

/// Replay only the explicit reset entry, with no inferred writer frame.
/// The map must put the watched window in RAM and supply the source code bytes.
pub fn startup_prefix<M: Map>(arch: &dyn Arch, map: M, nregs: usize) -> Option<StartupPrefix> {
    let (entry, _) = map.startup()?;
    if !map.startup_only() {
        return None;
    }
    let (machine, _, _, _) = run_one(
        arch,
        map,
        nregs,
        entry,
        &[],
        ReplayOptions {
            ram_zero: false,
            record: false,
            trace_release: false,
            trace_failures: true,
            startup: true,
            checked_prefix: true,
        },
    );
    let state = machine.prefix?;
    let bytes = if matches!(
        state.reason,
        PrefixEnd::Budget
            | PrefixEnd::ChangedCode
            | PrefixEnd::Unsupported
            | PrefixEnd::DeviceWrite(_)
            | PrefixEnd::UnsafeStartup(_)
    ) {
        vec![None; machine.win.len()]
    } else {
        state.previous_window.unwrap_or(machine.win)
    };
    Some(StartupPrefix {
        bytes,
        anchors: state.anchors,
        reason: state.reason,
    })
}

fn ranges(s: &BTreeSet<u32>) -> Vec<(u32, u32)> {
    let mut out: Vec<(u32, u32)> = Vec::new();
    for a in s {
        match out.last_mut() {
            Some(r) if r.1 == *a => r.1 = a + 1,
            _ => out.push((*a, a + 1)),
        }
    }
    out
}

fn image(z: &[Option<u8>]) -> (Vec<u8>, Vec<bool>) {
    (
        z.iter().map(|b| b.unwrap_or(0)).collect(),
        z.iter().map(Option::is_some).collect(),
    )
}

/// Runs every frame that writes the window (the frames the engine
/// recorded in [`Engine::writers`]), walking up to callers when a frame
/// cannot run alone. `map` makes the map of each fresh run; `nregs` is
/// the size of the CPU's register file. `writes` collects the window store
/// spans observed in accepted replays, not their speculative values.
pub fn recover<M: Map>(
    arch: &dyn Arch,
    eng: &Engine<'_>,
    nregs: usize,
    map: &dyn Fn() -> M,
    writes: Option<&mut BTreeSet<Access>>,
) -> (Vec<Run>, Vec<Upload<M::Moment>>) {
    recover_inner(arch, eng, nregs, map, writes, (false, true), None)
}

/// Recovers writer images without substituting zero for uninitialized RAM.
pub fn recover_definite<M: Map>(
    arch: &dyn Arch,
    eng: &Engine<'_>,
    nregs: usize,
    map: &dyn Fn() -> M,
    writes: &mut BTreeSet<Access>,
) -> (Vec<Run>, Vec<Upload<M::Moment>>) {
    recover_inner(arch, eng, nregs, map, Some(writes), (false, false), None)
}

/// Recovers only device-signalled releases using definite RAM contents.
/// A writer without a release is retried from its caller.
pub fn recover_at_release<M: Map>(
    arch: &dyn Arch,
    eng: &Engine<'_>,
    nregs: usize,
    map: &dyn Fn() -> M,
) -> (Vec<Run>, Vec<Upload<M::Moment>>) {
    recover_inner(arch, eng, nregs, map, None, (true, false), None)
}

/// Recovers the same release images as [`recover_at_release`], also recording
/// failures linked by an observed store, a static writer frame, or an actual
/// caller retry. A frame-level reason need not explain a writer it never ran.
pub fn recover_at_release_with_failures<M: Map>(
    arch: &dyn Arch,
    eng: &Engine<'_>,
    nregs: usize,
    map: &dyn Fn() -> M,
    failures: &mut ReleaseFailures,
) -> (Vec<Run>, Vec<Upload<M::Moment>>) {
    recover_inner(arch, eng, nregs, map, None, (true, false), Some(failures))
}

#[derive(Default)]
struct ReleaseTrace {
    attempted: BTreeMap<Fid, (ReleaseFailure, BTreeSet<u32>)>,
    retries: BTreeMap<Fid, Vec<Fid>>,
    observed: ReleaseFailures,
}

impl ReleaseTrace {
    fn record<M: Map>(&mut self, fid: Fid, end: ReleaseFailure, m: &Machine<M>, rejected: bool) {
        let frame_end = if end == ReleaseFailure::ReturnedWithoutRelease && !m.snaps.is_empty() {
            ReleaseFailure::Other
        } else {
            end
        };
        self.attempted.insert(fid, (frame_end, m.zpcs.clone()));
        if let Some(trace) = &m.failure_trace {
            for &site in &trace.pending_sites {
                self.observed.entry(site).or_default().insert(end);
            }
            for &site in &trace.capped_sites {
                self.observed
                    .entry(site)
                    .or_default()
                    .insert(ReleaseFailure::SnapshotCap);
            }
        }
        if rejected && !m.snaps.is_empty() {
            for &site in &m.zpcs {
                self.observed
                    .entry(site)
                    .or_default()
                    .insert(ReleaseFailure::Other);
            }
        }
    }

    fn finish(mut self, eng: &Engine<'_>, covered: &BTreeSet<u32>) -> ReleaseFailures {
        self.observed
            .retain(|site, _| eng.writers.contains_key(site) && !covered.contains(site));
        for (&site, frames) in &eng.writers {
            if covered.contains(&site) {
                continue;
            }
            let reasons = self.observed.entry(site).or_default();
            let mut work: Vec<_> = frames.iter().copied().collect();
            let mut seen = BTreeSet::new();
            while let Some(fid) = work.pop() {
                if !seen.insert(fid) {
                    continue;
                }
                if let Some((end, observed)) = self.attempted.get(&fid)
                    && !observed.contains(&site)
                {
                    reasons.insert(*end);
                }
                if let Some(next) = self.retries.get(&fid) {
                    work.extend(next);
                }
            }
            if reasons.is_empty() {
                reasons.insert(ReleaseFailure::Other);
            }
        }
        self.observed
    }
}

fn recover_inner<M: Map>(
    arch: &dyn Arch,
    eng: &Engine<'_>,
    nregs: usize,
    map: &dyn Fn() -> M,
    mut writes: Option<&mut BTreeSet<Access>>,
    (release_only, allow_ram_zero): (bool, bool),
    failures: Option<&mut ReleaseFailures>,
) -> (Vec<Run>, Vec<Upload<M::Moment>>) {
    let frames: BTreeSet<Fid> = eng.writers.values().flatten().copied().collect();
    let sites: BTreeSet<u32> = eng.writers.keys().copied().collect();
    let mut runs = Vec::new();
    let mut ups: Vec<Upload<M::Moment>> = Vec::new();
    let mut seen: BTreeSet<(Fid, bool)> = BTreeSet::new();
    let initial = map();
    let startup_only = initial.startup_only();
    let mut work: Vec<_> = if startup_only {
        Vec::new()
    } else {
        frames
            .into_iter()
            .map(|f| (f, 0, Vec::new(), false))
            .collect()
    };
    let by_frame = |fid: Fid| {
        let f = &eng.frames[fid];
        (f.entry, &f.sig)
    };
    work.sort_unstable_by_key(|(fid, _, _, _)| std::cmp::Reverse(by_frame(*fid)));
    if !sites.is_empty()
        && let Some((entry, _)) = initial.startup()
        && let Some(frame) = eng
            .frame_of
            .get(&entry)
            .and_then(|frames| frames.iter().find(|&&f| eng.frames[f].sig.is_empty()))
    {
        work.insert(0, (*frame, 0, Vec::new(), true));
    }
    let mut done_images = BTreeMap::new();
    let mut failed = Vec::new();
    let mut trace = failures.is_some().then(ReleaseTrace::default);
    while let Some((fid, depth, callers, startup)) = work.pop() {
        if !seen.insert((fid, startup)) {
            continue;
        }
        let fr = &eng.frames[fid];
        let mut ok = false;
        for ram_zero in [false, true]
            .into_iter()
            .take(if allow_ram_zero { 2 } else { 1 })
        {
            let (m, why, steps, end) = run_one(
                arch,
                map(),
                nregs,
                fr.entry,
                &fr.sig,
                ReplayOptions {
                    ram_zero,
                    record: writes.is_some(),
                    trace_release: release_only,
                    trace_failures: trace.is_some(),
                    startup,
                    checked_prefix: false,
                },
            );
            let rejected =
                m.zw == 0 || !m.zpcs.is_subset(&sites) || (release_only && m.snaps.is_empty());
            if (!startup || startup_only)
                && let Some(trace) = &mut trace
            {
                trace.record(fid, end, &m, rejected);
            }
            if rejected {
                continue;
            }
            let ended = matches!(why.as_str(), "returned" | "stopped" | "halt-loop");
            let last = !ended && ram_zero && eng.callers_of(fid).is_empty();
            let observed_release = !allow_ram_zero && !m.snaps.is_empty();
            if !release_only && !ended && !last && !observed_release {
                failed.push(Run {
                    entry: fr.entry,
                    args: fr.sig.to_vec(),
                    callers: callers.clone(),
                    ram_zero,
                    result: why,
                    steps,
                    written: m.zw,
                    reads_back: m.zread,
                    rom_reads: ranges(&m.romreads),
                });
                continue;
            }
            if let (Some(dst), Some(src)) = (writes.as_deref_mut(), &m.writes) {
                dst.extend(src.iter().copied());
            }
            let idx = runs.len();
            runs.push(Run {
                entry: fr.entry,
                args: fr.sig.to_vec(),
                callers: callers.clone(),
                ram_zero,
                result: why,
                steps,
                written: m.zw,
                reads_back: m.zread,
                rom_reads: ranges(&m.romreads),
            });
            let mut m = m;
            if ended && !release_only {
                m.snaps.push(m.snapshot(m.map.end()));
            }
            for snap in m.snaps {
                let (bytes, mask) = image(&snap.window);
                if !release_only && done_images.insert(bytes.clone(), ()).is_some() {
                    continue;
                }
                ups.push(Upload {
                    bytes,
                    mask,
                    moment: snap.moment,
                    run: idx,
                    rom_reads: snap.rom_reads,
                    ram_reads: snap.ram_reads,
                    write_runs: snap.write_runs,
                    writer_sites: snap.writer_sites,
                });
            }
            ok = ended || last;
            break;
        }
        if !ok && !startup && depth < CALLER_DEPTH {
            let mut callers_of = eng.callers_of(fid);
            callers_of.sort_unstable_by_key(|(cf, site)| (std::cmp::Reverse(by_frame(*cf)), *site));
            for (cf, site) in callers_of {
                if let Some(trace) = &mut trace {
                    trace.retries.entry(fid).or_default().push(cf);
                }
                let mut c = callers.clone();
                c.push(site);
                work.push((cf, depth + 1, c, false));
            }
        }
    }
    if let Some((failures, trace)) = failures.zip(trace) {
        let covered = ups
            .iter()
            .flat_map(|u| u.writer_sites.iter().copied())
            .collect();
        *failures = trace.finish(eng, &covered);
    }
    runs.extend(failed);
    (runs, ups)
}
