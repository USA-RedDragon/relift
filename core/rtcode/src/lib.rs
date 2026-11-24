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

pub mod glue;

use std::collections::HashMap;
use std::sync::atomic::{AtomicU64, Ordering};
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

#[derive(Clone, Debug)]
struct Trace {
    /// Each code page the trace's bytes came from, with its generation.
    pages: Vec<(u64, u32)>,
    /// The bytes, for traces from checked pages.
    bytes: Option<(u64, Vec<u8>)>,
    insns: Vec<Insn>,
    end: End,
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
}

/// The run-time code engine of one CPU.
pub struct Engine {
    dec: Box<dyn Decoder>,
    cache: Mutex<HashMap<u64, Arc<Trace>>>,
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
            cache: Mutex::new(HashMap::new()),
            stats: Stats::default(),
        }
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
        let mut checked = false;
        let mut kept = Vec::new();
        let start_page = Self::page_of(host, start);
        let end = loop {
            let bytes = match self.fetch(host, pc, &mut pages) {
                Ok(b) => b,
                Err(f) => break End::Stop(pc, Stop::Fault(f)),
            };
            let block = match self.dec.lift(&bytes, pc) {
                Ok(b) => b,
                Err(_) if bytes.len() < self.dec.max_len() => {
                    let at = pc + bytes.len() as u64;
                    break End::Stop(
                        pc,
                        Stop::Fault(Fault {
                            addr: at,
                            size: 1,
                            write: false,
                        }),
                    );
                }
                Err(e) => {
                    break End::Stop(
                        pc,
                        Stop::Undefined {
                            insn: e.insn,
                            message: e.message,
                        },
                    );
                }
            };
            if let Err(e) = block.verify() {
                break End::Stop(pc, Stop::Invalid(e.to_string()));
            }
            let len = u64::from(block.len.max(1));
            for (p, _) in &pages {
                checked |= host.page(*p).checked;
            }
            kept.extend_from_slice(&bytes[..(len as usize).min(bytes.len())]);
            let next = pc + len;
            let straight = block.exit.flow == Flow::Jump && block.exit.next == Next::Const(next);
            let writes = may_write(&block);
            insns.push(Insn {
                raw: raw_of(&bytes),
                block,
                writes,
            });
            pc = next;
            if !straight || insns.len() >= TRACE_INSNS || Self::page_of(host, next) != start_page {
                break End::Open;
            }
        };
        Trace {
            pages,
            bytes: checked.then_some((start, kept)),
            insns,
            end,
        }
    }

    /// Whether `t` still holds the code at its pages.
    fn current(host: &mut dyn Host, t: &Trace) -> bool {
        for (p, g) in &t.pages {
            let page = host.page(*p);
            if page.generation != *g || !page.runs_here() {
                return false;
            }
        }
        if let Some((at, bytes)) = &t.bytes {
            let mut now = vec![0u8; bytes.len()];
            if host.fetch(*at, &mut now).is_err() || now != *bytes {
                return false;
            }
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
        }
        let t = Arc::new(self.decode(host, pc));
        if let Ok(mut c) = self.cache.lock() {
            c.insert(pc, t.clone());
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
            let t = self.trace(host, pc);
            let mut left_trace = false;
            for insn in &t.insns {
                let b = &insn.block;
                let out = {
                    let (mem, intr) = host.parts();
                    interp::run_verified(b, &mut st, mem, intr, &mut NoDevices)
                };
                self.stats.insns.fetch_add(1, Ordering::Relaxed);
                let next = match out {
                    Ok(o) => match o.flow {
                        Flow::Trap(code) if o.next == b.pc && is_guard(b, code) => {
                            host.store(&st.regs);
                            if host.slow(code, b.pc, insn.raw) == Step::Leave {
                                return Exit::Pending;
                            }
                            host.load(&mut st.regs);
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
                let flowed = next != b.pc + u64::from(b.len);
                if flowed
                    || ((insn.writes || matches!(b.exit.flow, Flow::Trap(_)))
                        && !Self::current(host, &t))
                {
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

#[cfg(test)]
mod tests;
