//! Lifting CP1610 instructions to `relift-ir` from the templates generated
//! from the Sail model (`cpus/cp1610/sail/cp1610.sail`).
//!
//! Addresses are word addresses (the IR's address width is 16 bits and
//! every access is one 16-bit word). One instruction is one block, with two
//! kinds of synthetic address:
//!
//! * The instruction after SDBD is the block at its address plus [`DBD`]:
//!   SDBD's block exits there, and the instruction runs with the latch set
//!   (its operand is two reads, low byte then high byte).
//! * An entry (the interrupt sequence, reset) is the block at [`ENTRY`] plus
//!   [`Entry`]; the interrupt reads the address it returns to from
//!   [`regs::PC`](crate::regs::PC), which the runtime stores first.
//!
//! Every bus cycle is an `IoLoad` or `IoStore` of kind `Any`, so the
//! guest's [`IoMap`] decides (at lift time for a constant address) whether
//! one reaches a device; the instruction's own words are lift-time
//! constants. The clock is charged in cycles up to each access before the
//! access, and the rest at the end.
//!
//! Whether an interrupt may follow an instruction is a lift-time fact of
//! its template ([`Lifted::interruptible`], [`interruptible`]): the blocks
//! of SDBD, EIS, DIS, TCI, CLRC, SETC, the shifts and rotates and MVO never
//! end in a sync point, so an interrupt waits for the next instruction that
//! is interruptible. Other control transfers end in a sync point, and so do
//! the instructions that write I; the rest follow the [`SyncPolicy`].

mod generated;
mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, IoMap, Next, Op, Width, classify_io};

use crate::decode::{DecodeError, Group, decode};
use crate::regs;
use rt::St;

/// A generated template: emits the instruction's operations.
type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), rt::LiftError>;

/// Added to the address of an instruction to name its block after SDBD.
/// The low 16 bits are the address of the instruction.
pub const DBD: u64 = 0x1_0000;

/// The address of the entry blocks: [`ENTRY`] plus the [`Entry`].
pub const ENTRY: u64 = 0x2_0000;

/// The intrinsic HLT calls: `()`. The per-CPU layer halts after the next
/// instruction.
pub const HLT: &str = "cp1610_hlt";

/// The intrinsic TCI calls: `()`, the terminate-current-interrupt pulse.
pub const TCI: &str = "cp1610_tci";

/// The intrinsic SIN calls: `()`, the PCIT pulse of a software interrupt.
pub const SIN: &str = "cp1610_sin";

/// The intrinsic BEXT calls: `(line: u8) -> u1`, the external condition
/// line 0 to 15 the instruction selects.
pub const BEXT: &str = "cp1610_bext";

/// An entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Entry {
    /// The interrupt sequence: pushes the return address and jumps to
    /// 0x1004, the address the interrupting device gives.
    Interrupt = 0,
    /// Reset: jumps to 0x1000.
    Reset = 1,
}

impl Entry {
    /// The address of its block.
    pub fn addr(self) -> u64 {
        ENTRY + self as u64
    }
}

/// Where a block's sync point goes, besides control transfers and the
/// instructions that write I.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum SyncPolicy {
    /// Nowhere else: interrupts are taken at the end of each basic block.
    Blocks,
    /// Also after each interruptible instruction that stores to something
    /// that may be a device.
    #[default]
    IoStores,
    /// After every interruptible instruction: exact interrupt timing.
    Every,
}

/// What lifting needs to know besides the instruction.
#[derive(Clone, Debug)]
pub struct Options {
    /// Which addresses are memory and which reach a device.
    pub map: IoMap,
    /// Where sync points go.
    pub sync: SyncPolicy,
}

impl Options {
    /// The default policy over `map`.
    pub fn new(map: IoMap) -> Options {
        Options {
            map,
            sync: SyncPolicy::default(),
        }
    }
}

/// Why an instruction was not lifted.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// The words end inside an instruction.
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

/// Whether `code` of `group` has a generated template.
pub fn has_template(group: Group, code: u16) -> bool {
    generated::template(group as u8, code).is_some()
}

/// One lifted block with what the template recorded.
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// The instruction length in words (0 for an entry).
    pub len: u16,
    /// The instruction words fetched: offset from the instruction's address
    /// and cycle.
    pub fetches: Vec<(u16, u32)>,
    /// An interrupt may be taken after the instruction.
    pub interruptible: bool,
}

fn run(group: Group, code: u16, words: [u16; 3], pc: u16) -> Result<Lifted, LiftError> {
    let template = generated::template(group as u8, code)
        .ok_or(LiftError::Unsupported("an instruction without a template"))?;
    let mut b = Builder::new(regs::regs(), Width::W16, u64::from(pc));
    let mut st = St::new(words, pc);
    let Ok(()) = template(u32::from(code), &mut b, &mut st);
    let fetches = st.fetches.clone();
    let interruptible = !st.no_interrupt;
    let fin = st.finish(&mut b).map_err(LiftError::Unsupported)?;
    let len = if group == Group::Accept { 0 } else { fin.len };
    let block = b.finish(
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
    Ok(Lifted {
        block,
        len,
        fetches,
        interruptible,
    })
}

/// Whether an interrupt may follow the instruction `code` of `group`: a
/// fact of its template, the same at every address.
pub fn interruptible(group: Group, code: u16) -> bool {
    let words = match group {
        Group::Jump => [0x004, ((code & 0xC) << 6) | (code & 3), 0],
        _ => [code, 0, 0],
    };
    run(group, code, words, 0x1000).is_ok_and(|l| l.interruptible)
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
    let sync = l.interruptible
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
/// instruction there; the instruction's address plus [`DBD`] is that
/// instruction after SDBD; [`ENTRY`] plus an [`Entry`] is an entry. `words`
/// start at the instruction (any for an entry); three are enough for any
/// instruction.
///
/// # Errors
///
/// The words end inside an instruction, or the address names no block.
pub fn lift_words(words: &[u16], pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    if pc & !0xFFFF == ENTRY {
        let code = u16::try_from(pc & 0xFFFF)
            .ok()
            .filter(|c| *c < 2)
            .ok_or(LiftError::Address(pc))?;
        let l = run(Group::Accept, code, [0; 3], 0)?;
        let mut l = finish(l, opts, true);
        l.block.pc = pc;
        return Ok(l);
    }
    let double = match pc & !0xFFFF {
        0 => false,
        DBD => true,
        _ => return Err(LiftError::Address(pc)),
    };
    let real = (pc & 0xFFFF) as u16;
    let (group, code) = decode(words, double)?;
    let mut window = [0u16; 3];
    for (w, x) in window.iter_mut().zip(words) {
        *w = *x;
    }
    let mut l = run(group, code, window, real)?;
    if usize::from(l.len) > words.len() {
        return Err(LiftError::Decode(DecodeError::Short));
    }
    if double {
        l.block.pc = pc;
    }
    let after = u64::from(real.wrapping_add(l.len));
    let control = l.block.insts.iter().any(
        |i| matches!(&i.op, Op::Intrinsic(c) if c.name == HLT || c.name == SIN || c.name == TCI),
    ) || !matches!(l.block.exit.flow, Flow::Jump)
        || !matches!(l.block.exit.next, Next::Const(n) if n == after);
    let prefix = matches!(l.block.exit.next, Next::Const(n) if n == DBD | after);
    Ok(finish(l, opts, control && !prefix))
}
