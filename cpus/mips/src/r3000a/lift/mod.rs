//! Lifting with the generated templates: the integer, load and store,
//! branch and system classes and the GTE (COP2), with the load delay slot
//! exact (see [`rt`] and `cpus/mips/README.md`).

mod generated;
pub mod rt;

use std::fmt;

use relift_ir::{BinOp, Block, Builder, CmpOp, Next, Width};

use super::decode::{self, Encoding};
use super::regs;
use crate::common;
use crate::common::lift::Profile;
use crate::common::rt::Core;
pub use rt::{EXC_GUARD, Exc, IN_DELAY, St};

/// Why an instruction did not lift.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// No R3000A encoding matches the word: a reserved instruction.
    Reserved(u32),
    /// The encoding has no template.
    Unsupported(Encoding),
    /// The field values make the instruction undefined.
    Undefined(Encoding),
    /// The field values make it unpredictable and the overlay pins no
    /// R3000A behavior.
    Unpredictable(Encoding),
    /// The delay slot holds a branch or a jump.
    BranchInDelaySlot(Encoding),
    /// A load is left in flight for a register the program has no twins
    /// for.
    NoTwins(u8),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Reserved(w) => write!(f, "{w:#010x} is a reserved instruction"),
            LiftError::Unsupported(e) => write!(f, "{} has no template", e.name()),
            LiftError::Undefined(e) => write!(f, "{} is undefined", e.name()),
            LiftError::Unpredictable(e) => write!(f, "{} is unpredictable", e.name()),
            LiftError::BranchInDelaySlot(e) => write!(f, "{} is in a delay slot", e.name()),
            LiftError::NoTwins(r) => {
                write!(f, "a load of r{r} is left in flight and r{r} has no twins")
            }
        }
    }
}

/// A generated template.
pub(crate) type GenFn = common::lift::Template<St, LiftError>;

/// Whether `enc` has a template.
pub fn has_template(enc: Encoding) -> bool {
    generated::template(enc).is_some()
}

/// One lifted instruction, or a branch and its delay slot.
pub struct Lifted {
    /// The encodings, the branch's first.
    pub encs: Vec<Encoding>,
    /// The block.
    pub block: Block,
    /// The exception the block always raises, if any.
    pub exception: Option<Exc>,
    /// The register of the load the block leaves in flight, if any: the
    /// next block is lifted with [`lift_pending`], or the load is applied
    /// when the next instruction neither reads nor writes the register.
    pub pending_out: Option<u8>,
}

impl Profile for St {
    type Enc = Encoding;
    type Err = LiftError;

    fn core(&mut self) -> &mut Core {
        St::core(self)
    }

    fn decode(word: u32) -> Result<Encoding, LiftError> {
        decode::decode(word).ok_or(LiftError::Reserved(word))
    }

    fn template(enc: Encoding) -> Result<GenFn, LiftError> {
        generated::template(enc).ok_or(LiftError::Unsupported(enc))
    }

    fn after_first(&mut self, b: &mut Builder) {
        St::after_first(self, b);
    }

    fn before_finish(&mut self, b: &mut Builder) {
        St::before_finish(self, b);
    }

    fn slot_ok(enc: Encoding) -> Result<(), LiftError> {
        if enc.has_delay_slot() {
            return Err(LiftError::BranchInDelaySlot(enc));
        }
        Ok(())
    }
}

/// The distance between the addresses of the twins of one register: the
/// twin of the instruction at `pc` that runs with a load of the register
/// in flight is at `pc + TWIN_STEP * (n + 1)` for the register's index `n`
/// in the program's list of registers with twins. Code lives in the first
/// 2 MiB of KSEG0 (code in the RAM mirrors above is not lifted); each
/// register's twins take the next 2 MiB.
pub const TWIN_STEP: u32 = 0x0020_0000;

/// The first address of the twins' space.
pub const TWIN_BASE: u32 = 0x8000_0000;

/// The address of the twin of the instruction at `pc` (in KSEG0 below
/// 2 MiB) for the load of register `reg` in flight, when `reg` is in
/// `twins`, the registers the program has twins for.
#[must_use]
pub fn twin_pc(twins: &[u8], pc: u32, reg: u8) -> Option<u32> {
    let n = twins.iter().position(|&r| r == reg)? as u32;
    (pc.wrapping_sub(TWIN_BASE) < TWIN_STEP).then(|| pc + TWIN_STEP * (n + 1))
}

