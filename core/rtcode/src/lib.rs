//! Code written at run time (docs/abi.md section 6.1): JIT output,
//! self-modifying code and unpacked code. Such code is decoded at run time
//! through the same CPU frontend the build lifts with, into the same IR, and
//! run by the reference interpreter (`relift_ir::interp`), so its meaning has
//! one source.
//!
//! An [`Engine`] owns a decoder and a cache of traces: runs of instructions
//! from one start address, ended by a transfer that is not straight-line, a
//! page end or a length cap. A trace remembers the generation of every code
//! page its bytes came from ([`Page::generation`]), as the runtime's code watch
//! keeps them, and is decoded again when one changed; pages the watch gave up
//! on ([`Page::checked`]) keep the trace's bytes, compared at each entry.
//!
//! The engine knows no CPU and no guest: a [`Host`] gives it the context's
//! registers, guest memory, the code pages and the runtime's entries for
//! traps, slow paths and stops.
//!
//! Compiled tier (`.work/design/guest-jit.md` section 2.8): an engine made
//! [`Engine::with_compiler`] compiles every trace it decodes to host code
//! ([`Compiler`]; `relift-rtjit` in the program's engine library) and runs
//! it compiled where the host catches faults in compiled code
//! ([`Host::compiles`]). The interpreter runs a trace only where the host
//! cannot, or when the compiler does not take it (iOS has no compiler).
//! Both run the same blocks with the same meaning. A stale trace whose
//! bytes did not change (a write elsewhere on its page, as a JIT writing its
//! next method makes) keeps its code: its pages are watched again and their
//! new generations recorded.

pub mod glue;

use std::collections::HashMap;
use std::sync::atomic::{AtomicU32, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};

use relift_guest::{Frontend, LiftFailure};
use relift_ir::interp::{self, Fault, GuestMemory, Intrinsics, NoDevices, State};
use relift_ir::{Block, Flow, Next, Op, RegFile};

/// The most instructions one trace holds.
pub const TRACE_INSNS: usize = 64;

/// What the engine needs of a CPU frontend.
pub trait Decoder: Send + Sync {
    /// The register file of every block.
    fn regs(&self) -> RegFile;
    /// The longest instruction in bytes.
    fn max_len(&self) -> usize;
    /// Lifts the instruction at `pc` from `bytes`, which hold at most
    /// [`Decoder::max_len`] bytes and fewer only at the end of fetchable
    /// memory.
    ///
    /// # Errors
    ///
    /// The bytes are not an instruction the frontend lifts.
    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure>;
}

/// A [`Frontend`] as a [`Decoder`].
#[derive(Clone, Copy, Debug)]
pub struct FrontendDecoder<F> {
    /// The frontend.
    pub frontend: F,
    /// Its longest instruction in bytes.
    pub max_len: usize,
}

impl<F: Frontend + Send + Sync> Decoder for FrontendDecoder<F> {
    fn regs(&self) -> RegFile {
        self.frontend.regs()
    }

    fn max_len(&self) -> usize {
        self.max_len
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        self.frontend.lift(bytes, pc)
    }
}

/// What a code page holds, as the runtime's code watch keeps it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// No code.
    None,
    /// Bytes the build lifted.
    File,
    /// Code written at run time.
    Run,
}

/// One guest page as the engine sees it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Page {
    /// What the page holds.
    pub kind: Kind,
    /// A [`Kind::File`] page whose bytes are still the lifted ones.
    pub pristine: bool,
    /// The generation: bumped by every write to the page while it is
    /// watched and by every change of its mapping.
    pub generation: u32,
    /// Writes to the page are not watched: code from it compares its bytes.
    pub checked: bool,
}

impl Page {
    /// Whether code at the page runs through the engine: code written at
    /// run time, or lifted code that was written over.
    pub fn runs_here(&self) -> bool {
        match self.kind {
            Kind::Run => true,
            Kind::File => !self.pristine,
            Kind::None => false,
        }
    }
}

