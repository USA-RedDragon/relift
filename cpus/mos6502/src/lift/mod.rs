//! Lifting 6502 instructions to `relift-ir` from the templates generated
//! from the Sail model (`cpus/mos6502/sail/mos6502.sail`).
//!
//! One instruction is one block, with two kinds of synthetic address:
//!
//! * An instruction whose bus cycles depend on run-time conditions (a
//!   taken branch, an indexed read that crosses a page, the extra cycle of
//!   CMOS decimal mode) is more than one block, because the IR has no
//!   conditional load: the block at its address, and one per path through
//!   its decisions at [`path_addr`] (the taken path of the first decision
//!   at the address plus [`HALF`]).
//! * An interrupt entry (IRQ, NMI, RESET) is the block at [`ENTRY`] plus
//!   [`Entry`]; it reads the address it returns to from
//!   [`regs::PC`](crate::regs::PC), which the runtime stores first.
//!
//! Every bus cycle, the dummy reads and the first write of a
//! read-modify-write included, is an `IoLoad` or `IoStore` of kind `Any`,
//! so the guest's [`IoMap`] decides (at lift time for a constant address)
//! whether one reaches a device; the instruction's own bytes are lift-time
//! constants. The clock is charged in cycles up to each access before the
//! access, and the rest at the end.
//!
//! Control transfers end in a sync point, and so do the instructions that
//! write I; other instructions follow the [`SyncPolicy`]. CLI, SEI and PLP
//! call [`POLL`] with the I flag from before them, which that sync point's
//! interrupt poll uses, so their change of I counts from the next
//! instruction on, as on the CPU.

mod generated;
mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, IoMap, Next, Op, classify_io};

use crate::decode::{DecodeError, Group, decode};
use crate::regs;
pub use crate::variant::Variant;
use rt::St;

/// A generated template: emits the instruction's operations.
type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), rt::LiftError>;

/// Added to the address of an instruction that decides to name the block of
/// the taken path of its first decision. The low 16 bits are the address
/// of the instruction.
pub const HALF: u64 = 0x1_0000;

/// The address of the interrupt entry blocks: [`ENTRY`] plus the
/// [`Entry`].
pub const ENTRY: u64 = 0x100_0000;

/// The most decisions on one path of an instruction.
pub const MAX_PATH: usize = 4;

/// The address of the block of the instruction at `pc` that the decision
/// outcomes `path` start: `pc` plus [`HALF`] times the outcomes as bits,
/// 0 for taken (the first decision lowest), below a marker bit, less one.
/// The empty path is `pc`; the first decision taken is `pc + HALF`.
pub fn path_addr(pc: u16, path: &[bool]) -> u64 {
    let code = path
        .iter()
        .rev()
        .fold(1u64, |acc, o| (acc << 1) | u64::from(!*o));
    u64::from(pc) | ((code - 1) << 16)
}

/// The decision outcomes that [`path_addr`] encodes in `addr`, with the
/// instruction's address.
fn path_of(addr: u64) -> Option<(u16, Vec<bool>)> {
    let mut code = (addr >> 16) + 1;
    if code >= 1 << (MAX_PATH + 1) {
        return None;
    }
    let mut path = Vec::new();
    while code > 1 {
        path.push(code & 1 == 0);
        code >>= 1;
    }
    Some(((addr & 0xFFFF) as u16, path))
}

/// The intrinsic `JAM` calls: `()`. The per-CPU layer stops the CPU; the
/// block jumps to itself.
pub const JAM: &str = "mos6502_jam";

/// The intrinsic WDC `STP` calls: `()`. The per-CPU layer stops the clock
/// until RESET; the block jumps to itself.
pub const STP: &str = "mos6502_stp";

/// The intrinsic WDC `WAI` calls: `()`. The per-CPU layer waits for an
/// interrupt; the block goes on to the next instruction.
pub const WAI: &str = "mos6502_wai";

