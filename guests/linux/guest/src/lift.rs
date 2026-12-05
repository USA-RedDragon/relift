//! A program's code lifted and emitted as one unit.

use std::collections::{BTreeMap, BTreeSet};

use relift_analyze::{Insn, discover};
use relift_cpu_arm64::frontend::Arm64;
use relift_emit::{File, Options};
use relift_guest::{Frontend, LiftFailure, Root, RootKind};
use relift_ir::{Flow, Next, Op};

use crate::cpu::{self, Arch};
use crate::program::{self, Placed};

/// The C symbol of the unit of module `index`.
pub fn unit_symbol(index: usize) -> String {
    format!("rl_unit_linux_{index}")
}

/// An instruction that did not lift.
#[derive(Clone, Debug)]
pub struct Unlifted {
    /// Where.
    pub at: u64,
    /// Why.
    pub failure: LiftFailure,
}

/// Everything a program lifts to.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The names of the unit's files, in the order the sink took them.
    pub files: Vec<String>,
    /// The functions in the unit.
    pub functions: usize,
    /// The instructions lifted, counted once per function that holds them.
    pub instructions: usize,
    /// The instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
    /// Whether the program was emitted in trampoline mode.
    pub trampoline: bool,
    /// Why trampoline mode was chosen, when it was.
    pub reason: Option<String>,
    /// The hot functions as discovery and the escape analysis left them.
    pub analysis: relift_analyze::Analysis,
    /// The functions the superset roots add, for the cold copy.
    pub superset: relift_analyze::total::Superset,
    /// The program's code and data as the analysis reads them.
    pub module: relift_guest::Module,
    /// The entries inside the unit's functions that its table lists.
    pub inner: std::collections::BTreeSet<u64>,
    /// Whether discovery's outlines came from the cache.
    pub cached: bool,
    /// How many of the unit's functions took their C from the emit store.
    pub reuse: relift_liftcache::Counts,
}

/// How a program is emitted, and where what the analyzer and the emitter
/// made is kept between builds.
#[derive(Clone, Debug, Default)]
pub struct Emit {
    /// Trampoline mode whatever the analysis says.
    pub force_trampoline: bool,
    /// Add the superset of each module for its cold copy.
    pub cold: bool,
    /// The C bytes of one shard (0: [`relift_emit::SHARD_BYTES`]).
    pub shard_bytes: usize,
    /// Where the outlines and the emitted C are kept; none keeps nothing.
    pub cache: Option<relift_liftcache::Dir>,
}

impl Emit {
    /// The C bytes of one shard.
    pub fn shard_bytes(&self) -> usize {
        if self.shard_bytes == 0 {
            relift_emit::SHARD_BYTES
        } else {
            self.shard_bytes
        }
    }

    /// The guest bytes of one shard window: a function that changes moves
    /// only the shard of its window.
    pub fn window(&self) -> u64 {
        (self.shard_bytes() / WINDOW_RATIO).max(1) as u64
    }
}

/// Shard bytes of C per guest byte of a shard window, as the Switch guest
/// takes them.
const WINDOW_RATIO: usize = 64;

/// `__NR_clone` on aarch64.
const NR_CLONE: u128 = 220;

/// `__NR_mmap` and `__NR_mprotect` on aarch64.
const NR_MAP: [u128; 2] = [222, 226];

/// The `PROT_EXEC` bit.
const PROT_EXEC: u128 = 4;

/// The constant `reg` holds at the `svc` at `pc`, set by the straight-line
/// code just before it (at most eight instructions back).
fn constant_before(f: &relift_analyze::Function, pc: u64, reg: relift_ir::Reg) -> Option<u128> {
    for k in 1..=8u64 {
        let Some(Insn::Lifted(p)) = f.insts.get(&pc.wrapping_sub(4 * k)) else {
            break;
        };
        if p.exit.flow != Flow::Jump || p.exit.next != Next::Const(pc.wrapping_sub(4 * (k - 1))) {
            break;
        }
        let set = p.insts.iter().find_map(|i| match i.op {
            Op::Set(r, v) if r == reg => Some(v),
            _ => None,
        });
        if let Some(v) = set {
            let konst = |v: relift_ir::Value| match p.insts[v.index()].op {
                Op::Const(c) => Some(c.get()),
                Op::Ext(_, w) => match p.insts[w.index()].op {
                    Op::Const(c) => Some(c.get()),
                    _ => None,
                },
                _ => None,
            };
            return konst(v);
        }
    }
    None
}