/// Whether the engine goes on after a host entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Step {
    /// Reload the registers and go on.
    Continue,
    /// Leave the engine: the runtime has a pending record (an exit, a
    /// signal's redirect, a stop).
    Leave,
}

/// Why the engine cannot run an instruction; the host reports it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Stop {
    /// The frontend does not lift the instruction.
    Undefined {
        /// Its raw unit, as the frontend reads it.
        insn: u64,
        /// The frontend's message.
        message: String,
    },
    /// A memory access faulted, or the fetch of an instruction did.
    Fault(Fault),
    /// The block uses an intrinsic the host does not evaluate.
    Unsupported(&'static str),
    /// The frontend made a block that does not verify.
    Invalid(String),
}

/// How a run of the engine ended.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Exit {
    /// The runtime has a pending record; the context is stored.
    Pending,
    /// Execution goes on at this address outside the engine (lifted code,
    /// the host's return address, or code the engine does not run); the
    /// context is stored.
    At(u64),
}

/// The runtime as the engine sees it. Every entry but the register loads
/// and stores sees the context as last stored.
pub trait Host {
    /// The guest page size.
    fn page_size(&self) -> u64;
    /// The page holding `addr`.
    fn page(&mut self, addr: u64) -> Page;
    /// Watches the page holding `addr`, before its bytes are read for a
    /// trace: a later write bumps its generation.
    fn watch(&mut self, addr: u64);
    /// Whether execution at `addr` leaves the engine: lifted code is there,
    /// or the host returns there.
    fn leaves_at(&mut self, addr: u64) -> bool;
    /// Fills `regs` from the context.
    fn load(&mut self, regs: &mut [u128]);
    /// Stores `regs` into the context.
    fn store(&mut self, regs: &[u128]);
    /// Reads instruction bytes.
    ///
    /// # Errors
    ///
    /// The bytes are not readable.
    fn fetch(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault>;
    /// Guest memory and the intrinsics, for the interpreter.
    fn parts(&mut self) -> (&mut dyn GuestMemory, &mut dyn Intrinsics);
    /// The trap `code` of the instruction at `pc`, which resumes at `next`.
    fn trap(&mut self, code: u32, pc: u64, next: u64) -> Step;
    /// The slow path `code` of a guard of the instruction `insn` at `pc`,
    /// which runs the instruction; execution goes on after it.
    fn slow(&mut self, code: u32, pc: u64, insn: u64) -> Step;
    /// Stops the guest because the instruction at `pc` cannot run: the
    /// runtime records a pending stop (a report, or the guest's own fault
    /// delivery), and the engine leaves.
    fn stop(&mut self, pc: u64, why: &Stop);
    /// Whether the program's lifted code returns directly (its host stack
    /// mirrors the guest's): a call from run-time code into lifted code is
    /// then a nested host call, a transfer into lifted code that is not a
    /// return is a tail call the engine makes as one, and a return to a page
    /// of lifted code (even one written over) leaves, for the host frame
    /// that waits for it.
    fn direct(&self) -> bool;
    /// Calls the lifted code at `target` from the engine and runs until it
    /// returns to the return address the context holds: that address, or
    /// `None` when the runtime has a pending record.
    fn call(&mut self, target: u64) -> Option<u64>;
    /// Whether the runtime wants a safe point (preemption, a signal).
    fn due(&mut self) -> bool;
    /// The safe point before the instruction at `pc`.
    fn poll(&mut self, pc: u64) -> Step;
    /// Whether the host catches faults in compiled code and names their
    /// instruction ([`NativeExit::Fault`]): only then does the engine run
    /// compiled traces.
    fn compiles(&mut self) -> bool {
        false
    }
    /// The code write counter: it moves whenever the generation of any code
    /// page may have moved.
    fn code_epoch(&mut self) -> u64 {
        0
    }
}

/// How a run of a compiled trace ended; indices are the trace's
/// instructions.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum NativeExit {
    /// Instruction `i` reached its exit and execution leaves the trace, or
    /// the trace ends: the next pc.
    End(usize, u64),
    /// A guard of instruction `i` failed with this code; `i` wrote nothing.
    Guard(usize, u32),
    /// Instruction `i` reached its exit and may have changed code: the next
    /// pc; the engine checks the trace before going on.
    Check(usize, u64),
    /// Instruction `i` calls an intrinsic the host does not know; it wrote
    /// no register.
    Error(usize),
    /// A memory access of instruction `i` faulted; it wrote no register.
    Fault(usize, Fault),
}

