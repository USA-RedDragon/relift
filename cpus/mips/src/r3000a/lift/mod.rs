//! Lifting with the generated templates: the integer, load and store,
//! branch and system classes and the GTE (COP2), with the load delay slot
//! exact (see [`rt`] and `cpus/mips/README.md`).

mod generated;
pub mod rt;

use std::fmt;

use relift_ir::{Block, Builder, CmpOp, Next, Width};

use super::decode::{self, Encoding};
use super::regs;
use crate::common;
use crate::common::lift::Profile;
use crate::common::rt::Core;
pub use rt::{EXC_GUARD, Exc, IN_DELAY, LOAD_CYCLES, St};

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

    fn reserved(st: &mut St, b: &mut Builder, word: u32) -> Option<Encoding> {
        // A coprocessor word the chip does not define (a COP0 or COP2
        // function or rs field, COP1 and COP3, loads and stores of 0 to 3)
        // is a no-op when the coprocessor is usable (ps1-tests cpu/cop); the other words raise a
        // reserved instruction exception.
        match word >> 26 {
            op @ (0x10..=0x13 | 0x30..=0x33 | 0x38..=0x3b) => st.check_cop(b, op & 3, None),
            _ => st.exception(b, Exc::ResI, None, None),
        }
        Some(Encoding::Sll)
    }

    fn template(enc: Encoding) -> Result<GenFn, LiftError> {
        generated::template(enc).ok_or(LiftError::Unsupported(enc))
    }

    fn lift_instruction(
        &mut self,
        enc: Encoding,
        word: u32,
        b: &mut Builder,
        template: GenFn,
    ) -> Result<(), LiftError> {
        self.wait_before_memory = matches!(enc, Encoding::Lwc2 | Encoding::Swc2);
        template(word, b, self)?;
        // Register writes are still pending. The template has emitted its
        // coprocessor guard, so a faulting instruction won't touch the clock.
        match enc {
            Encoding::Cop2 => St::gte_command(b, word),
            Encoding::Mfc2 | Encoding::Cfc2 | Encoding::Mtc2 | Encoding::Ctc2 => St::gte_wait(b),
            _ => {}
        }
        Ok(())
    }

    fn fetch(&mut self, b: &mut Builder, pc: u64) -> Option<[usize; 2]> {
        Some(St::icache_fetch(b, pc as u32))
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

/// Where the twins of a program's code are. A twin is the copy of an
/// instruction that runs with a load of one register in flight. The code is
/// `span` bytes from `lo`; the twins of the register at index `k` of `regs`
/// are the same bytes `(k + 1) * (span + 4)` above, so one dispatch table and one
/// module image cover code and twins.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Twins {
    /// The registers that have twins.
    pub regs: Vec<u8>,
    /// The first address of the code.
    pub lo: u32,
    /// The bytes of code, a multiple of 4.
    pub span: u32,
}

impl Twins {
    /// No twins, for code at `lo` and `span` bytes long.
    #[must_use]
    pub fn none(lo: u32, span: u32) -> Twins {
        Twins {
            regs: Vec::new(),
            lo,
            span,
        }
    }

    fn slot(&self, reg: u8) -> Option<u32> {
        self.regs.iter().position(|&r| r == reg).map(|k| k as u32)
    }

    /// The distance between one copy of the code and the next: the code
    /// and the address after its last instruction, which a block may exit
    /// to and which is no copy's first instruction.
    fn stride(&self) -> u32 {
        self.span + 4
    }

    fn offset(&self, k: u32) -> u32 {
        (k + 1) * self.stride()
    }

    /// The address of the twin of the instruction at `pc` for a load of
    /// `reg` in flight, if `reg` has twins and `pc` is in the code.
    #[must_use]
    pub fn pc(&self, pc: u32, reg: u8) -> Option<u32> {
        let k = self.slot(reg)?;
        (pc.wrapping_sub(self.lo) < self.span).then(|| pc + self.offset(k))
    }

    /// What `pc` is: the instruction's own address, and the register of
    /// the load in flight when `pc` is a twin's.
    #[must_use]
    pub fn resolve(&self, pc: u32) -> (u32, Option<u8>) {
        let d = pc.wrapping_sub(self.lo);
        let stride = self.stride();
        if self.span != 0 && d >= stride && d < stride * (self.regs.len() as u32 + 1) {
            let (k, at) = (d / stride, d % stride);
            if at < self.span {
                return (self.lo + at, Some(self.regs[k as usize - 1]));
            }
        }
        (pc, None)
    }
}

/// Lifts the instruction `word` at `pc`; when it has a delay slot, `slot`
/// (the word at `pc + 4`) is lifted into the same block. Addresses are 32
/// bits. No load is in flight when the block starts, and a load the block
/// leaves in flight stays in `LoadReg` and `LoadVal`.
///
/// # Errors
///
/// An instruction does not lift.
pub fn lift(pc: u32, word: u32, slot: u32) -> Result<Lifted, LiftError> {
    lift_with(St::new(u64::from(pc)), pc, word, slot)
}

/// [`lift`] for a block entered with a load of general register `reg` (1
/// to 31) in flight: its value is in `LoadVal`, and the block applies it
/// after its first instruction.
///
/// # Errors
///
/// An instruction does not lift.
pub fn lift_pending(pc: u32, word: u32, slot: u32, reg: u8) -> Result<Lifted, LiftError> {
    lift_with(St::with_pending(u64::from(pc), reg), pc, word, slot)
}

/// The block at `pc` (an instruction's address, or its twin's) of a program
/// with `twins`. A load the block leaves in flight sends the exit to the
/// successor's twin: the constant, the fall through, and a computed target
/// by arithmetic on it (a computed target without a twin ends in a dispatch
/// miss, reported, never a silent wrong result). The block's `pc` stays
/// the address it was asked at.
///
/// # Errors
///
/// An instruction does not lift, or a load is left in flight for a
/// register that has no twins.
pub fn lift_twin(twins: &Twins, pc: u32, word: u32, slot: u32) -> Result<Lifted, LiftError> {
    let (real, pending) = twins.resolve(pc);
    let mut st = match pending {
        Some(r) => St::with_pending(u64::from(real), r),
        None => St::new(u64::from(real)),
    };
    let mut b = Builder::new(regs::regs(), Width::W32, u64::from(real));
    let mut body = common::lift::body(&mut b, &mut st, u64::from(real), word, slot)?;
    let exception = st.exception_static();
    let pending_out = st.pending_out();
    if let Some(r) = pending_out {
        let Some(k) = twins.slot(r) else {
            return Err(LiftError::NoTwins(r));
        };
        let off = twins.offset(k);
        let tw = |t: u64| {
            let t = t as u32;
            if t.wrapping_sub(twins.lo) < twins.span {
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
                let lo = b.konst(Width::W32, u128::from(twins.lo));
                let d = b.sub(v, lo);
                let lim = b.konst(Width::W32, u128::from(twins.span));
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
