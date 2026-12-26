//! A program's code lifted and emitted as one unit.

use std::collections::{BTreeMap, BTreeSet};

use relift_analyze::Insn;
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
    /// The hot functions as discovery and the escape analysis left them,
    /// as outlines ([`relift_analyze::Outline::lift`] lifts one again).
    pub layout: relift_analyze::Layout,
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
#[derive(Clone, Default)]
pub struct Emit<'a> {
    /// Hooks to place in each emitted function, including cold copies.
    pub hooks: Option<relift_emit::HookSource<'a>>,
    /// Trampoline mode whatever the analysis says.
    pub force_trampoline: bool,
    /// Add the superset of each module for its cold copy.
    pub cold: bool,
    /// The C bytes of one shard (0: [`relift_emit::SHARD_BYTES`]).
    pub shard_bytes: usize,
    /// Where the outlines and the emitted C are kept; none keeps nothing.
    pub cache: Option<relift_liftcache::Dir>,
    /// Exclude redirected functions from named callees; dispatch through their gates.
    pub redirects: BTreeSet<u64>,
    /// x86 guest memory accesses x86-TSO ordered, for a weakly ordered host
    /// ([`relift_cpu_x86::lift::tso`]).
    pub x86_ordered: bool,
}

impl Emit<'_> {
    /// Collects hooks without retaining lifted functions between visits.
    #[must_use]
    pub fn hooks_in(
        &self,
        stream: &relift_emit::Stream<'_>,
    ) -> BTreeMap<u64, Vec<relift_emit::Hook>> {
        let mut out = BTreeMap::<u64, Vec<relift_emit::Hook>>::new();
        if let Some(source) = self.hooks {
            let indexes: Vec<_> = (0..stream.heads.len()).collect();
            (stream.lend)(&indexes, &mut |_, f| {
                for (pc, hooks) in relift_emit::collect_hooks(std::slice::from_ref(f), source) {
                    let at = out.entry(pc).or_default();
                    for hook in hooks {
                        if !at.contains(&hook) {
                            at.push(hook);
                        }
                    }
                }
            });
        }
        out
    }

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
    a.functions
        .values()
        .flat_map(clone_continuations_in)
        .collect()
}

/// [`clone_continuations`] of one function, in address order.
pub fn clone_continuations_in(f: &relift_analyze::Function) -> Vec<u64> {
    let nr = relift_cpu_arm64::regs::x(8);
    let mut out = Vec::new();
    for (&pc, i) in &f.insts {
        let Insn::Lifted(b) = i else { continue };
        if b.exit.flow == Flow::Trap(0) && constant_before(f, pc, nr) == Some(NR_CLONE) {
            out.push(pc + 4);
        }
    }
    out
}

/// The address of an `svc #0` that maps or protects memory with a
/// constant protection that includes `PROT_EXEC`: the program writes the
/// code it runs.
pub fn maps_executable(a: &relift_analyze::Analysis) -> Option<u64> {
    a.functions.values().find_map(maps_executable_in)
}