/// A trace as host code.
pub trait Native: Send + Sync {
    /// Runs the trace from its first instruction on `regs` (one slot per
    /// register), with `epoch0` the code write counter at which the trace
    /// was found current.
    fn run(&self, regs: &mut [u128], host: &mut dyn Host, epoch0: u64) -> NativeExit;
}

/// Makes host code of traces (the compiled tier).
pub trait Compiler: Send + Sync {
    /// The trace of `blocks` as host code, or `None` when it uses an
    /// operation the compiler does not take.
    fn compile(&self, blocks: &[Block]) -> Option<Box<dyn Native>>;
}

/// How execution reached an address.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Via {
    /// A call, which returns to the address given.
    Call,
    /// A return.
    Return,
    /// Anything else: a jump, a branch, the instruction after a trap.
    Jump,
}

/// One decoded instruction.
#[derive(Clone, Debug)]
struct Insn {
    block: Block,
    /// The raw unit for slow paths: the first bytes, little-endian.
    raw: u64,
    /// The block may write memory (a store, an atomic, an intrinsic).
    writes: bool,
}

/// What ends a trace that does not end in a transfer.
#[derive(Clone, Debug)]
enum End {
    /// The next instruction is outside the trace (a transfer, a page end,
    /// the length cap).
    Open,
    /// The next instruction cannot run.
    Stop(u64, Stop),
}

struct Trace {
    /// The address it starts at.
    start: u64,
    /// Each code page the trace's bytes came from, with its generation (a
    /// trace found unchanged records the new one).
    pages: Vec<(u64, AtomicU32)>,
    /// Whether a page is checked: the bytes are compared at each entry.
    checked: bool,
    /// The bytes it was decoded from: runs of contiguous instructions, each
    /// at its address (a region follows direct transfers, so it may hold
    /// several).
    bytes: Vec<(u64, Vec<u8>)>,
    insns: Vec<Insn>,
    end: End,
    /// The trace as host code.
    native: Option<Box<dyn Native>>,
    /// Entries into the trace while profiling.
    entries: AtomicU64,
    /// Instructions run in the trace as host code.
    ran: AtomicU64,
    /// Nanoseconds its compile took.
    compile_ns: Option<u64>,
}

/// One trace in an engine's profile ([`Engine::profile`]).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct TraceProfile {
    /// The start address.
    pub pc: u64,
    /// Instructions in the trace.
    pub insns: usize,
    /// Entries into it.
    pub entries: u64,
    /// Instructions run in it as host code.
    pub ran: u64,
    /// Nanoseconds its compile took, if compilation was attempted.
    pub compile_ns: Option<u64>,
    /// Whether it has host code.
    pub compiled: bool,
    /// Whether a later decode at the same address replaced it.
    pub replaced: bool,
    /// The bytes it was decoded from, its runs of contiguous instructions
    /// one after another.
    pub bytes: Vec<u8>,
    /// How many such runs (1 for straight-line code).
    pub spans: usize,
}

/// Counters of an engine.
#[derive(Debug, Default)]
pub struct Stats {
    /// Traces decoded.
    pub traces: AtomicU64,
    /// Instructions run.
    pub insns: AtomicU64,
    /// Runs of the engine.
    pub entries: AtomicU64,
    /// Cached traces found stale.
    pub stale: AtomicU64,
    /// Traces compiled to host code.
    pub compiled: AtomicU64,
    /// Traces the compiler did not take.
    pub uncompiled: AtomicU64,
    /// Instructions run as host code.
    pub native_insns: AtomicU64,
    /// Stale traces kept because their bytes had not changed.
    pub kept: AtomicU64,
}