/// The intrinsic CLI, SEI and PLP call: `(i)`, the I flag from before the
/// instruction. The per-CPU layer's interrupt poll at the block's sync point
/// uses it in place of I.
pub const POLL: &str = "mos6502_poll";

/// The intrinsics that end a block.
const INTRINSICS: [&str; 4] = [JAM, STP, WAI, POLL];

/// An interrupt entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Entry {
    /// IRQ: pushes PC and P with B clear, sets I, jumps through 0xFFFE.
    Irq = 0,
    /// NMI: the same through 0xFFFA.
    Nmi = 1,
    /// RESET: three stack reads in place of the pushes, sets I, jumps
    /// through 0xFFFC. On the HuC6280: no stack cycles, MPR7 to bank 0, the
    /// slow clock, through 0xFFFE.
    Reset = 2,
    /// HuC6280 TIMER: as IRQ through 0xFFFA. (The HuC6280's IRQ is IRQ1,
    /// through 0xFFF8, and its NMI goes through 0xFFFC.)
    Timer = 3,
    /// HuC6280 IRQ2: as IRQ through 0xFFF6, the vector BRK shares.
    Irq2 = 4,
}

impl Entry {
    /// The address of its block.
    pub fn addr(self) -> u64 {
        ENTRY + self as u64
    }
}

/// IRQ and NMI push PC high, PC low and status at S, S-1 and S-2 on
/// page one, wrapping within that page. Unknown S exposes the whole page.
#[must_use]
pub fn interrupt_frame(sp: Option<u32>, addr: u32) -> bool {
    addr >> 8 == 1 && sp.is_none_or(|s| (s as u8).wrapping_sub(addr as u8) < 3)
}

/// Where a block's sync point goes, besides control transfers and the
/// instructions that write I.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum SyncPolicy {
    /// Nowhere else: interrupts are taken at the end of each basic block.
    Blocks,
    /// Also after each instruction that stores to something that may be a
    /// device.
    #[default]
    IoStores,
    /// After every instruction: exact interrupt timing.
    Every,
}

/// What lifting needs to know besides the instruction.
#[derive(Clone, Debug)]
pub struct Options {
    /// Which addresses are memory and which reach a device.
    pub map: IoMap,
    /// Where sync points go.
    pub sync: SyncPolicy,
    /// The CPU.
    pub variant: Variant,
}

impl Options {
    /// The default policy over `map` for the NMOS 6502.
    pub fn new(map: IoMap) -> Options {
        Options {
            map,
            sync: SyncPolicy::default(),
            variant: Variant::Nmos,
        }
    }
}

/// Why an instruction was not lifted.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// The bytes end inside an instruction.
    Decode(DecodeError),
    /// A combination the templates cannot express.
    Unsupported(&'static str),
    /// A synthetic address that names no block.
    Address(u64),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Decode(e) => e.fmt(f),
            LiftError::Unsupported(what) => write!(f, "{what} is not lifted"),
            LiftError::Address(a) => write!(f, "{a:#x} names no block"),
        }
    }
}

impl core::error::Error for LiftError {}

impl From<DecodeError> for LiftError {
    fn from(e: DecodeError) -> LiftError {
        LiftError::Decode(e)
    }
}

/// Whether the opcode byte `code` of `group` has a generated template on
/// `variant`.
pub fn has_template(variant: Variant, group: Group, code: u8) -> bool {
    generated::template(variant.set(), group as u8, code).is_some()
}

/// One lifted block with what the template recorded.
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// The instruction length in bytes (0 for an entry and a taken path).
    pub len: u16,
    /// The instruction bytes fetched: offset from the instruction's address
    /// and cycle.
    pub fetches: Vec<(u16, u32)>,
    /// The block exits to the taken path at the address plus [`HALF`].
    pub decides: bool,
    /// The instruction transfers control (branch, jump, call, return,
    /// interrupt, JAM).
    pub transfer: bool,
    /// Its operand bytes are read from memory when it runs (a live
    /// template, [`lift_bytes_live`]).
    pub live: bool,
}