/// The addresses after each `svc #0` whose system call number is the
/// constant `clone`, set by the straight-line code just before it. A thread
/// that `clone` creates starts at the instruction after the `svc`, in the
/// middle of the function that made the call, so that address needs a
/// function of its own (a continuation, like the one after an escaper's
/// inner call).
pub fn clone_continuations(a: &relift_analyze::Analysis) -> BTreeSet<u64> {
    let nr = relift_cpu_arm64::regs::x(8);
    let mut out = BTreeSet::new();
    for f in a.functions.values() {
        for (&pc, i) in &f.insts {
            let Insn::Lifted(b) = i else { continue };
            if b.exit.flow == Flow::Trap(0) && constant_before(f, pc, nr) == Some(NR_CLONE) {
                out.insert(pc + 4);
            }
        }
    }
    out
}

/// The address of an `svc #0` that maps or protects memory with a
/// constant protection that includes `PROT_EXEC`: the program writes the
/// code it runs.
pub fn maps_executable(a: &relift_analyze::Analysis) -> Option<u64> {
    let (nr, prot) = (relift_cpu_arm64::regs::x(8), relift_cpu_arm64::regs::x(2));
    a.functions.values().find_map(|f| {
        f.insts.iter().find_map(|(&pc, i)| {
            let Insn::Lifted(b) = i else { return None };
            let maps = b.exit.flow == Flow::Trap(0)
                && constant_before(f, pc, nr).is_some_and(|n| NR_MAP.contains(&n));
            (maps && constant_before(f, pc, prot).is_some_and(|p| p & PROT_EXEC != 0)).then_some(pc)
        })
    })
}

/// What the Linux guest needs from a CPU's frontend beyond lifting: where
/// system calls start threads and map executable memory (found by reading
/// the lifted code before the trap), and how the emitter reads a raw
/// instruction word. A new CPU plugs in by implementing this for its
/// frontend and adding its [`Arch`] to [`lift_program`].
pub trait Target: Frontend + Sync {
    /// The addresses a thread `clone` creates starts at: the instruction
    /// after each trap whose system call number is the constant `clone`. Such
    /// an address is in the middle of the function that made the call, so
    /// it needs a function of its own (a continuation).
    fn clone_continuations(&self, a: &relift_analyze::Analysis) -> BTreeSet<u64>;

    /// The address of a trap that maps or protects memory with a constant
    /// protection that includes `PROT_EXEC`: the program writes the code it
    /// runs.
    fn maps_executable(&self, a: &relift_analyze::Analysis) -> Option<u64>;

    /// The raw instruction word the emitter records for the instruction at
    /// `pc` (0 when unreadable).
    fn raw(&self, module: &relift_guest::Module, pc: u64) -> u64;
}

impl Target for Arm64 {
    fn clone_continuations(&self, a: &relift_analyze::Analysis) -> BTreeSet<u64> {
        clone_continuations(a)
    }

    fn maps_executable(&self, a: &relift_analyze::Analysis) -> Option<u64> {
        maps_executable(a)
    }

    fn raw(&self, module: &relift_guest::Module, pc: u64) -> u64 {
        module.bytes_at(pc).and_then(|b| b.get(..4)).map_or(0, |w| {
            u64::from(u32::from_le_bytes([w[0], w[1], w[2], w[3]]))
        })
    }
}

/// How many straight-line instructions back the walk for a register's
/// constant goes: musl's x86-64 `__clone` sets `eax` ten instructions before
/// its `syscall`.
const X86_CONST_WALK: usize = 32;

/// The constant `reg` holds at the trap at `pc` on x86, set by the
/// straight-line instructions that fall into it ([`X86_CONST_WALK`] back):
/// instructions have no fixed size, so the walk goes by each block's successor.
fn x86_constant_before(f: &relift_analyze::Function, pc: u64, reg: relift_ir::Reg) -> Option<u128> {
    let mut chain = Vec::new();
    let mut at = pc;
    for _ in 0..X86_CONST_WALK {
        let Some((&prev, Insn::Lifted(p))) = f.insts.iter().find(|(_, i)| {
            matches!(i, Insn::Lifted(b) if b.exit.flow == Flow::Jump && b.exit.next == Next::Const(at))
        }) else {
            break;
        };
        chain.push(&**p);
        at = prev;
    }
    x86_constant_in(&chain, reg)
}

/// The constant `reg` holds after the blocks of `chain` (nearest first)
/// ran in sequence, through the arithmetic a partial-register write is made
/// of (`xor eax, eax` then `mov al, 56` is 56).
fn x86_constant_in(chain: &[&relift_ir::Block], reg: relift_ir::Reg) -> Option<u128> {
    let (block, older) = chain.split_first()?;
    let Some(v) = block.insts.iter().rev().find_map(|i| match i.op {
        Op::Set(r, v) if r == reg => Some(v),
        _ => None,
    }) else {
        return x86_constant_in(older, reg);
    };
    x86_eval(block, v, &|r| {
        (r == reg).then(|| x86_constant_in(older, reg)).flatten()
    })
}