/// The run-time code engine of one CPU.
pub struct Engine {
    dec: Box<dyn Decoder>,
    compiler: Option<Box<dyn Compiler>>,
    cache: Mutex<HashMap<u64, Arc<Trace>>>,
    /// Every trace decoded, when profiling ([`Engine::with_profile`]).
    all: Option<Mutex<Vec<Arc<Trace>>>>,
    /// The counters.
    pub stats: Stats,
}

fn raw_of(bytes: &[u8]) -> u64 {
    let mut b = [0u8; 8];
    let n = bytes.len().min(8);
    b[..n].copy_from_slice(&bytes[..n]);
    u64::from_le_bytes(b)
}

fn may_write(block: &Block) -> bool {
    block.insts.iter().any(|i| {
        matches!(
            i.op,
            Op::Store { .. } | Op::StoreExclusive { .. } | Op::IoStore { .. } | Op::Intrinsic(_)
        )
    })
}

fn is_guard(block: &Block, code: u32) -> bool {
    block
        .insts
        .iter()
        .any(|i| matches!(i.op, Op::Guard(_, c) if c == code))
}

impl Engine {
    /// An engine over `dec`.
    pub fn new(dec: Box<dyn Decoder>) -> Engine {
        Engine {
            dec,
            compiler: None,
            cache: Mutex::new(HashMap::new()),
            all: None,
            stats: Stats::default(),
        }
    }

    /// The engine with a compiled tier: every trace is compiled when it is
    /// decoded.
    pub fn with_compiler(mut self, compiler: Box<dyn Compiler>) -> Engine {
        self.compiler = Some(compiler);
        self
    }

    /// The engine keeping every trace it decodes for [`Engine::profile`].
    pub fn with_profile(mut self) -> Engine {
        self.all = Some(Mutex::new(Vec::new()));
        self
    }

    /// Every trace decoded with its counts, in decode order; empty unless
    /// the engine was made [`Engine::with_profile`].
    pub fn profile(&self) -> Vec<TraceProfile> {
        let Some(all) = &self.all else {
            return Vec::new();
        };
        let all = all
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        let live = self
            .cache
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        Self::snapshot(&all, &live)
    }

    /// Avoids waiting for locks held by stopped threads during process shutdown.
    pub fn try_profile(&self) -> Option<Vec<TraceProfile>> {
        let all = self.all.as_ref()?.try_lock().ok()?;
        let live = self.cache.try_lock().ok()?;
        Some(Self::snapshot(&all, &live))
    }

    fn snapshot(all: &[Arc<Trace>], live: &HashMap<u64, Arc<Trace>>) -> Vec<TraceProfile> {
        all.iter()
            .map(|t| TraceProfile {
                pc: t.start,
                insns: t.insns.len(),
                entries: t.entries.load(Ordering::Relaxed),
                ran: t.ran.load(Ordering::Relaxed),
                compile_ns: t.compile_ns,
                compiled: t.native.is_some(),
                bytes: t
                    .bytes
                    .iter()
                    .flat_map(|(_, b)| b.iter().copied())
                    .collect(),
                spans: t.bytes.len(),
                replaced: !live.get(&t.start).is_some_and(|l| Arc::ptr_eq(l, t)),
            })
            .collect()
    }

    /// The number of register slots.
    pub fn slots(&self) -> usize {
        self.dec.regs().len()
    }

    fn page_of(host: &dyn Host, a: u64) -> u64 {
        a & !(host.page_size() - 1)
    }