/// What an address is: the instruction's own address and the register of
/// the load in flight when it is a twin's.
#[must_use]
pub fn resolve(twins: &[u8], pc: u32) -> (u32, Option<u8>) {
    let d = pc.wrapping_sub(TWIN_BASE);
    let n = d / TWIN_STEP;
    if d < TWIN_STEP * (twins.len() as u32 + 1) && n >= 1 && (n as usize) <= twins.len() {
        (pc - TWIN_STEP * n, Some(twins[n as usize - 1]))
    } else {
        (pc, None)
    }
}

/// Lifts the instruction `word` at `pc`; when it has a delay slot, `slot`
/// (the word at `pc + 4`) is lifted into the same block. Addresses are 32
/// bits. No load is in flight when the block starts, and a load the block
/// leaves in flight stays in `LoadReg` and `LoadVal`.
pub fn lift(pc: u32, word: u32, slot: u32) -> Result<Lifted, LiftError> {
    lift_with(St::new(u64::from(pc)), pc, word, slot)
}

/// [`lift`] for a block entered with a load of general register `reg` (1
/// to 31) in flight: its value is in `LoadVal`, and the block applies it
/// after its first instruction.
pub fn lift_pending(pc: u32, word: u32, slot: u32, reg: u8) -> Result<Lifted, LiftError> {
    lift_with(St::with_pending(u64::from(pc), reg), pc, word, slot)
}

/// The block at `pc` of a program with twins for the registers `twins`:
/// `pc` is the instruction's own address, or its twin's for a load in
/// flight ([`resolve`]). A load the block leaves in flight sends the exit
/// to the successor's twin (an exit to an address outside KSEG0's first
/// 2 MiB keeps it in `LoadReg` and `LoadVal` without a twin), a computed
/// one by arithmetic on the target. The block's `pc` stays `pc`.
///
/// # Errors
///
/// An instruction does not lift, or a load is left in flight for a
/// register that has no twins.
pub fn lift_twin(twins: &[u8], pc: u32, word: u32, slot: u32) -> Result<Lifted, LiftError> {
    let (real, pending) = resolve(twins, pc);
    let mut st = match pending {
        Some(r) => St::with_pending(u64::from(real), r),
        None => St::new(u64::from(real)),
    };
    let mut b = Builder::new(regs::regs(), Width::W32, u64::from(real));
    let mut body = common::lift::body(&mut b, &mut st, u64::from(real), word, slot)?;
    let exception = st.exception_static();
    let pending_out = st.pending_out();
    if let Some(r) = pending_out {
        let Some(k) = twins.iter().position(|&t| t == r) else {
            return Err(LiftError::NoTwins(r));
        };
        let off = TWIN_STEP * (k as u32 + 1);
        let tw = |t: u64| {
            let t = t as u32;
            if t.wrapping_sub(TWIN_BASE) < TWIN_STEP {
                u64::from(t + off)
            } else {
                u64::from(t)
            }
        };
        match body.exit.next {
            Next::Const(t) => body.exit.next = Next::Const(tw(t)),
            Next::Select {
                cond,
                taken,
                not_taken,
            } => {
                body.exit.next = Next::Select {
                    cond,
                    taken: tw(taken),
                    not_taken: tw(not_taken),
                }
            }
            Next::Dynamic(v) => {
                let v = b.trunc(v, Width::W32);
                let base = b.konst(Width::W32, u128::from(TWIN_BASE));
                let d = b.bin(BinOp::Sub, v, base);
                let lim = b.konst(Width::W32, u128::from(TWIN_STEP));
                let inside = b.cmp(CmpOp::Ult, d, lim);
                let step = b.konst(Width::W32, u128::from(off));
                let moved = b.add(v, step);
                let to = b.select(inside, moved, v);
                body.exit.next = Next::Dynamic(to);
            }
        }
    }
    let mut block = common::lift::finish(b, &body);
    block.pc = u64::from(pc);
    Ok(Lifted {
        encs: body.encs,
        block,
        exception,
        pending_out,
    })
}

fn lift_with(mut st: St, pc: u32, word: u32, slot: u32) -> Result<Lifted, LiftError> {
    let pc = u64::from(pc);
    let mut b = Builder::new(regs::regs(), Width::W32, pc);
    let body = common::lift::body(&mut b, &mut st, pc, word, slot)?;
    let exception = st.exception_static();
    let pending_out = st.pending_out();
    let block = common::lift::finish(b, &body);
    Ok(Lifted {
        encs: body.encs,
        block,
        exception,
        pending_out,
    })
}