/// [`maps_executable`] of one function.
pub fn maps_executable_in(f: &relift_analyze::Function) -> Option<u64> {
    let (nr, prot) = (relift_cpu_arm64::regs::x(8), relift_cpu_arm64::regs::x(2));
    f.insts.iter().find_map(|(&pc, i)| {
        let Insn::Lifted(b) = i else { return None };
        let maps = b.exit.flow == Flow::Trap(0)
            && constant_before(f, pc, nr).is_some_and(|n| NR_MAP.contains(&n));
        (maps && constant_before(f, pc, prot).is_some_and(|p| p & PROT_EXEC != 0)).then_some(pc)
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
    fn clone_continuations(&self, a: &relift_analyze::Analysis) -> BTreeSet<u64> {
        a.functions
            .values()
            .flat_map(|f| self.clone_continuations_in(f))
            .collect()
    }

    /// [`Target::clone_continuations`] of one function, in address order.
    fn clone_continuations_in(&self, f: &relift_analyze::Function) -> Vec<u64>;

    /// The address of a trap that maps or protects memory with a constant
    /// protection that includes `PROT_EXEC`: the program writes the code it
    /// runs.
    fn maps_executable(&self, a: &relift_analyze::Analysis) -> Option<u64> {
        a.functions
            .values()
            .find_map(|f| self.maps_executable_in(f))
    }

    /// [`Target::maps_executable`] of one function: its first such trap.
    fn maps_executable_in(&self, f: &relift_analyze::Function) -> Option<u64>;

    /// The raw instruction word the emitter records for the instruction at
    /// `pc` (0 when unreadable).
    fn raw(&self, module: &relift_guest::Module, pc: u64) -> u64;
}

impl Target for Arm64 {
    fn clone_continuations_in(&self, f: &relift_analyze::Function) -> Vec<u64> {
        clone_continuations_in(f)
    }

    fn maps_executable_in(&self, f: &relift_analyze::Function) -> Option<u64> {
        maps_executable_in(f)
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
    fn clone_continuations_in(&self, f: &relift_analyze::Function) -> Vec<u64> {
        let mut out = Vec::new();
        for (&pc, i) in &f.insts {
            let Insn::Lifted(b) = i else { continue };
            if b.exit.flow == Flow::Trap(relift_cpu_x86::lift::TRAP_INT80)
                && x86_constant_before(f, pc, relift_cpu_x86::regs::EAX) == Some(X86_NR_CLONE)
                && let Next::Const(after) = b.exit.next
            {
                out.push(after);
            }
        }
        out
    }

    fn maps_executable_in(&self, f: &relift_analyze::Function) -> Option<u64> {
        use relift_cpu_x86::regs::{EAX, EDX};
        f.insts.iter().find_map(|(&pc, i)| {
            let Insn::Lifted(b) = i else { return None };
            let maps = b.exit.flow == Flow::Trap(relift_cpu_x86::lift::TRAP_INT80)
                && x86_constant_before(f, pc, EAX).is_some_and(|n| X86_NR_MAP.contains(&n));
            (maps && x86_constant_before(f, pc, EDX).is_some_and(|p| p & PROT_EXEC != 0))
                .then_some(pc)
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
    fn clone_continuations_in(&self, f: &relift_analyze::Function) -> Vec<u64> {
        use relift_cpu_x86::regs64::RAX;
        let mut out = Vec::new();
        for (&pc, i) in &f.insts {
            let Insn::Lifted(b) = i else { continue };
            if b.exit.flow == Flow::Trap(relift_cpu_x86::lift::TRAP_SYSCALL)
                && x86_constant_before(f, pc, RAX) == Some(X64_NR_CLONE)
                && let Next::Const(after) = b.exit.next
            {
                out.push(after);
            }
        }
        out
    }

    fn maps_executable_in(&self, f: &relift_analyze::Function) -> Option<u64> {
        use relift_cpu_x86::regs64::{RAX, RDX};
        f.insts.iter().find_map(|(&pc, i)| {
            let Insn::Lifted(b) = i else { return None };
            let maps = b.exit.flow == Flow::Trap(relift_cpu_x86::lift::TRAP_SYSCALL)
                && x86_constant_before(f, pc, RAX).is_some_and(|n| X64_NR_MAP.contains(&n));
            (maps && x86_constant_before(f, pc, RDX).is_some_and(|p| p & PROT_EXEC != 0))
                .then_some(pc)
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

/// The `sc` traps of the PowerPC code of `f` with the constants r0 and
/// `arg` hold before them.
fn ppc_syscalls_in(
    f: &relift_analyze::Function,
    arg: relift_ir::Reg,
) -> Vec<(u64, Option<u128>, Option<u128>)> {
    use relift_cpu_ppc::regs::gpr;
    let mut out = Vec::new();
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
    out
}

impl Target for relift_cpu_ppc::Ppc {
    fn clone_continuations_in(&self, f: &relift_analyze::Function) -> Vec<u64> {
        ppc_syscalls_in(f, relift_cpu_ppc::regs::gpr(0))
            .into_iter()
            .filter(|&(_, nr, _)| nr == Some(PPC_NR_CLONE))
            .map(|(pc, _, _)| pc + 4)
            .collect()
    }

    fn maps_executable_in(&self, f: &relift_analyze::Function) -> Option<u64> {
        ppc_syscalls_in(f, relift_cpu_ppc::regs::gpr(5))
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

/// `__NR_clone` on 32-bit Arm EABI.
const ARM_NR_CLONE: u128 = 120;

/// `__NR_mmap2` and `__NR_mprotect` on 32-bit Arm EABI.
const ARM_NR_MAP: [u128; 2] = [192, 125];

/// The `svc` traps of the Arm code of `f` with the constants r7 and `arg`
/// hold before them.
fn arm_syscalls_in(
    f: &relift_analyze::Function,
    arg: relift_ir::Reg,
) -> Vec<(u64, Option<u128>, Option<u128>)> {
    use relift_cpu_arm32::regs::r;
    let mut out = Vec::new();
    for (&pc, i) in &f.insts {
        let Insn::Lifted(b) = i else { continue };
        if let Flow::Trap(next) = b.exit.flow
            && u64::from(next) == pc + 4
        {
            out.push((
                pc,
                constant_before(f, pc, r(7)),
                constant_before(f, pc, arg),
            ));
        }
    }
    out
}

impl Target for crate::arm::ArmLinux {
    fn clone_continuations_in(&self, f: &relift_analyze::Function) -> Vec<u64> {
        arm_syscalls_in(f, relift_cpu_arm32::regs::r(7))
            .into_iter()
            .filter(|&(_, nr, _)| nr == Some(ARM_NR_CLONE))
            .map(|(pc, _, _)| pc + 4)
            .collect()
    }

    fn maps_executable_in(&self, f: &relift_analyze::Function) -> Option<u64> {
        arm_syscalls_in(f, relift_cpu_arm32::regs::r(2))
            .into_iter()
            .find(|&(_, nr, prot)| {
                nr.is_some_and(|n| ARM_NR_MAP.contains(&n))
                    && prot.is_some_and(|p| p & PROT_EXEC != 0)
            })
            .map(|(pc, _, _)| pc)
    }

    fn raw(&self, module: &relift_guest::Module, pc: u64) -> u64 {
        module.bytes_at(pc).and_then(|b| b.get(..4)).map_or(0, |w| {
            u64::from(u32::from_le_bytes([w[0], w[1], w[2], w[3]]))
        })
    }
}

/// What [`mode_reason`] needs of one function, read from its lifted code:
/// its first trap that maps executable memory, and its stack pointer writes
/// ([`relift_analyze::stack::function_writes`]).
type ModeFacts = (Option<u64>, (usize, Vec<u64>));

fn mode_facts(fe: &impl Target, f: &relift_analyze::Function) -> ModeFacts {
    (
        fe.maps_executable_in(f),
        relift_analyze::stack::function_writes(fe, f),
    )
}

/// Why the program needs trampoline mode (`docs/abi.md` section 5.5), or
/// `None` when direct returns are proven safe: the build forces it, a
/// segment is writable and executable, a system call maps executable memory,
/// or (in any function, the cold copy's superset included) a write of the stack pointer is not relative to the function's entry
/// value ([`relift_analyze::stack`]). `every` holds the [`ModeFacts`] of
/// each function by entry.
fn mode_reason(p: &Placed, every: BTreeMap<u64, ModeFacts>, force: bool) -> Option<String> {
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
    if let Some(at) = every.values().find_map(|m| m.0) {
        return Some(format!("the system call at {at:#x} maps executable memory"));
    }
    let w = relift_analyze::stack::StackWrites::of(every.into_iter().map(|(e, (_, w))| (e, w)));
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

/// Discovery of one module: its functions as outlines, without their
/// lifted code, and what the program-wide steps need of each function,
/// read while discovery had it lifted. Nothing lifted outlives discovery:
/// the emit lifts each function again from its outline.
struct Found {
    module: relift_guest::Module,
    layout: relift_analyze::Layout,
    /// What the escape analysis needs of each function, by entry.
    escape: BTreeMap<u64, relift_analyze::escape::Facts>,
    /// The thread start addresses from each function with a `clone` call.
    clones: BTreeMap<u64, Vec<u64>>,
    /// What [`mode_reason`] needs of each function, by entry.
    mode: BTreeMap<u64, ModeFacts>,
    /// Whether every discovery round's outlines came from the cache.
    cached: bool,
}

/// Observations during program discovery. Module and round indices are zero-based.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Progress {
    /// Analyzer counts for this module and round only.
    Analyze(usize, usize, relift_analyze::Progress),
    /// The outlines for this module and round were reused (function count).
    Cached(usize, usize, usize),
    /// Final function count and number of modules cached in every round.
    Discovered { functions: usize, cached: usize },
}

/// Discovers the functions of `module`, module `i` of the program at
/// discovery round `round`, whose slots are bound as `slots` says. With a
/// cache in `emit` the outlines come from it when the module is as it was;
/// unchanged outlines reuse facts from the preceding round of the same module
/// and slot bindings. On a miss, discovery runs and stores its outlines.
fn find(
    fe: &impl Target,
    module: relift_guest::Module,
    slots: &BTreeMap<u64, u64>,
    (i, round): (usize, usize),
    emit: &Emit,
    on: &mut dyn FnMut(Progress),
    previous: Option<&mut Found>,
) -> Result<Found, String> {
    let slot_set: BTreeSet<u64> = slots.keys().copied().collect();
    let facts = |f: &relift_analyze::Function| {
        (
            f.entry,
            relift_analyze::escape::facts(fe, &module, f, slots, &slot_set),
            fe.clone_continuations_in(f),
            mode_facts(fe, f),
        )
    };
    let cache = emit.cache.as_ref().map(|c| {
        (
            c.outlines(i, round),
            relift_liftcache::outlines::key(&c.tool, &module),
        )
    });
    let kept = cache
        .as_ref()
        .and_then(|(path, key)| relift_liftcache::outlines::read(path, key));
    let cached = kept.is_some();
    let (mut escape, mut clones, mut mode) = (BTreeMap::new(), BTreeMap::new(), BTreeMap::new());
    let (layout, seen) = match kept {
        Some(layout) => {
            on(Progress::Cached(i, round, layout.functions.len()));
            let mut missing: Vec<&relift_analyze::Outline> = layout.functions.values().collect();
            if let Some(previous) = previous {
                let same = |e: &u64| {
                    layout
                        .functions
                        .get(e)
                        .is_some_and(|o| previous.layout.functions.get(e) == Some(o))
                };
                missing.retain(|o| !same(&o.entry));
                previous.escape.retain(|e, _| same(e));
                previous.clones.retain(|e, _| same(e));
                previous.mode.retain(|e, _| same(e));
                escape = std::mem::take(&mut previous.escape);
                clones = std::mem::take(&mut previous.clones);
                mode = std::mem::take(&mut previous.mode);
            }
            let seen = relift_analyze::each_lifted(fe, &module, &missing, |_, f| facts(f));
            (layout, seen)
        }
        None => {
            let (layout, seen) = relift_analyze::outline_visit(
                fe,
                &module,
                &mut |event| on(Progress::Analyze(i, round, event)),
                &facts,
            );
            if let Some((path, key)) = &cache {
                relift_liftcache::outlines::write(path, key, &layout)
                    .map_err(|e| format!("{}: {e}", path.display()))?;
            }
            (layout, seen)
        }
    };
    for (e, facts, starts, m) in seen {
        escape.insert(e, facts);
        if !starts.is_empty() {
            clones.insert(e, starts);
        }
        mode.insert(e, m);
    }
    Ok(Found {
        module,
        layout,
        escape,
        clones,
        mode,
        cached,
    })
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
    lift_program_progress(placed, (arch, cpu), image_id, emit, sink, &mut |_| {})
}

/// [`lift_program`] with observations from each discovery round.
///
/// # Errors
///
/// The cache cannot be written.
pub fn lift_program_progress(
    placed: &[Placed],
    (arch, cpu): (Arch, cpu::GuestCpu),
    image_id: [u8; 32],
    emit: &Emit,
    sink: &Sink<'_>,
    on: &mut dyn FnMut(Progress),
) -> Result<Vec<Lifted>, String> {
    let from = |i: usize| program::module(&placed[i]);
    lift_arch(placed, (arch, cpu), image_id, emit, sink, from, on)
}

/// [`lift_program`] that moves each placed module's image bytes into its
/// analysis module instead of copying them, so the bytes are held once; the
/// placed modules keep their base and everything but those bytes.
///
/// # Errors
///
/// The cache cannot be written.
pub fn lift_program_taking(
    placed: &mut [Placed],
    (arch, cpu): (Arch, cpu::GuestCpu),
    image_id: [u8; 32],
    emit: &Emit,
    sink: &Sink<'_>,
) -> Result<Vec<Lifted>, String> {
    lift_program_taking_progress(placed, (arch, cpu), image_id, emit, sink, &mut |_| {})
}

/// [`lift_program_taking`] with observations from each discovery round.
///
/// # Errors
///
/// The cache cannot be written.
pub fn lift_program_taking_progress(
    placed: &mut [Placed],
    (arch, cpu): (Arch, cpu::GuestCpu),
    image_id: [u8; 32],
    emit: &Emit,
    sink: &Sink<'_>,
    on: &mut dyn FnMut(Progress),
) -> Result<Vec<Lifted>, String> {
    let mut images: Vec<Vec<u8>> = placed
        .iter_mut()
        .map(|p| std::mem::take(&mut p.image.bytes))
        .collect();
    let placed: &[Placed] = placed;
    let from = |i: usize| program::module_with(&placed[i], std::mem::take(&mut images[i]));
    lift_arch(placed, (arch, cpu), image_id, emit, sink, from, on)
}

fn lift_arch(
    placed: &[Placed],
    (arch, cpu): (Arch, cpu::GuestCpu),
    image_id: [u8; 32],
    emit: &Emit,
    sink: &Sink<'_>,
    from: impl FnMut(usize) -> relift_guest::Module,
    on: &mut dyn FnMut(Progress),
) -> Result<Vec<Lifted>, String> {
    match arch {
        Arch::Aarch64 => lift_with_progress(&frontend(cpu), placed, from, image_id, emit, sink, on),
        Arch::I386 => {
            let fe = relift_cpu_x86::X86.ordered(emit.x86_ordered);
            lift_with_progress(&fe, placed, from, image_id, emit, sink, on)
        }
        Arch::X64 => {
            let fe = relift_cpu_x86::X64.ordered(emit.x86_ordered);
            lift_with_progress(&fe, placed, from, image_id, emit, sink, on)
        }
        Arch::Ppc => lift_with_progress(&frontend_ppc(), placed, from, image_id, emit, sink, on),
        Arch::Arm => {
            let fe = crate::arm::ArmLinux::for_object(&placed[0].object)?;
            lift_with_progress(&fe, placed, from, image_id, emit, sink, on)
        }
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
    module_of: impl FnMut(usize) -> relift_guest::Module,
    image_id: [u8; 32],
    emit: &Emit,
    sink: &Sink<'_>,
) -> Result<Vec<Lifted>, String> {
    lift_with_progress(fe, placed, module_of, image_id, emit, sink, &mut |_| {})
}

fn lift_with_progress<T: Target>(
    fe: &T,
    placed: &[Placed],
    mut module_of: impl FnMut(usize) -> relift_guest::Module,
    image_id: [u8; 32],
    emit: &Emit,
    sink: &Sink<'_>,
    on: &mut dyn FnMut(Progress),
) -> Result<Vec<Lifted>, String> {
    let (force_trampoline, cold) = (emit.force_trampoline, emit.cold);
    let slots = program::bound_slots(placed);
    let indexed: Vec<usize> = (0..placed.len()).collect();
    // One module at a time: discovery and the emit are parallel inside a
    // module, so only one module's working set is alive at once.
    let mut found: Vec<Found> = indexed
        .iter()
        .map(|&i| find(fe, module_of(i), &slots[i], (i, 0), emit, on, None))
        .collect::<Result<_, String>>()?;
    relift_proc::memlog::phase("discover");
    let mut escapes = escapes_of(fe, &found);
    for round in 1..=2 {
        let wanted: Vec<BTreeSet<u64>> = escapes
            .iter()
            .zip(&found)
            .map(|(e, f)| {
                let mut c = e.continuations.clone();
                c.extend(f.clones.values().flatten().copied());
                c
            })
            .collect();
        let mut changed = false;
        for (i, ((f, c), s)) in found.iter_mut().zip(&wanted).zip(&slots).enumerate() {
            let have: BTreeSet<u64> = f.module.roots.iter().map(|r| r.addr).collect();
            let new: Vec<u64> = c.iter().copied().filter(|a| !have.contains(a)).collect();
            if new.is_empty() {
                continue;
            }
            changed = true;
            let mut module = std::mem::replace(&mut f.module, empty_module());
            module.roots.extend(new.into_iter().map(|addr| Root {
                addr,
                kind: RootKind::Pointer,
                name: None,
            }));
            let was = f.cached;
            *f = find(fe, module, s, (i, round), emit, on, Some(f))?;
            f.cached &= was;
        }
        if !changed {
            break;
        }
        escapes = escapes_of(fe, &found);
    }
    for (f, e) in found.iter_mut().zip(&escapes) {
        relift_analyze::escape::apply_layout(&mut f.layout, e);
        f.escape = BTreeMap::new();
    }
    on(Progress::Discovered {
        functions: found.iter().map(|f| f.layout.functions.len()).sum(),
        cached: found.iter().filter(|f| f.cached).count(),
    });
    relift_proc::memlog::phase("escapes");
    let supersets: Vec<relift_analyze::total::Superset> =
        relift_proc::workers::parallel(&indexed, |&i| {
            let f = &found[i];
            if !cold {
                return Ok(relift_analyze::total::Superset::default());
            }
            let hot = &f.layout;
            match &emit.cache {
                Some(c) => relift_liftcache::outlines::superset(
                    fe,
                    &f.module,
                    hot,
                    &c.tool,
                    &c.superset(i),
                )
                .map(|(s, _)| s)
                .map_err(|e| format!("{}: {e}", c.superset(i).display())),
                None => Ok(relift_analyze::total::superset(fe, &f.module, hot)),
            }
        })
        .into_iter()
        .collect::<Result<_, String>>()?;
    let reasons: Vec<Option<String>> = relift_proc::workers::parallel(&indexed, |&i| {
        let f = &found[i];
        let mut every = f.mode.clone();
        let sup: Vec<&relift_analyze::Outline> = supersets[i].layout.functions.values().collect();
        every.extend(relift_analyze::each_lifted(fe, &f.module, &sup, |o, l| {
            (o.entry, mode_facts(fe, l))
        }));
        mode_reason(&placed[i], every, force_trampoline)
    });
    for f in &mut found {
        f.mode = BTreeMap::new();
    }
    relift_proc::memlog::phase("supersets and mode");
    let reason = reasons.into_iter().flatten().next();
    // Each module moves into its emit, one module at a time (the emit is
    // parallel inside a module), so one module's lifted state is alive at once.
    let out: Result<Vec<Lifted>, String> = found
        .into_iter()
        .zip(supersets)
        .enumerate()
        .map(|(i, part)| {
            emit_module(
                fe,
                &placed[i],
                i,
                part,
                (image_id, emit),
                (&reason, cold),
                sink,
            )
        })
        .collect();
    relift_proc::memlog::phase("emit");
    out
}

/// A module with nothing in it, to hold a place while one is moved out.
fn empty_module() -> relift_guest::Module {
    relift_guest::Module {
        name: String::new(),
        base: 0,
        sections: Vec::new(),
        image: Vec::new(),
        roots: Vec::new(),
        pads: Vec::new(),
        entry_regs: Default::default(),
    }
}

fn escapes_of(fe: &impl Target, found: &[Found]) -> Vec<relift_analyze::escape::Escapes> {
    let mods: Vec<relift_analyze::escape::Found<'_>> = found
        .iter()
        .map(|f| relift_analyze::escape::Found {
            module: &f.module,
            functions: &f.escape,
        })
        .collect();
    relift_analyze::escape::return_escapes_of(fe, &mods)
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
    (found, superset): (Found, relift_analyze::total::Superset),
    (image_id, emit): ([u8; 32], &Emit),
    (reason, cold): (&Option<String>, bool),
    sink: &Sink<'_>,
) -> Result<Lifted, String> {
    let module = &found.module;
    let layout = &found.layout;
    let trampoline = reason.is_some();
    let granule = fe.granule();
    let raw = |pc: u64| fe.raw(module, pc);
    let mut unlifted = Vec::new();
    let mut instructions = 0;
    let outlines: Vec<&relift_analyze::Outline> = layout
        .functions
        .values()
        .filter(|o| !emit.redirects.contains(&o.entry))
        .collect();
    for o in &outlines {
        instructions += o.len() - o.failed.len();
        unlifted.extend(o.failed.iter().map(|(pc, e)| Unlifted {
            at: *pc,
            failure: e.clone(),
        }));
    }
    let heads: Vec<relift_emit::Head> = outlines
        .iter()
        .map(|o| relift_emit::Head {
            entry: o.entry,
            name: program::host_name(o.entry),
            guest_name: o.name.clone(),
            span: o.span(),
            pads: o.pads.clone(),
        })
        .collect();
    let lend = |ks: &[usize], each: &mut dyn FnMut(usize, &relift_emit::Function<'_>)| {
        let group: Vec<&relift_analyze::Outline> = ks.iter().map(|&k| outlines[k]).collect();
        let mut n = 0;
        relift_analyze::lift_each(fe, module, &group, &mut |_, f| {
            each(
                ks[n],
                &emit_function(f, program::host_name(f.entry), granule, &raw),
            );
            n += 1;
        });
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
            hooks: emit.hooks_in(&from),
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
    let functions = outlines.len();
    drop(outlines);
    Ok(Lifted {
        files,
        functions,
        instructions,
        unlifted,
        trampoline,
        reason: reason.clone(),
        inner,
        layout: found.layout,
        superset,
        module: found.module,
        cached: found.cached,
        reuse,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    /// x86-64 code at 0x1000: `a` calls `jmpsave` (which stores its return
    /// address through rdi, as setjmp does), `b` calls `plain`.
    pub(super) fn calls_module() -> relift_guest::Module {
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
            entry_regs: Default::default(),
        }
    }

    #[test]
    fn discovery_keeps_outlines_and_facts_that_match_the_lifted_analysis() {
        let fe = frontend_x64();
        let m = calls_module();
        let a = relift_analyze::discover(&fe, &m);
        let found = find(
            &fe,
            m.clone(),
            &BTreeMap::new(),
            (0, 0),
            &Emit::default(),
            &mut |_| {},
            None,
        )
        .expect("no cache to write");
        check_found(&fe, &m, &a, &found);
        // Through a cache: the first build outlines and writes it, the
        // second reads the outlines and the same facts from them.
        let dir = std::env::temp_dir().join(format!("relift-find-{}", std::process::id()));
        let emit = Emit {
            cache: Some(relift_liftcache::Dir {
                path: dir.clone(),
                tool: [3; 32],
            }),
            ..Emit::default()
        };
        let mut events = Vec::new();
        let first = find(
            &fe,
            m.clone(),
            &BTreeMap::new(),
            (2, 1),
            &emit,
            &mut |e| events.push(e),
            None,
        )
        .expect("cache");
        assert!(matches!(
            events.first(),
            Some(Progress::Analyze(
                2,
                1,
                relift_analyze::Progress::Found { .. }
            ))
        ));
        assert!(
            matches!(events.last(), Some(Progress::Analyze(2, 1, relift_analyze::Progress::Lifted { done, .. })) if *done == first.layout.functions.len())
        );
        events.clear();
        let second = find(
            &fe,
            m.clone(),
            &BTreeMap::new(),
            (2, 1),
            &emit,
            &mut |e| events.push(e),
            None,
        )
        .expect("cache");
        assert_eq!(
            events,
            [Progress::Cached(2, 1, first.layout.functions.len())]
        );
        assert!(!first.cached && second.cached);
        check_found(&fe, &m, &a, &first);
        check_found(&fe, &m, &a, &second);
        let _ = std::fs::remove_dir_all(&dir);
    }

    fn check_found(
        fe: &relift_cpu_x86::X64,
        m: &relift_guest::Module,
        a: &relift_analyze::Analysis,
        found: &Found,
    ) {
        assert_eq!(
            found.layout,
            relift_analyze::Layout::of(a, fe.granule()),
            "the outlines are the ones the lifted analysis gives"
        );
        assert_eq!(
            relift_analyze::escape::return_escapes_of(
                fe,
                &[relift_analyze::escape::Found {
                    module: m,
                    functions: &found.escape,
                }]
            ),
            vec![relift_analyze::escape::return_escapes(fe, m, a)],
            "the escapes from each function's facts are the ones from the lifted functions"
        );
        assert_eq!(
            found
                .clones
                .values()
                .flatten()
                .copied()
                .collect::<BTreeSet<_>>(),
            fe.clone_continuations(a)
        );
        let every: BTreeMap<u64, ModeFacts> = a
            .functions
            .values()
            .map(|f| (f.entry, mode_facts(fe, f)))
            .collect();
        assert_eq!(found.mode, every);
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
            entry_regs: Default::default(),
        };
        assert_eq!(
            frontend(cpu::GuestCpu::CortexA57).raw(&module, 0x1000),
            0xd503_201f
        );
        assert_eq!(frontend(cpu::GuestCpu::CortexA57).raw(&module, 0x2000), 0);
    }
}

#[cfg(test)]
#[path = "lift_round_tests.rs"]
mod round_tests;

/// Shows program discovery on `ui`: each module's passes in one row, then
/// the final count, then the lift begun in each of the module `rows`;
/// `work` runs the discovery with the observer it is given. A new
/// continuation may restart discovery for any module, so only the final
/// layouts have a program-wide count; earlier counts are per pass.
pub fn discover_elf<W: std::io::Write + Send, R>(
    ui: &mut relift_progress::Reporter<W>,
    rows: &[usize],
    work: impl FnOnce(&mut dyn FnMut(Progress)) -> R,
) -> R {
    use Progress::{Analyze, Cached, Discovered};
    use relift_analyze::Progress::{Found, Lifted};
    use relift_progress::{Discovery, Line, noun};

    let row = ui.row("ELF");
    let pass = |i: usize, round: usize| format!("module {}, pass {}", i + 1, round + 1);
    relift_progress::discover_events(
        ui,
        row,
        "discover",
        "",
        |mut send| work(&mut send),
        |ui, event| match event {
            Analyze(i, round, Found { entries, explored }) => {
                Discovery::new(entries as u64, "entries")
                    .note(format!("{explored} explored, {}", pass(i, round)))
                    .render(ui, row)
            }
            Analyze(i, round, Lifted { done, .. }) => {
                Discovery::new(done as u64, "functions outlined")
                    .note(pass(i, round))
                    .render(ui, row)
            }
            Cached(i, round, functions) => Discovery::new(functions as u64, "cached functions")
                .note(pass(i, round))
                .render(ui, row),
            Discovered { functions, cached } => {
                let mut summary = noun(functions as u64, "function");
                if cached != 0 {
                    summary.push_str(&format!(
                        ", {cached} of {} cached",
                        noun(rows.len() as u64, "module")
                    ));
                }
                ui.done(row, Line::new().text(summary));
                for &module in rows {
                    ui.begin(module, "lift");
                }
            }
        },
    )
}