    /// Reads the bytes of the instruction at `pc`: up to the longest
    /// instruction, fewer where the memory after the page cannot be fetched.
    /// Watches every page read and records it in `pages`.
    fn fetch(
        &self,
        host: &mut dyn Host,
        pc: u64,
        pages: &mut Vec<(u64, u32)>,
    ) -> Result<Vec<u8>, Fault> {
        let ps = host.page_size();
        let max = self.dec.max_len() as u64;
        let first = Self::page_of(host, pc);
        let in_page = (first + ps - pc).min(max);
        let mut spans = vec![(pc, in_page)];
        if in_page < max {
            spans.push((first + ps, max - in_page));
        }
        let mut out = Vec::with_capacity(max as usize);
        for (k, (a, n)) in spans.into_iter().enumerate() {
            let p = Self::page_of(host, a);
            if k > 0 && !host.page(p).runs_here() {
                break;
            }
            if !pages.iter().any(|(q, _)| *q == p) {
                host.watch(p);
                pages.push((p, host.page(p).generation));
            }
            let mut buf = vec![0u8; n as usize];
            match host.fetch(a, &mut buf) {
                Ok(()) => out.extend_from_slice(&buf),
                Err(f) if k == 0 => return Err(f),
                Err(_) => break,
            }
        }
        Ok(out)
    }

    fn decode(&self, host: &mut dyn Host, start: u64) -> Trace {
        self.stats.traces.fetch_add(1, Ordering::Relaxed);
        let mut pages = Vec::new();
        let mut insns = Vec::new();
        let mut pc = start;
        let mut kept: Vec<(u64, Vec<u8>)> = Vec::new();
        let start_page = Self::page_of(host, start);
        // Whether the next instruction is reached by a direct transfer, not
        // by falling through: a region does not stop for its bytes.
        let mut followed = false;
        let end = loop {
            let mut pg = pages.clone();
            let bytes = match self.fetch(host, pc, &mut pg) {
                Ok(b) => b,
                Err(_) if followed => break End::Open,
                Err(f) => {
                    pages = pg;
                    break End::Stop(pc, Stop::Fault(f));
                }
            };
            let decoded = self
                .dec
                .lift(&bytes, pc)
                .map_err(|e| {
                    if bytes.len() < self.dec.max_len() {
                        Stop::Fault(Fault {
                            addr: pc + bytes.len() as u64,
                            size: 1,
                            write: false,
                        })
                    } else {
                        Stop::Undefined {
                            insn: e.insn,
                            message: e.message,
                        }
                    }
                })
                .and_then(|block| {
                    block.verify().map_err(|e| Stop::Invalid(e.to_string()))?;
                    Ok(block)
                });
            if followed && decoded.is_err() {
                break End::Open;
            }
            pages = pg;
            // A failed decode has no known length: keep all bytes it saw.
            let n = decoded
                .as_ref()
                .map_or(bytes.len(), |b| (b.len.max(1) as usize).min(bytes.len()));
            match kept.last_mut() {
                Some((at, k)) if *at + k.len() as u64 == pc => k.extend_from_slice(&bytes[..n]),
                _ => kept.push((pc, bytes[..n].to_vec())),
            }
            let block = match decoded {
                Ok(block) => block,
                Err(why) => break End::Stop(pc, why),
            };
            let len = u64::from(block.len.max(1));
            let next = pc + len;
            let follow = Self::follow(&block);
            let writes = may_write(&block);
            insns.push(Insn {
                raw: raw_of(&bytes),
                block,
                writes,
            });
            let Some(to) = follow else {
                break End::Open;
            };
            // A region stays on its first page, holds each address once (no
            // loops inside: a back edge goes through the engine, which
            // takes its safe points there) and is capped.
            if insns.len() >= TRACE_INSNS
                || Self::page_of(host, to) != start_page
                || insns.iter().any(|i| i.block.pc == to)
                || (to != next && (host.leaves_at(to) || !host.page(to).runs_here()))
            {
                break End::Open;
            }
            followed = to != next;
            pc = to;
        };
        let checked =
            matches!(end, End::Stop(..)) || pages.iter().any(|(p, _)| host.page(*p).checked);
        let mut compile_ns = None;
        let native = match &self.compiler {
            Some(c) if !insns.is_empty() && host.compiles() => {
                let blocks: Vec<Block> = insns.iter().map(|i| i.block.clone()).collect();
                let t0 = self.all.as_ref().map(|_| std::time::Instant::now());
                let n = c.compile(&blocks);
                compile_ns = t0.map(|t| u64::try_from(t.elapsed().as_nanos()).unwrap_or(u64::MAX));
                let counter = if n.is_some() {
                    &self.stats.compiled
                } else {
                    &self.stats.uncompiled
                };
                counter.fetch_add(1, Ordering::Relaxed);
                n
            }
            _ => None,
        };
        Trace {
            pages: pages
                .into_iter()
                .map(|(p, g)| (p, AtomicU32::new(g)))
                .collect(),
            checked,
            start,
            bytes: kept,
            insns,
            end,
            native,
            entries: AtomicU64::new(0),
            ran: AtomicU64::new(0),
            compile_ns,
        }
    }