/// Whether `a` and `b` are the same expression of the registers the block
/// reads (`xor eax, eax` xors two reads of `eax`).
fn x86_same(block: &relift_ir::Block, a: relift_ir::Value, b: relift_ir::Value) -> bool {
    if a == b {
        return true;
    }
    let (Some(x), Some(y)) = (block.insts.get(a.index()), block.insts.get(b.index())) else {
        return false;
    };
    if x.width != y.width {
        return false;
    }
    match (&x.op, &y.op) {
        (Op::Get(p), Op::Get(q)) => p == q,
        (Op::Const(p), Op::Const(q)) => p == q,
        (Op::Extract(p, i), Op::Extract(q, j)) => i == j && x86_same(block, *p, *q),
        (Op::Ext(k, p), Op::Ext(l, q)) => k == l && x86_same(block, *p, *q),
        _ => false,
    }
}

/// The value of `v` in `block` when it is a constant, given the constants of
/// the registers the block reads.
fn x86_eval(
    block: &relift_ir::Block,
    v: relift_ir::Value,
    get: &dyn Fn(relift_ir::Reg) -> Option<u128>,
) -> Option<u128> {
    use relift_ir::{BinOp, ExtKind};
    let i = block.insts.get(v.index())?;
    let width = i.width?;
    let sub = |x| x86_eval(block, x, get);
    let out = match i.op {
        Op::Const(c) => c.get(),
        Op::Get(r) => get(r)?,
        Op::Ext(ExtKind::Zero, a) => sub(a)?,
        Op::Extract(a, lo) => sub(a)? >> lo,
        Op::Concat(h, l) => {
            let lw = block.width_of(l)?.bits();
            sub(h)?.checked_shl(lw)? | sub(l)?
        }
        Op::Bin(BinOp::Xor | BinOp::Sub, a, b) if x86_same(block, a, b) => 0,
        Op::Bin(op, a, b) => {
            let (a, b) = (sub(a)?, sub(b)?);
            match op {
                BinOp::And => a & b,
                BinOp::Or => a | b,
                BinOp::Xor => a ^ b,
                BinOp::Add => a.wrapping_add(b),
                BinOp::Sub => a.wrapping_sub(b),
                _ => return None,
            }
        }
        _ => return None,
    };
    Some(out & width.mask())
}

/// `__NR_clone` on i386.
const X86_NR_CLONE: u128 = 120;

/// `__NR_mmap2` and `__NR_mprotect` on i386.
const X86_NR_MAP: [u128; 2] = [192, 125];

impl Target for relift_cpu_x86::X86 {
    fn clone_continuations(&self, a: &relift_analyze::Analysis) -> BTreeSet<u64> {
        let mut out = BTreeSet::new();
        for f in a.functions.values() {
            for (&pc, i) in &f.insts {
                let Insn::Lifted(b) = i else { continue };
                if b.exit.flow == Flow::Trap(relift_cpu_x86::lift::TRAP_INT80)
                    && x86_constant_before(f, pc, relift_cpu_x86::regs::EAX) == Some(X86_NR_CLONE)
                    && let Next::Const(after) = b.exit.next
                {
                    out.insert(after);
                }
            }
        }
        out
    }

    fn maps_executable(&self, a: &relift_analyze::Analysis) -> Option<u64> {
        use relift_cpu_x86::regs::{EAX, EDX};
        a.functions.values().find_map(|f| {
            f.insts.iter().find_map(|(&pc, i)| {
                let Insn::Lifted(b) = i else { return None };
                let maps = b.exit.flow == Flow::Trap(relift_cpu_x86::lift::TRAP_INT80)
                    && x86_constant_before(f, pc, EAX).is_some_and(|n| X86_NR_MAP.contains(&n));
                (maps && x86_constant_before(f, pc, EDX).is_some_and(|p| p & PROT_EXEC != 0))
                    .then_some(pc)
            })
        })
    }

    fn raw(&self, module: &relift_guest::Module, pc: u64) -> u64 {
        module.bytes_at(pc).map_or(0, |b| {
            let mut w = [0u8; 8];
            let n = b.len().min(8);
            w[..n].copy_from_slice(&b[..n]);
            u64::from_be_bytes(w)
        })
    }
}

/// `__NR_clone` on x86-64.
const X64_NR_CLONE: u128 = 56;

