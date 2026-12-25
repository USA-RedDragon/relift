//! Lifting SPC700 instructions to `relift-ir` from the templates generated
//! from the Sail model (`cpus/spc700/sail/spc700.sail`).
//!
//! One instruction is one block at its 16-bit address. A conditional
//! branch is one block too: its taken path differs from the path not
//! taken only in two internal cycles, which put nothing on the bus, so the
//! block charges them with a `TickIf` and exits through a `Next::Select`.
//! No instruction has a memory cycle that depends on run-time state.
//!
//! Every data cycle is an `IoLoad` or `IoStore` of kind `Any`, so the
//! guest's [`IoMap`] decides (at lift time for a constant address) whether
//! one reaches a device. The instruction's own bytes, and the dummy read
//! of the byte after a one-byte opcode, are lift-time constants with their
//! cycle recorded ([`Lifted::fetches`], [`Lifted::dummies`]); an internal
//! cycle is only its clock. With [`Options::trace`] the block also calls
//! [`IDLE`] for each internal cycle, so a test sees every cycle.
//!
//! The SNES has no interrupt lines into the SPC700: BRK is an opcode, and
//! there are no interrupt entry blocks. Control transfers end in a sync
//! point, and so do the instructions that write I, SLEEP and STOP; other
//! instructions follow the [`SyncPolicy`].

mod generated;
mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, IoMap, Next, Op, Width, classify_io};

use crate::decode::{DecodeError, decode};
use crate::regs;
use rt::St;

/// A generated template: emits the instruction's operations.
type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), rt::LiftError>;

/// The intrinsic SLEEP calls: `(pc)`, the 16-bit address of the SLEEP. The
/// per-CPU layer repeats the halt round (a read of the byte after the
/// opcode, an internal cycle) while the CPU sleeps; on the SNES nothing
/// wakes it. The block then goes on to the next instruction.
pub const SLEEP: &str = "spc700_sleep";

/// The intrinsic STOP calls: `(pc)`, the 16-bit address of the STOP. The
/// per-CPU layer repeats the halt round until reset; the block then goes
/// on to the next instruction.
pub const STOP: &str = "spc700_stop";

/// The intrinsic of an internal cycle under [`Options::trace`]: `(on)`,
/// the cycle taken when `on` is 1.
pub const IDLE: &str = "spc700_idle";

/// Where a block's sync point goes, besides control transfers and the
/// instructions that write I.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum SyncPolicy {
    /// Nowhere else.
    Blocks,
    /// Also after each instruction that stores to something that may be a
    /// device.
    #[default]
    IoStores,
    /// After every instruction.
    Every,
}

/// What lifting needs to know besides the instruction.
#[derive(Clone, Debug)]
pub struct Options {
    /// Which addresses are memory and which reach a device.
    pub map: IoMap,
    /// Where sync points go.
    pub sync: SyncPolicy,
    /// Calls [`IDLE`] for every internal cycle.
    pub trace: bool,
}

impl Options {
    /// The default policy over `map`.
    pub fn new(map: IoMap) -> Options {
        Options {
            map,
            sync: SyncPolicy::default(),
            trace: false,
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
    /// A block address above 16 bits.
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

/// Whether the opcode byte `code` has a generated template.
pub fn has_template(code: u8) -> bool {
    generated::template(code).is_some()
}

/// One lifted block with what the template recorded.
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// The instruction length in bytes.
    pub len: u16,
    /// The instruction bytes fetched: offset from the instruction's address
    /// and cycle.
    pub fetches: Vec<(u16, u32)>,
    /// The dummy reads of the byte after a one-byte opcode: offset from the
    /// instruction's address and cycle. Their value is never used.
    pub dummies: Vec<(u16, u32)>,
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
    let sync = control
        || sets_i
        || match opts.sync {
            SyncPolicy::Blocks => false,
            SyncPolicy::IoStores => stores(),
            SyncPolicy::Every => true,
        };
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

/// Lifts the instruction at the 16-bit address `pc`. `bytes` start at the
/// instruction; three are enough for any instruction.
///
/// # Errors
///
/// The bytes end inside an instruction, or the address is above 16 bits.
pub fn lift_bytes(bytes: &[u8], pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    let real = u16::try_from(pc).map_err(|_| LiftError::Address(pc))?;
    let code = decode(bytes)?;
    let template =
        generated::template(code).ok_or(LiftError::Unsupported("an opcode without a template"))?;
    let mut window = [0u8; 4];
    for (w, b) in window.iter_mut().zip(bytes) {
        *w = *b;
    }
    let mut b = Builder::new(regs::regs(), Width::W16, pc);
    let mut st = St::new(window, real, opts.trace);
    let Ok(()) = template(u32::from(code), &mut b, &mut st);
    let fetches = st.fetches.clone();
    let dummies = st.dummies.clone();
    let fin = st.finish(&mut b).map_err(LiftError::Unsupported)?;
    if usize::from(fin.len) > bytes.len() {
        return Err(LiftError::Decode(DecodeError::Short));
    }
    let block = b.finish(
        u32::from(fin.len),
        Exit {
            next: fin.next,
            flow: fin.flow,
        },
    );
    let after = u64::from(real.wrapping_add(fin.len));
    let control = fin.halts
        || !matches!(block.exit.flow, Flow::Jump)
        || !matches!(block.exit.next, Next::Const(n) if n == after);
    let l = Lifted {
        block,
        len: fin.len,
        fetches,
        dummies,
    };
    Ok(finish(l, opts, control))
}