    /// Whether `t` still holds the code at its pages.
    fn current(host: &mut dyn Host, t: &Trace) -> bool {
        // Bytes we could not fetch may become readable without any change to
        // the observed bytes or pages (e.g. a newly mapped following page).
        if matches!(t.end, End::Stop(_, Stop::Fault(_))) {
            return false;
        }
        for (p, g) in &t.pages {
            let page = host.page(*p);
            if page.generation != g.load(Ordering::Acquire)
                || !page.runs_here()
                || (page.checked && !t.checked)
            {
                return false;
            }
        }
        !t.checked || Self::same_bytes(host, t)
    }

    /// Whether the memory at the trace's addresses holds its bytes.
    fn same_bytes(host: &mut dyn Host, t: &Trace) -> bool {
        t.bytes.iter().all(|(at, bytes)| {
            let mut now = vec![0u8; bytes.len()];
            host.fetch(*at, &mut now).is_ok() && now == *bytes
        })
    }

    /// Where a region goes on after `b`: the fall-through, the target of a
    /// direct jump or call, or
    /// the not-taken side of a conditional branch; `None` when it ends
    /// (a computed transfer, a return, a trap).
    fn follow(b: &Block) -> Option<u64> {
        match (b.exit.flow, b.exit.next) {
            (Flow::Jump | Flow::Call { .. }, Next::Const(t)) => Some(t),
            (Flow::Jump, Next::Select { not_taken, .. }) => Some(not_taken),
            _ => None,
        }
    }

    /// Whether a stale `t` still holds its bytes (a write elsewhere on its
    /// pages moved their generations). Its pages are watched again, then
    /// their generations read, then its bytes compared, the order of
    /// [`Engine::decode`], so a write after the compare moves them again.
    fn revalidate(host: &mut dyn Host, t: &Trace) -> bool {
        if matches!(t.end, End::Stop(_, Stop::Fault(_))) {
            return false;
        }
        let mut now = Vec::with_capacity(t.pages.len());
        for (p, _) in &t.pages {
            if !host.page(*p).runs_here() {
                return false;
            }
            host.watch(*p);
            let page = host.page(*p);
            if !page.runs_here() || (page.checked && !t.checked) {
                return false;
            }
            now.push(page.generation);
        }
        if !Self::same_bytes(host, t) {
            return false;
        }
        for ((_, g), n) in t.pages.iter().zip(now) {
            g.store(n, Ordering::Release);
        }
        true
    }

