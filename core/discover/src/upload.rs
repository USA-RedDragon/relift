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
    /// The moment a writer returned (or ran out of steps).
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

struct Machine<M: Map> {
    map: M,
    ram: Vec<Option<u8>>,
    ram_zero: bool,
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
    writes: Option<BTreeSet<Access>>,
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
            return self.ram[i].or(self.ram_zero.then_some(0));
        }
        if let Some(i) = self.map.window(a) {
            self.zread += 1;
            return self.win[i];
        }
        self.map.device_read(a)
    }

    fn wbyte(&mut self, a: u32, v: u8) {
        let a = self.map.addr(a);
        if let Some(i) = self.map.ram(a) {
            self.ram[i] = Some(v);
            return;
        }
        if let Some(i) = self.map.window(a) {
            if self.trace_release {
                if self.last_write.and_then(|prev| prev.checked_add(1)) != Some(i) {
                    self.write_runs += 1;
                }
                self.last_write = Some(i);
            }
            self.win[i] = Some(v);
            self.zw += 1;
            self.zpcs.insert(self.pc);
            return;
        }
        if let Some(m) = self.map.device_write(a, v)
            && self.zw > 0
            && (!self.trace_release || self.snaps.len() < RELEASE_SNAPSHOTS)
            && self.snaps.last().is_none_or(|s| s.window != self.win)
        {
            self.snaps.push(self.snapshot(m));
            self.write_runs = 0;
            self.last_write = None;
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

fn run_one<M: Map>(
    arch: &dyn Arch,
    map: M,
    nregs: usize,
    entry: u32,
    args: &[(u16, u32)],
    ram_zero: bool,
    (record, trace_release): (bool, bool),
) -> (Machine<M>, String, u64) {
    let sent = map.sentinel();
    let cell = RefCell::new(Machine {
        ram: vec![None; map.ram_len()],
        win: vec![None; map.window_len()],
        map,
        ram_zero,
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
        writes: record.then(BTreeSet::new),
    });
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
        for (a, b) in writes {
            let d = m.map.addr(a);
            if let Some(i) = m.map.ram(d) {
                m.ram[i] = Some(b);
            }
        }
    }
    let mut pc = u64::from(entry);
    let mut steps = 0u64;
    let why = loop {
        if pc == sent {
            break "returned".to_string();
        }
        if steps >= STEPS {
            break "step-limit".to_string();
        }
        steps += 1;
        let Some(ins) = arch.lift(pc) else {
            break format!("no code at {pc:06x}");
        };
        cell.borrow_mut().pc = pc as u32;
        let mut mem = Bus(&cell);
        let mut ints = Bus(&cell);
        match interp::run(&ins.block, &mut st, &mut mem, &mut ints) {
            Err(e) => {
                let why = cell
                    .borrow_mut()
                    .abort
                    .take()
                    .unwrap_or_else(|| e.to_string());
                if why == "stopped" {
                    break why;
                }
                break format!("{why} at {pc:06x}");
            }
            Ok(o) => {
                if let Flow::Trap(c) = o.flow {
                    break format!("exception site {c:#x} at {pc:06x}");
                }
                if Some(o.next) == arch.halt() {
                    break format!("halted at {pc:06x}");
                }
                let next = cell.borrow().map.next(o.next);
                if next == pc && ins.kind == Kind::Bra {
                    break "halt-loop".to_string();
                }
                pc = next;
            }
        }
    };
    (cell.into_inner(), why, steps)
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
    recover_inner(arch, eng, nregs, map, writes, false)
}

/// Recovers only device-signalled releases using definite RAM contents.
/// A writer without a release is retried from its caller.
pub fn recover_at_release<M: Map>(
    arch: &dyn Arch,
    eng: &Engine<'_>,
    nregs: usize,
    map: &dyn Fn() -> M,
) -> (Vec<Run>, Vec<Upload<M::Moment>>) {
    recover_inner(arch, eng, nregs, map, None, true)
}

fn recover_inner<M: Map>(
    arch: &dyn Arch,
    eng: &Engine<'_>,
    nregs: usize,
    map: &dyn Fn() -> M,
    mut writes: Option<&mut BTreeSet<Access>>,
    release_only: bool,
) -> (Vec<Run>, Vec<Upload<M::Moment>>) {
    let frames: BTreeSet<Fid> = eng.writers.values().flatten().copied().collect();
    let sites: BTreeSet<u32> = eng.writers.keys().copied().collect();
    let mut runs = Vec::new();
    let mut ups: Vec<Upload<M::Moment>> = Vec::new();
    let mut seen: BTreeSet<Fid> = BTreeSet::new();
    let mut work: Vec<(Fid, u32, Vec<u32>)> =
        frames.into_iter().map(|f| (f, 0, Vec::new())).collect();
    let by_frame = |fid: Fid| {
        let f = &eng.frames[fid];
        (f.entry, &f.sig)
    };
    work.sort_unstable_by_key(|(fid, _, _)| std::cmp::Reverse(by_frame(*fid)));
    let mut done_images = BTreeMap::new();
    let mut failed = Vec::new();
    while let Some((fid, depth, callers)) = work.pop() {
        if !seen.insert(fid) {
            continue;
        }
        let fr = &eng.frames[fid];
        let mut ok = false;
        for ram_zero in [false, true]
            .into_iter()
            .take(if release_only { 1 } else { 2 })
        {
            let (m, why, steps) = run_one(
                arch,
                map(),
                nregs,
                fr.entry,
                &fr.sig,
                ram_zero,
                (writes.is_some(), release_only),
            );
            if m.zw == 0 || !m.zpcs.is_subset(&sites) || (release_only && m.snaps.is_empty()) {
                continue;
            }
            let ended = matches!(
                why.as_str(),
                "returned" | "step-limit" | "stopped" | "halt-loop"
            );
            let last = !ended && ram_zero && eng.callers_of(fid).is_empty();
            if !release_only && !ended && !last {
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
            ok = true;
            break;
        }
        if !ok && depth < CALLER_DEPTH {
            let mut callers_of = eng.callers_of(fid);
            callers_of.sort_unstable_by_key(|(cf, site)| (std::cmp::Reverse(by_frame(*cf)), *site));
            for (cf, site) in callers_of {
                let mut c = callers.clone();
                c.push(site);
                work.push((cf, depth + 1, c));
            }
        }
    }
    runs.extend(failed);
    (runs, ups)
}