fn run(
    variant: Variant,
    group: Group,
    code: u8,
    bytes: [u8; 8],
    pc: u16,
    path: &[bool],
    live: bool,
) -> Result<Lifted, LiftError> {
    let template = if live {
        generated::template_live(variant.set(), code)
    } else {
        generated::template(variant.set(), group as u8, code)
    }
    .ok_or(LiftError::Unsupported("an opcode without a template"))?;
    let attempt = |split: bool| {
        let mut b = Builder::new(regs::regs(), variant.bus_width(), u64::from(pc));
        let mut st = St::new(bytes, pc, path, split);
        let Ok(()) = template(u32::from(code), &mut b, &mut st);
        (b, st)
    };
    let (mut b, mut st) = attempt(false);
    if st.need_split() {
        (b, st) = attempt(true);
    }
    if !st.entered() {
        return Err(LiftError::Address(path_addr(pc, path)));
    }
    let fetches = st.fetches.clone();
    let fin = st.finish(&mut b).map_err(LiftError::Unsupported)?;
    let inner = !path.is_empty();
    let len = if inner || group == Group::Accept {
        0
    } else {
        fin.len
    };
    let mut block = b.finish(
        u32::from(len),
        Exit {
            next: fin.next,
            flow: if group == Group::Accept {
                Flow::Jump
            } else {
                fin.flow
            },
        },
    );
    if inner {
        block.pc = path_addr(pc, path);
    }
    Ok(Lifted {
        block,
        len,
        fetches,
        decides: fin.decided,
        transfer: fin.transfer,
        live,
    })
}

/// Places the sync point of `block` and classifies its accesses.
fn finish(mut l: Lifted, opts: &Options, control: bool) -> Lifted {
    let block = relift_ir::dce(&classify_io(&l.block, &opts.map));
    let sets_i = block
        .insts
        .iter()
        .any(|i| matches!(i.op, Op::Set(r, _) if r == regs::FI));
    let stores = || {
        block
            .insts
            .iter()
            .any(|i| matches!(&i.op, Op::IoStore { .. } | Op::Store { .. }))
    };
    let sync = !l.decides
        && (control
            || sets_i
            || match opts.sync {
                SyncPolicy::Blocks => false,
                SyncPolicy::IoStores => stores(),
                SyncPolicy::Every => true,
            });
    let mut block = block;
    if sync {
        block.insts.push(relift_ir::Inst {
            op: Op::Sync,
            width: None,
        });
    }
    l.block = block;
    l
}

/// Lifts the block at `pc` as the frontend does: a plain address is the
/// instruction there; a [`path_addr`] of the instruction is a path through
/// its decisions; [`ENTRY`] plus an [`Entry`] is an interrupt entry.
/// `bytes` start at the instruction (any for an entry); eight are enough
/// for any instruction.
///
/// # Errors
///
/// The bytes end inside an instruction, or the address names no block.
pub fn lift_bytes(bytes: &[u8], pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    lift_with(bytes, pc, opts, false)
}

/// [`lift_bytes`] for code in writable memory: an instruction that does not
/// transfer control and has a live template reads its operand bytes from
/// memory when it runs (`Lifted::live`), so stores to those bytes need no
/// other lifted form; an instruction that transfers control, or whose
/// operands the model uses at lift time, keeps them as lifted. The bytes of
/// an instruction that must match for the lifted block to stay valid are
/// [`matched_bytes`].
///
/// # Errors
///
/// As [`lift_bytes`].
pub fn lift_bytes_live(bytes: &[u8], pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    lift_with(bytes, pc, opts, true)
}

/// Which bytes of the instruction `bytes` (at `pc`, `len` long) a block
/// from [`lift_bytes_live`] depends on: the opcode, and every byte of an
/// instruction that keeps its operands as lifted.
///
/// # Errors
///
/// As [`lift_bytes`].
pub fn matched_bytes(bytes: &[u8], pc: u16, opts: &Options) -> Result<Vec<bool>, LiftError> {
    let l = lift_with(bytes, u64::from(pc), opts, true)?;
    let n = usize::from(l.len.max(1));
    Ok((0..n).map(|i| i == 0 || !l.live).collect())
}