/// `__NR_mmap` and `__NR_mprotect` on x86-64.
const X64_NR_MAP: [u128; 2] = [9, 10];

impl Target for relift_cpu_x86::X64 {
    fn clone_continuations(&self, a: &relift_analyze::Analysis) -> BTreeSet<u64> {
        use relift_cpu_x86::regs64::RAX;
        let mut out = BTreeSet::new();
        for f in a.functions.values() {
            for (&pc, i) in &f.insts {
                let Insn::Lifted(b) = i else { continue };
                if b.exit.flow == Flow::Trap(relift_cpu_x86::lift::TRAP_SYSCALL)
                    && x86_constant_before(f, pc, RAX) == Some(X64_NR_CLONE)
                    && let Next::Const(after) = b.exit.next
                {
                    out.insert(after);
                }
            }
        }
        out
    }

    fn maps_executable(&self, a: &relift_analyze::Analysis) -> Option<u64> {
        use relift_cpu_x86::regs64::{RAX, RDX};
        a.functions.values().find_map(|f| {
            f.insts.iter().find_map(|(&pc, i)| {
                let Insn::Lifted(b) = i else { return None };
                let maps = b.exit.flow == Flow::Trap(relift_cpu_x86::lift::TRAP_SYSCALL)
                    && x86_constant_before(f, pc, RAX).is_some_and(|n| X64_NR_MAP.contains(&n));
                (maps && x86_constant_before(f, pc, RDX).is_some_and(|p| p & PROT_EXEC != 0))
                    .then_some(pc)
            })
        })
    }

    fn raw(&self, module: &relift_guest::Module, pc: u64) -> u64 {
        module.bytes_at(pc).map_or(0, |b| {
            let mut w = [0u8; 8];
            let n = b.len().min(8);
            w[..n].copy_from_slice(&b[..n]);
            u64::from_be_bytes(w)
        })
    }
}

/// `__NR_clone` on 32-bit PowerPC.
const PPC_NR_CLONE: u128 = 120;

/// `__NR_mmap`, `__NR_mmap2` and `__NR_mprotect` on 32-bit PowerPC.
const PPC_NR_MAP: [u128; 3] = [90, 192, 125];

/// The `sc` traps of the PowerPC code of `a` with the constants r0 and
/// `arg` hold before them.
fn ppc_syscalls(
    a: &relift_analyze::Analysis,
    arg: relift_ir::Reg,
) -> Vec<(u64, Option<u128>, Option<u128>)> {
    use relift_cpu_ppc::regs::gpr;
    let mut out = Vec::new();
    for f in a.functions.values() {
        for (&pc, i) in &f.insts {
            let Insn::Lifted(b) = i else { continue };
            if b.exit.flow == Flow::Trap(relift_cpu_ppc::lift::SC_TRAP) {
                out.push((
                    pc,
                    constant_before(f, pc, gpr(0)),
                    constant_before(f, pc, arg),
                ));
            }
        }
    }
    out
}

impl Target for relift_cpu_ppc::Ppc {
    fn clone_continuations(&self, a: &relift_analyze::Analysis) -> BTreeSet<u64> {
        ppc_syscalls(a, relift_cpu_ppc::regs::gpr(0))
            .into_iter()
            .filter(|&(_, nr, _)| nr == Some(PPC_NR_CLONE))
            .map(|(pc, _, _)| pc + 4)
            .collect()
    }

    fn maps_executable(&self, a: &relift_analyze::Analysis) -> Option<u64> {
        ppc_syscalls(a, relift_cpu_ppc::regs::gpr(5))
            .into_iter()
            .find(|&(_, nr, prot)| {
                nr.is_some_and(|n| PPC_NR_MAP.contains(&n))
                    && prot.is_some_and(|p| p & PROT_EXEC != 0)
            })
            .map(|(pc, _, _)| pc)
    }

    fn raw(&self, module: &relift_guest::Module, pc: u64) -> u64 {
        module.bytes_at(pc).and_then(|b| b.get(..4)).map_or(0, |w| {
            u64::from(u32::from_be_bytes([w[0], w[1], w[2], w[3]]))
        })
    }
}