    fn trace(&self, host: &mut dyn Host, pc: u64) -> Arc<Trace> {
        let cached = self.cache.lock().ok().and_then(|c| c.get(&pc).cloned());
        if let Some(t) = cached {
            if Self::current(host, &t) {
                return t;
            }
            self.stats.stale.fetch_add(1, Ordering::Relaxed);
            if Self::revalidate(host, &t) {
                self.stats.kept.fetch_add(1, Ordering::Relaxed);
                return t;
            }
        }
        let t = Arc::new(self.decode(host, pc));
        if let Ok(mut c) = self.cache.lock() {
            c.insert(pc, t.clone());
        }
        if let Some(all) = &self.all {
            all.lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner)
                .push(t.clone());
        }
        t
    }

    /// Runs the code at `pc` until execution leaves the engine. The context
    /// is loaded at the start and stored at every exit.
    pub fn run(&self, host: &mut dyn Host, pc: u64) -> Exit {
        self.stats.entries.fetch_add(1, Ordering::Relaxed);
        let mut st = State::new(self.slots());
        host.load(&mut st.regs);
        let mut pc = pc;
        let mut via = Via::Jump;
        loop {
            if host.leaves_at(pc) && host.direct() && via != Via::Return {
                host.store(&st.regs);
                let Some(back) = host.call(pc) else {
                    return Exit::Pending;
                };
                host.load(&mut st.regs);
                via = if via == Via::Call {
                    Via::Jump
                } else {
                    Via::Return
                };
                pc = back;
                continue;
            }
            let page = host.page(pc);
            let back_to_lifted = via == Via::Return && page.kind == Kind::File && host.direct();
            if back_to_lifted || host.leaves_at(pc) || !page.runs_here() {
                host.store(&st.regs);
                return Exit::At(pc);
            }
            if host.due() {
                host.store(&st.regs);
                if host.poll(pc) == Step::Leave {
                    return Exit::Pending;
                }
                host.load(&mut st.regs);
            }
            let epoch0 = host.code_epoch();
            let t = self.trace(host, pc);
            if self.all.is_some() {
                t.entries.fetch_add(1, Ordering::Relaxed);
            }
            if let Some(native) = t.native.as_ref().filter(|_| host.compiles()) {
                match self.run_native(
                    host,
                    &t,
                    native.as_ref(),
                    epoch0,
                    &mut st,
                    (&mut pc, &mut via),
                ) {
                    Some(true) => continue,
                    Some(false) => {}
                    None => return Exit::Pending,
                }
                if let End::Stop(at, why) = &t.end {
                    host.store(&st.regs);
                    host.stop(*at, why);
                    return Exit::Pending;
                }
                continue;
            }
            let mut left_trace = false;
            for (i, insn) in t.insns.iter().enumerate() {
                let b = &insn.block;
                let out = {
                    let (mem, intr) = host.parts();
                    interp::run_verified(b, &mut st, mem, intr, &mut NoDevices)
                };
                self.stats.insns.fetch_add(1, Ordering::Relaxed);
                let mut check = insn.writes || matches!(b.exit.flow, Flow::Trap(_));
                let next = match out {
                    Ok(o) => match o.flow {
                        Flow::Trap(code) if o.next == b.pc && is_guard(b, code) => {
                            host.store(&st.regs);
                            if host.slow(code, b.pc, insn.raw) == Step::Leave {
                                return Exit::Pending;
                            }
                            host.load(&mut st.regs);
                            check = true;
                            b.pc + u64::from(b.len)
                        }
                        Flow::Trap(code) => {
                            host.store(&st.regs);
                            if host.trap(code, b.pc, o.next) == Step::Leave {
                                return Exit::Pending;
                            }
                            host.load(&mut st.regs);
                            o.next
                        }
                        _ => o.next,
                    },
                    Err(e) => {
                        let why = match e {
                            interp::Error::Fault(f) => Stop::Fault(f),
                            interp::Error::UnknownIntrinsic(n) => Stop::Unsupported(n),
                            other => Stop::Invalid(other.to_string()),
                        };
                        host.store(&st.regs);
                        host.stop(b.pc, &why);
                        return Exit::Pending;
                    }
                };
                pc = next;
                via = match b.exit.flow {
                    Flow::Call { .. } => Via::Call,
                    Flow::Return => Via::Return,
                    _ => Via::Jump,
                };
                let flowed = !Self::goes_on(&t, i, next);
                if flowed || (check && !Self::current(host, &t)) {
                    left_trace = true;
                    break;
                }
            }
            if left_trace {
                continue;
            }
            if let End::Stop(at, why) = &t.end {
                host.store(&st.regs);
                host.stop(*at, why);
                return Exit::Pending;
            }
        }
    }
}