/// Whether the instruction transfers control: on some path of its
/// decisions it leaves for an address other than the next instruction, or
/// it stops, waits or jams. A decision about its own cycles (a page
/// crossing) is not a transfer.
fn transfers(
    v: Variant,
    group: Group,
    code: u8,
    window: [u8; 8],
    real: u16,
    plain: &Lifted,
) -> bool {
    let after = u64::from(real.wrapping_add(plain.len));
    let stops = |l: &Lifted| {
        l.transfer
            || !matches!(l.block.exit.flow, Flow::Jump)
            || l.block
                .insts
                .iter()
                .any(|i| matches!(&i.op, Op::Intrinsic(c) if matches!(c.name, JAM | STP | WAI)))
    };
    let mut work = vec![plain.block.pc];
    let mut seen = std::collections::BTreeSet::new();
    while let Some(pc) = work.pop() {
        if !seen.insert(pc) {
            return true;
        }
        let next = if pc == plain.block.pc {
            None
        } else {
            let Some((addr, path)) = path_of(pc) else {
                return true;
            };
            if addr != real || path.is_empty() {
                return true;
            }
            let Ok(lifted) = run(v, group, code, window, real, &path, false) else {
                return true;
            };
            Some(lifted)
        };
        let l = next.as_ref().unwrap_or(plain);
        if stops(l) {
            return true;
        }
        match l.block.exit.next {
            Next::Const(n) if n == after => {}
            Next::Select {
                taken, not_taken, ..
            } if l.decides => {
                work.extend([taken, not_taken].into_iter().filter(|n| *n != after));
            }
            _ => return true,
        }
    }
    false
}

/// Whether opcode `code` has a live template under `variant`.
#[must_use]
pub fn has_live(variant: Variant, code: u8) -> bool {
    generated::template_live(variant.set(), code).is_some()
}

fn lift_with(bytes: &[u8], pc: u64, opts: &Options, want_live: bool) -> Result<Lifted, LiftError> {
    let v = opts.variant;
    if pc & !0xFFFF == ENTRY {
        let code = u8::try_from(pc & 0xFFFF)
            .ok()
            .filter(|c| *c < v.entries())
            .ok_or(LiftError::Address(pc))?;
        let l = run(v, Group::Accept, code, [0; 8], 0, &[], false)?;
        let mut l = finish(l, opts, true);
        l.block.pc = pc;
        return Ok(l);
    }
    let (real, path) = path_of(pc).ok_or(LiftError::Address(pc))?;
    let (group, code) = decode(bytes)?;
    let mut window = [0u8; 8];
    for (w, b) in window.iter_mut().zip(bytes) {
        *w = *b;
    }
    let plain = run(v, group, code, window, real, &[], false)?;
    if usize::from(plain.len) > bytes.len() {
        return Err(LiftError::Decode(DecodeError::Short));
    }
    let len = plain.len;
    let transfer = transfers(v, group, code, window, real, &plain);
    let live = if want_live && path.is_empty() && group == Group::Base && !transfer {
        run(v, group, code, window, real, &[], true)
            .ok()
            .filter(|l| !l.decides && l.block.exit.next == plain.block.exit.next)
    } else {
        None
    };
    let l = if let Some(l) = live {
        l
    } else if path.is_empty() {
        plain
    } else {
        run(v, group, code, window, real, &path, false)?
    };
    let mut l = l;
    l.transfer = transfer;
    let after = u64::from(real.wrapping_add(len));
    let control = l
        .block
        .insts
        .iter()
        .any(|i| matches!(&i.op, Op::Intrinsic(c) if INTRINSICS.contains(&c.name)))
        || !matches!(l.block.exit.flow, Flow::Jump)
        || !matches!(l.block.exit.next, Next::Const(n) if n == after);
    Ok(finish(l, opts, control))
}