/// Why the program needs trampoline mode (`docs/abi.md` section 5.5), or
/// `None` when direct returns are proven safe: the build forces it, a
/// segment is writable and executable, a system call maps executable memory,
/// or (in any function, the cold copy's superset included) a write of the stack pointer is not relative to the function's entry
/// value ([`relift_analyze::stack`]).
fn mode_reason(
    fe: &impl Target,
    p: &Placed,
    a: &relift_analyze::Analysis,
    force: bool,
) -> Option<String> {
    if force {
        return Some("forced by emit.trampoline".into());
    }
    if p.object
        .segments
        .iter()
        .any(|s| s.perm.write && s.perm.exec)
    {
        return Some("a segment is writable and executable".into());
    }
    if let Some(at) = fe.maps_executable(a) {
        return Some(format!("the system call at {at:#x} maps executable memory"));
    }
    let w = relift_analyze::stack::stack_writes(fe, a);
    w.unproven.first().map(|u| {
        format!(
            "{} of {} stack pointer writes are not relative to the entry value, the first at {:#x} in the function at {:#x}",
            w.unproven.len(),
            w.writes,
            u.at,
            u.function
        )
    })
}

/// Whether `RELIFT_MEASURE_NO_ENTRY_GUARD=1` leaves the entry guard out: a
/// measurement hook for the guard's cost only, never a setting (the guard
/// is what keeps a rewritten function exact, docs/abi.md section 6.1).
fn guard_measured_off() -> bool {
    std::env::var_os("RELIFT_MEASURE_NO_ENTRY_GUARD").is_some_and(|v| v == "1")
}

/// The frontend of the program's CPU `cpu`.
pub fn frontend(cpu: cpu::GuestCpu) -> Arm64 {
    Arm64 { cpu: cpu.cpu() }
}

/// The x86-64 frontend of the x86-64 programs.
pub fn frontend_x64() -> relift_cpu_x86::X64 {
    relift_cpu_x86::X64
}

/// The 32-bit PowerPC frontend of the `ppc` programs: the 750 (Gekko
/// profile) in 32-bit mode.
pub fn frontend_ppc() -> relift_cpu_ppc::Ppc {
    relift_cpu_ppc::Ppc::new(relift_cpu_ppc::Profile::Gekko, false)
}

/// The IA-32 frontend of the i386 programs.
pub fn frontend_i386() -> relift_cpu_x86::X86 {
    relift_cpu_x86::X86
}

/// Discovery of one module, then the escapes found with the other modules
/// in view: each module's analysis, the slots each is bound through and the
/// continuations the analysis added as roots.
struct Found {
    module: relift_guest::Module,
    analysis: relift_analyze::Analysis,
    /// Whether every discovery round's outlines came from the cache.
    cached: bool,
}

/// Lifts every function discovery finds in the modules `placed` of the
/// program, and emits each module as one unit; `image_id` identifies the
/// program to the runtime. The modules are analyzed together for what
/// crosses between them: a `setjmp` of one library makes the code after its
/// call in another a resume point. `force_trampoline` makes the program use
/// trampoline mode whatever the analysis says; one module that needs it puts
/// them all in it. `cold` adds the superset of each module for its cold copy.
/// Each emitted file goes to `sink` with the index of its module as soon as
/// it is complete, so no module's C is held. With a cache, an unchanged
/// module is not outlined again and an unchanged function not emitted again.
///
/// # Errors
///
/// The cache cannot be written.
pub fn lift_program(
    placed: &[Placed],
    (arch, cpu): (Arch, cpu::GuestCpu),
    image_id: [u8; 32],
    emit: &Emit,
    sink: &Sink<'_>,
) -> Result<Vec<Lifted>, String> {
    match arch {
        Arch::Aarch64 => lift_with(&frontend(cpu), placed, image_id, emit, sink),
        Arch::I386 => lift_with(&relift_cpu_x86::X86, placed, image_id, emit, sink),
        Arch::X64 => lift_with(&relift_cpu_x86::X64, placed, image_id, emit, sink),
        Arch::Ppc => lift_with(&frontend_ppc(), placed, image_id, emit, sink),
    }
}

/// [`relift_analyze::discover`] of module `i` at discovery round `round`,
/// through the cache of `emit` when it has one. Gives whether it came from
/// the cache.
fn discover_cached(
    fe: &(dyn Frontend + Sync),
    module: &relift_guest::Module,
    (i, round): (usize, usize),
    emit: &Emit,
) -> Result<(relift_analyze::Analysis, bool), String> {
    match &emit.cache {
        Some(c) => relift_liftcache::outlines::discover(fe, module, &c.tool, &c.outlines(i, round))
            .map_err(|e| format!("{}: {e}", c.outlines(i, round).display())),
        None => Ok((discover(fe, module), false)),
    }
}

/// Takes each emitted file with the index of its module.
pub type Sink<'s> = dyn Fn(usize, File) + Sync + 's;