impl Engine {
    /// Runs trace `t` compiled from its first instruction, with the steps of
    /// the interpreter's loop: `Some(true)` when execution left the trace
    /// (at `pc`), `Some(false)` when it ran to its end, `None` when the
    /// engine leaves with a pending record.
    fn run_native(
        &self,
        host: &mut dyn Host,
        t: &Trace,
        native: &dyn Native,
        epoch0: u64,
        st: &mut State,
        (pc, via): (&mut u64, &mut Via),
    ) -> Option<bool> {
        {
            let exit = native.run(&mut st.regs, host, epoch0);
            let retired = match exit {
                NativeExit::End(k, _) | NativeExit::Check(k, _) => k + 1,
                NativeExit::Guard(k, _) | NativeExit::Error(k) | NativeExit::Fault(k, _) => k,
            };
            self.count(t, retired);
            let (k, next, mut check) = match exit {
                NativeExit::End(k, next) => (k, next, false),
                NativeExit::Check(k, next) => (k, next, true),
                NativeExit::Guard(k, code) => {
                    let insn = &t.insns[k];
                    let b = &insn.block;
                    host.store(&st.regs);
                    if host.slow(code, b.pc, insn.raw) == Step::Leave {
                        return None;
                    }
                    host.load(&mut st.regs);
                    (k, b.pc + u64::from(b.len), true)
                }
                NativeExit::Error(k) => {
                    let b = &t.insns[k].block;
                    let name = b
                        .insts
                        .iter()
                        .find_map(|i| match &i.op {
                            Op::Intrinsic(c) => Some(c.name),
                            _ => None,
                        })
                        .unwrap_or("?");
                    host.store(&st.regs);
                    host.stop(b.pc, &Stop::Unsupported(name));
                    return None;
                }
                NativeExit::Fault(k, f) => {
                    host.store(&st.regs);
                    host.stop(t.insns[k].block.pc, &Stop::Fault(f));
                    return None;
                }
            };
            let b = &t.insns[k].block;
            if let (Flow::Trap(code), NativeExit::End(..) | NativeExit::Check(..)) =
                (b.exit.flow, &exit)
            {
                host.store(&st.regs);
                if host.trap(code, b.pc, next) == Step::Leave {
                    return None;
                }
                host.load(&mut st.regs);
                check = true;
            }
            *pc = next;
            *via = match b.exit.flow {
                Flow::Call { .. } => Via::Call,
                Flow::Return => Via::Return,
                _ => Via::Jump,
            };
            if !Self::goes_on(t, k, next) {
                return Some(true);
            }
            // A side exit commits its register snapshot; redispatch from
            // the next PC rather than entering compiled code inside a region.
            if k + 1 < t.insns.len() || (check && !Self::current(host, t)) {
                return Some(true);
            }
            Some(false)
        }
    }

    /// Whether execution after instruction `k` of `t`, going on at `next`,
    /// stays in the trace: the next instruction is there. The last one's
    /// next is the trace's open end.
    fn goes_on(t: &Trace, k: usize, next: u64) -> bool {
        t.insns
            .get(k + 1)
            .map_or(k + 1 == t.insns.len() && Self::falls_off(t, k, next), |i| {
                i.block.pc == next
            })
    }

    /// Whether `next` is where the last instruction of `t` falls through
    /// to (the open end of a straight run), as before regions.
    fn falls_off(t: &Trace, k: usize, next: u64) -> bool {
        let b = &t.insns[k].block;
        next == b.pc + u64::from(b.len)
    }

    fn count(&self, t: &Trace, n: usize) {
        if self.all.is_some() {
            t.ran.fetch_add(n as u64, Ordering::Relaxed);
        }
        self.stats.insns.fetch_add(n as u64, Ordering::Relaxed);
        self.stats
            .native_insns
            .fetch_add(n as u64, Ordering::Relaxed);
    }
}

#[cfg(test)]
mod tests;
