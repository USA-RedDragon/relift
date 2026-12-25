//! Lifting 6809 instructions to `relift-ir` from the templates generated
//! from the Sail model (`cpus/m6809/sail/m6809.sail`).
//!
//! One instruction is one block, except one whose bus cycles depend on a
//! run-time condition (RTI, which pulls the whole state or only PC by the E
//! flag it has just pulled): that is three blocks, because the IR has no
//! conditional load. The head, at the instruction's address, runs up to the
//! decision and exits to the block of the outcome: the condition true at
//! the address plus [`HALF`], false at the address plus [`OTHER`].
//!
//! Every bus cycle, the dummy reads included, is an `IoLoad` or `IoStore`
//! of kind `Any`, so the guest's [`IoMap`] decides (at lift time for a
//! constant address) whether one reaches a device; the instruction's own
//! bytes are lift-time constants. The clock is charged in cycles up to each
//! access before the access, and the rest at the end.
//!
//! Control transfers end in a sync point, and so do the instructions that
//! write the I flag; other instructions follow the [`SyncPolicy`].

mod generated;
mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, IoMap, Next, Op, Width, classify_io};

use crate::decode::{DecodeError, Group, decode};
use crate::regs;
use rt::{Phase, St};

/// A generated template: emits the instruction's operations.
type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), rt::LiftError>;

/// Added to the address of an instruction that decides to name the block
/// that follows a true condition. The low 16 bits are the address of the
/// instruction.
pub const HALF: u64 = 0x1_0000;

/// Added to the address of an instruction that decides to name the block
/// that follows a false condition.
pub const OTHER: u64 = 0x2_0000;

/// The address of the interrupt entry blocks: [`ENTRY`] plus the
/// [`Entry`] code.
pub const ENTRY: u64 = 0x4_0000;

/// The intrinsic CWAI calls once its registers are pushed: `() -> vector`,
/// the address of the vector of the line that ended the wait (0xFFF8 IRQ,
/// 0xFFF6 FIRQ, 0xFFFC NMI).
pub const WAIT_CWAI: &str = "m6809_wait_cwai";

/// The intrinsic SYNC calls: `()`, which returns when a line is asserted.
pub const WAIT_SYNC: &str = "m6809_wait_sync";

/// An interrupt entry: the block at [`ENTRY`] plus its code. The runtime
/// stores the address to return to in the `pc` register before it runs one.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Entry {
    /// IRQ: every register pushed, I set, vector 0xFFF8.
    Irq = 0,
    /// FIRQ: PC and CC pushed with E clear, I and F set, vector 0xFFF6.
    Firq = 1,
    /// NMI: every register pushed, I and F set, vector 0xFFFC.
    Nmi = 2,
    /// RESET: DP cleared, I and F set, vector 0xFFFE.
    Reset = 3,
    /// The vector fetch after CWAI, through the vector the stop left in
    /// the `vec` register.
    Wake = 4,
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

/// Whether the opcode byte `code` of `group` has a generated template.
pub fn has_template(group: Group, code: u8) -> bool {
    generated::template(group as u8, code).is_some()
}

/// One lifted block with what the template recorded.
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// The instruction length in bytes (0 for a block after a decision).
    pub len: u16,
    /// The instruction bytes fetched: offset from the instruction's address
    /// and cycle.
    pub fetches: Vec<(u16, u32)>,
    /// The block exits to the blocks at the address plus [`HALF`] and plus
    /// [`OTHER`].
    pub decides: bool,
    /// A sync point the template forces or forbids.
    pub sync: Option<bool>,
}

fn run(
    (group, code, pre): (Group, u8, u16),
    bytes: &[u8],
    pc: u16,
    phase: Phase,
) -> Result<Lifted, LiftError> {
    let template = generated::template(group as u8, code)
        .ok_or(LiftError::Unsupported("an opcode without a template"))?;
    let mut b = Builder::new(regs::regs(), Width::W16, u64::from(pc));
    let mut st = St::new(bytes, pre, pc, phase);
    let Ok(()) = template(u32::from(code), &mut b, &mut st);
    let fetches = st.fetches.clone();
    let fin = st.finish(&mut b).map_err(LiftError::Unsupported)?;
    let len = if phase == Phase::Head && group != Group::Accept {
        fin.len
    } else {
        0
    };
    let mut block = b.finish(
        u32::from(len),
        Exit {
            next: fin.next,
            flow: fin.flow,
        },
    );
    match phase {
        Phase::Head => {}
        Phase::Then => block.pc = HALF | u64::from(pc),
        Phase::Else => block.pc = OTHER | u64::from(pc),
    }
    Ok(Lifted {
        block,
        len,
        fetches,
        decides: fin.decided && phase == Phase::Head,
        sync: fin.sync,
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
    let sync = l.sync.unwrap_or_else(|| {
        !l.decides
            && (control
                || sets_i
                || match opts.sync {
                    SyncPolicy::Blocks => false,
                    SyncPolicy::IoStores => stores(),
                    SyncPolicy::Every => true,
                })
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
/// instruction there; the instruction's address plus [`HALF`] or [`OTHER`]
/// is the block after its decision. `bytes` start at the instruction; five
/// are enough for any instruction.
///
/// # Errors
///
/// The bytes end inside an instruction, or the address names no block.
pub fn lift_bytes(bytes: &[u8], pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    if pc & !0xFFFF == ENTRY {
        let code = u8::try_from(pc & 0xFFFF)
            .ok()
            .filter(|c| *c <= Entry::Wake as u8)
            .ok_or(LiftError::Address(pc))?;
        let l = run((Group::Accept, code, 0), &[], 0, Phase::Head)?;
        let mut l = finish(l, opts, true);
        l.block.pc = pc;
        return Ok(l);
    }
    let phase = match pc & !0xFFFF {
        0 => Phase::Head,
        HALF => Phase::Then,
        OTHER => Phase::Else,
        _ => return Err(LiftError::Address(pc)),
    };
    let real = (pc & 0xFFFF) as u16;
    let form = decode(bytes)?;
    let plain = run(form, bytes, real, Phase::Head)?;
    if usize::from(plain.len) > bytes.len() {
        return Err(LiftError::Decode(DecodeError::Short));
    }
    if phase != Phase::Head && !plain.decides {
        return Err(LiftError::Address(pc));
    }
    let len = plain.len;
    let l = if phase == Phase::Head {
        plain
    } else {
        run(form, bytes, real, phase)?
    };
    let after = u64::from(real.wrapping_add(len));
    let control = !matches!(l.block.exit.flow, Flow::Jump)
        || !matches!(l.block.exit.next, Next::Const(n) if n == after);
    Ok(finish(l, opts, control))
}