/// [`lift_program`] for the frontend `fe` of the program's CPU.
///
/// # Errors
///
/// The cache cannot be written.
pub fn lift_with<T: Target>(
    fe: &T,
    placed: &[Placed],
    image_id: [u8; 32],
    emit: &Emit,
    sink: &Sink<'_>,
) -> Result<Vec<Lifted>, String> {
    let (force_trampoline, cold) = (emit.force_trampoline, emit.cold);
    let slots = program::bound_slots(placed);
    let indexed: Vec<usize> = (0..placed.len()).collect();
    let mut found: Vec<Found> = relift_proc::workers::parallel(&indexed, |&i| {
        let module = program::module(&placed[i]);
        let (analysis, cached) = discover_cached(fe, &module, (i, 0), emit)?;
        Ok(Found {
            module,
            analysis,
            cached,
        })
    })
    .into_iter()
    .collect::<Result<_, String>>()?;
    let mut escapes = escapes_of(fe, &found, &slots);
    for round in 1..=2 {
        let wanted: Vec<BTreeSet<u64>> = escapes
            .iter()
            .zip(&found)
            .map(|(e, f)| {
                let mut c = e.continuations.clone();
                c.extend(fe.clone_continuations(&f.analysis));
                c
            })
            .collect();
        let mut changed = false;
        for (i, (f, c)) in found.iter_mut().zip(&wanted).enumerate() {
            let have: BTreeSet<u64> = f.module.roots.iter().map(|r| r.addr).collect();
            let new: Vec<u64> = c.iter().copied().filter(|a| !have.contains(a)).collect();
            if new.is_empty() {
                continue;
            }
            changed = true;
            f.module.roots.extend(new.into_iter().map(|addr| Root {
                addr,
                kind: RootKind::Pointer,
                name: None,
            }));
            let (analysis, cached) = discover_cached(fe, &f.module, (i, round), emit)?;
            f.analysis = analysis;
            f.cached &= cached;
        }
        if !changed {
            break;
        }
        escapes = escapes_of(fe, &found, &slots);
    }
    for (f, e) in found.iter_mut().zip(&escapes) {
        relift_analyze::escape::apply(&mut f.analysis, e);
    }
    let supersets: Vec<relift_analyze::total::Superset> =
        relift_proc::workers::parallel(&indexed, |&i| {
            let f = &found[i];
            if !cold {
                return Ok(relift_analyze::total::Superset::default());
            }
            let hot = relift_analyze::Layout::of(&f.analysis, fe.granule());
            match &emit.cache {
                Some(c) => relift_liftcache::outlines::superset(
                    fe,
                    &f.module,
                    &hot,
                    &c.tool,
                    &c.superset(i),
                )
                .map(|(s, _)| s)
                .map_err(|e| format!("{}: {e}", c.superset(i).display())),
                None => Ok(relift_analyze::total::superset(fe, &f.module, &hot)),
            }
        })
        .into_iter()
        .collect::<Result<_, String>>()?;
    let reasons: Vec<Option<String>> = relift_proc::workers::parallel(&indexed, |&i| {
        let f = &found[i];
        let mut every = f.analysis.clone();
        every
            .functions
            .extend(supersets[i].layout.lift(fe, &f.module).functions);
        mode_reason(fe, &placed[i], &every, force_trampoline)
    });
    let reason = reasons.into_iter().flatten().next();
    relift_proc::workers::parallel(&indexed, |&i| {
        emit_module(
            fe,
            &placed[i],
            i,
            (&found[i], &supersets[i]),
            (image_id, emit),
            (&reason, cold),
            sink,
        )
    })
    .into_iter()
    .collect()
}

fn escapes_of(
    fe: &impl Target,
    found: &[Found],
    slots: &[BTreeMap<u64, u64>],
) -> Vec<relift_analyze::escape::Escapes> {
    let linked: Vec<relift_analyze::escape::Linked<'_>> = found
        .iter()
        .zip(slots)
        .map(|(f, s)| relift_analyze::escape::Linked {
            module: &f.module,
            analysis: &f.analysis,
            slots: s,
        })
        .collect();
    relift_analyze::escape::return_escapes_linked(fe, &linked)
}

/// `f` as the emitter takes it, named `name`, whose instruction words
/// `raw` reads.
pub fn emit_function<'f>(
    f: &'f relift_analyze::Function,
    name: String,
    granule: u64,
    raw: &dyn Fn(u64) -> u64,
) -> relift_emit::Function<'f> {
    relift_emit::Function {
        entry: f.entry,
        name,
        guest_name: f.name.clone(),
        span: f.span(granule),
        insts: f
            .insts
            .iter()
            .map(|(&pc, i)| {
                let e = match i {
                    Insn::Lifted(b) => relift_emit::Insn::Lifted {
                        block: b,
                        raw: raw(pc),
                    },
                    Insn::Failed(e) => relift_emit::Insn::Failed(e),
                };
                (pc, e)
            })
            .collect(),
        tables: f.tables.clone(),
        pads: f.pads.clone(),
        guesses: BTreeMap::new(),
        entries: BTreeMap::new(),
    }
}

fn emit_module(
    fe: &impl Target,
    p: &Placed,
    index: usize,
    (found, superset): (&Found, &relift_analyze::total::Superset),
    (image_id, emit): ([u8; 32], &Emit),
    (reason, cold): (&Option<String>, bool),
    sink: &Sink<'_>,
) -> Result<Lifted, String> {
    let module = &found.module;
    let analysis = &found.analysis;
    let trampoline = reason.is_some();
    let granule = fe.granule();
    let raw = |pc: u64| fe.raw(module, pc);
    let mut unlifted = Vec::new();
    let mut instructions = 0;
    let funcs: Vec<&relift_analyze::Function> = analysis.functions.values().collect();
    for f in &funcs {
        for (&pc, i) in &f.insts {
            match i {
                Insn::Lifted(_) => instructions += 1,
                Insn::Failed(e) => unlifted.push(Unlifted {
                    at: pc,
                    failure: e.clone(),
                }),
            }
        }
    }
    let function = |f| emit_function(f, program::host_name(f.entry), granule, &raw);
    let heads: Vec<relift_emit::Head> = funcs
        .iter()
        .map(|f| relift_emit::Head {
            entry: f.entry,
            name: program::host_name(f.entry),
            guest_name: f.name.clone(),
            span: f.span(granule),
            pads: f.pads.clone(),
        })
        .collect();
    let lend = |ks: &[usize], each: &mut dyn FnMut(usize, &relift_emit::Function<'_>)| {
        for &k in ks {
            let f: &relift_analyze::Function = funcs[k];
            each(k, &function(f));
        }
    };
    unlifted.sort_by_key(|u| u.at);
    unlifted.dedup_by_key(|u| u.at);
    let mut files = Vec::new();
    let mut inner = std::collections::BTreeSet::new();
    let store = emit
        .cache
        .as_ref()
        .map(|c| {
            relift_liftcache::EmitStore::open(
                &c.emit(index, ""),
                c.tool,
                p.image.base,
                emit.window(),
            )
            .map_err(|e| format!("{}: {e}", c.emit(index, "").display()))
        })
        .transpose()?;
    let from = relift_emit::Stream {
        heads: &heads,
        lend: &lend,
        store: store.as_ref().map(|s| s as &dyn relift_emit::Store),
    };
    relift_emit::emit_reusing(
        fe,
        &from,
        &[],
        &Options {
            unit_name: p.name.clone(),
            unit_symbol: unit_symbol(index),
            module_base: p.image.base,
            image_id,
            trampoline,
            preempt_resume: true,
            cold_unit: cold,
            shard_bytes: emit.shard_bytes(),
            window: emit.window(),
            entry_guard: !guard_measured_off(),
            ..Options::default()
        },
        &mut |_, _| {},
        &mut |f| {
            if f.name == "unit.c" {
                inner.extend(f.fns.iter().map(|(pc, _)| *pc));
            }
            files.push(f.name.clone());
            sink(index, f);
        },
    );
    let reuse = match store {
        Some(s) => s.finish().map_err(|e| e.to_string())?,
        None => relift_liftcache::Counts::default(),
    };
    Ok(Lifted {
        files,
        functions: funcs.len(),
        instructions,
        unlifted,
        trampoline,
        reason: reason.clone(),
        inner,
        analysis: analysis.clone(),
        superset: superset.clone(),
        module: module.clone(),
        cached: found.cached,
        reuse,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    /// x86-64 code at 0x1000: `a` calls `jmpsave` (which stores its return
    /// address through rdi, as setjmp does), `b` calls `plain`.
    fn calls_module() -> relift_guest::Module {
        let code: Vec<u8> = [
            &[0xe8, 0x05, 0, 0, 0, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc][..], // a: call jmpsave; ret
            &[0x48, 0x8b, 0x14, 0x24, 0x48, 0x89, 0x17, 0x31, 0xc0, 0xc3], // jmpsave
            &[0xe8, 0x05, 0, 0, 0, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc],     // b: call plain; ret
            &[0x31, 0xc0, 0xc3],                                      // plain: xor eax, eax; ret
        ]
        .concat();
        relift_guest::Module {
            name: "calls".into(),
            base: 0x1000,
            sections: vec![relift_guest::Section {
                addr: 0x1000,
                size: code.len() as u64,
                kind: relift_guest::SectionKind::Code,
            }],
            image: code,
            roots: [0x1000, 0x1014]
                .into_iter()
                .map(|addr| Root {
                    addr,
                    kind: RootKind::Entry,
                    name: None,
                })
                .collect(),
            pads: Vec::new(),
        }
    }

    #[test]
    fn an_x86_64_call_return_address_is_no_entry_unless_the_callee_saves_it() {
        let fe = frontend_x64();
        let m = calls_module();
        let a = relift_analyze::discover(&fe, &m);
        assert_eq!(
            a.functions.keys().copied().collect::<Vec<_>>(),
            [0x1000, 0x100a, 0x1014, 0x101e],
            "the return address a call pushes is not an address-taken entry"
        );
        let e = relift_analyze::escape::return_escapes(&fe, &m, &a);
        // x86-64 resumes at landing pads, so the code after the call is a resume
        // point, not a function of its own.
        assert!(e.continuations.is_empty());
        assert_eq!(
            e.resume_points.iter().map(|&(_, r)| r).collect::<Vec<_>>(),
            [0x1005],
            "the code after a call to a function that saves its return address is a resume point"
        );
    }

    #[test]
    fn a_partial_register_write_after_xor_is_a_constant() {
        use relift_cpu_x86::{lift::lift_bytes64, regs64::RAX};
        let xor = lift_bytes64(&[0x31, 0xc0], 0x1000).expect("lifts").block;
        let mov = lift_bytes64(&[0xb0, 0x38], 0x1002).expect("lifts").block;
        assert_eq!(x86_constant_in(&[&mov, &xor], RAX), Some(56));
        assert_eq!(x86_constant_in(&[&mov], RAX), None);
        let full = lift_bytes64(&[0xb8, 0x38, 0, 0, 0], 0x1002)
            .expect("lifts")
            .block;
        assert_eq!(x86_constant_in(&[&full], RAX), Some(56));
    }

    #[test]
    fn musl_x86_64_clone_is_found_ten_instructions_before_the_syscall() {
        use relift_analyze::{EntryKind, Function};
        use relift_cpu_x86::lift::lift_bytes64;
        let code: &[u8] = &[
            0x31, 0xc0, 0xb0, 0x38, 0x49, 0x89, 0xfb, 0x48, 0x89, 0xd7, 0x4c, 0x89, 0xc2, 0x4d,
            0x89, 0xc8, 0x4c, 0x8b, 0x54, 0x24, 0x08, 0x4d, 0x89, 0xd9, 0x48, 0x83, 0xe6, 0xf0,
            0x48, 0x83, 0xee, 0x08, 0x48, 0x89, 0x0e, 0x0f, 0x05,
        ];
        let (mut insts, mut at) = (BTreeMap::new(), 0x1000u64);
        let mut trap = 0;
        while ((at - 0x1000) as usize) < code.len() {
            let l = lift_bytes64(&code[(at - 0x1000) as usize..], at).expect("lifts");
            if l.block.exit.flow != Flow::Jump {
                trap = at;
            }
            let len = u64::from(l.len);
            insts.insert(at, Insn::Lifted(std::sync::Arc::new(l.block)));
            at += len;
        }
        let f = Function {
            entry: 0x1000,
            name: None,
            kind: EntryKind::Called,
            insts,
            tables: BTreeMap::new(),
            pads: BTreeSet::new(),
        };
        assert_eq!(
            x86_constant_before(&f, trap, relift_cpu_x86::regs64::RAX),
            Some(56)
        );
    }

    #[test]
    fn i386_lifts_through_the_generic_driver_too() {
        assert_eq!(
            lift_program(
                &[],
                (Arch::I386, cpu::GuestCpu::CortexA57),
                [0; 32],
                &Emit::default(),
                &|_, _| {}
            )
            .expect("i386 lifts")
            .len(),
            0
        );
    }

    #[test]
    fn aarch64_lifts_through_the_generic_driver_and_reads_little_endian_words() {
        assert_eq!(
            lift_program(
                &[],
                (Arch::Aarch64, cpu::GuestCpu::CortexA57),
                [0; 32],
                &Emit::default(),
                &|_, _| {}
            )
            .expect("aarch64 lifts")
            .len(),
            0
        );
        let module = relift_guest::Module {
            name: "m".into(),
            base: 0x1000,
            image: vec![0x1f, 0x20, 0x03, 0xd5],
            sections: Vec::new(),
            roots: Vec::new(),
            pads: Vec::new(),
        };
        assert_eq!(
            frontend(cpu::GuestCpu::CortexA57).raw(&module, 0x1000),
            0xd503_201f
        );
        assert_eq!(frontend(cpu::GuestCpu::CortexA57).raw(&module, 0x2000), 0);
    }
}
