//! Lifting V810 instructions to `relift-ir` from the templates generated
//! from the Sail models (`cpus/v810/sail`), and the template state `St`
//! they run against.
//!
//! A block is one instruction at its address, 2 or 4 bytes. An illegal
//! instruction lifts to the illegal instruction exception (code 0xFF90),
//! which saves its own address and restarts it. A bit-string instruction
//! moves (or searches) at most one word and branches back to itself while
//! bits are left, so interrupts are taken between words.
//!
//! The entry blocks run exception processing for the runtime, at
//! [`entry`]`(kind, arg)`: [`Entry::Interrupt`] with the level as `arg`,
//! [`Entry::Nmi`], [`Entry::Fatal`] with the exception code as `arg`, and
//! [`Entry::AddressTrap`]; each saves [`regs::RET`](crate::regs::RET),
//! which the runtime stores first. An instruction that takes a fatal
//! exception (one with PSW.NP set) sets [`regs::FATAL`](crate::regs::FATAL)
//! to `0x10000` plus the code and `RET` to the PC to save, and ends in a
//! sync point at which the runtime runs the fatal entry.
//!
//! Data accesses are `IoLoad` and `IoStore` of kind `Any`, little-endian,
//! so the guest's [`IoMap`] decides whether one reaches a device. `IN` and
//! `OUT` reach the same space, or with [`IoSpace::Separate`] call the
//! intrinsics [`IN`] and [`OUT`]. The cycles are ticked at the end of the
//! block. `HALT` calls [`HALT`].

mod generated;
pub mod rt;

pub use generated::Template;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, IoMap, Op, Width, classify_io};

use crate::{Variant, decode, regs};
use rt::St;

/// A template: the instruction word, the builder and the state.
pub(crate) type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), LiftError>;

/// The address of the entry blocks: this plus [`entry`]'s low bits.
pub const ENTRY: u64 = 0x1_0000_0000;

/// The exception code of the illegal instruction exception.
pub const ILLEGAL: u16 = 0xFF90;

/// The intrinsic `HALT` calls once its cycles are charged: `()`. The
/// per-CPU layer waits until an interrupt is accepted (or a reset); the
/// block goes on to the next instruction, whose address the interrupt
/// saves.
pub const HALT: &str = "v810_halt";

/// The intrinsic the fatal entry calls after it stores the code, the PSW
/// and the PC: `()`. The CPU runs nothing until reset.
pub const FATAL_STOP: &str = "v810_fatal";

/// The intrinsic every instruction calls before it runs, for its fetch:
/// `(pc, len, fill, chcw)`, the instruction's address and length (2 or 4),
/// the clocks a cache miss's subblock fill takes on the machine's bus and
/// CHCW as it stands. With the cache off (`chcw` bit 1 clear) it charges 2
/// for a 4-byte instruction; with it on the per-CPU layer looks each
/// halfword up in its model of the instruction cache and charges `fill`
/// for each subblock that misses.
pub const FETCH: &str = "v810_fetch";

/// The intrinsic a write to CHCW calls after storing it: `(value, halves)`.
/// The per-CPU layer clears, dumps or restores the instruction cache as the
/// value asks; a dump's or restore's word takes 2 clocks, 4 when the
/// machine's bus takes it in two halves (`halves` 1).
pub const CACHE: &str = "v810_cache";

/// The intrinsic `IN` calls with [`IoSpace::Separate`]: `(addr, size)` gives
/// the `size` bytes (1, 2 or 4) of the I/O space at `addr`.
pub const IN: &str = "v810_in";

/// The intrinsic `OUT` calls with [`IoSpace::Separate`]: `(addr, size,
/// value)` writes the low `size` bytes of `value` to the I/O space.
pub const OUT: &str = "v810_out";

/// Where `IN` and `OUT` go.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum IoSpace {
    /// The program space, as on a machine that wires no I/O space.
    #[default]
    Program,
    /// The I/O space, through [`IN`] and [`OUT`].
    Separate,
}

/// How the machine's bus takes a word: the extra clocks of the loads,
/// stores and I/O accesses of a word depend on it.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Bus {
    /// A 32-bit bus: a word in one access.
    #[default]
    Words,
    /// A 16-bit bus, as on the Virtual Boy: a word in two halfword accesses.
    Halves,
}

/// The kind of an entry block.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Entry {
    /// A maskable interrupt; the argument is its level, 0 to 15.
    Interrupt = 1,
    /// The NMI.
    Nmi = 2,
    /// A fatal exception; the argument is its exception code.
    Fatal = 3,
    /// The address trap, before the instruction at ADTRE.
    AddressTrap = 4,
}

/// The entry block of `kind` with argument `arg`.
#[must_use]
pub const fn entry(kind: Entry, arg: u16) -> u64 {
    ENTRY | ((kind as u64) << 16) | arg as u64
}

/// Where a block's sync point goes besides control transfers, `HALT`,
/// fatal exceptions and the instructions that write the PSW.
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
    /// Where `IN` and `OUT` go.
    pub io: IoSpace,
    /// How the machine's bus takes a word.
    pub bus: Bus,
}

impl Options {
    /// The default policy over `map` for `variant`.
    #[must_use]
    pub fn new(map: IoMap, variant: Variant) -> Options {
        Options {
            map,
            sync: SyncPolicy::default(),
            variant,
            io: IoSpace::default(),
            bus: Bus::default(),
        }
    }
}

/// Why an instruction was not lifted.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// An encoding the model leaves undefined.
    Undefined(Template),
    /// An instruction the templates do not lift.
    Unsupported(Template),
    /// The bytes end inside the instruction at this address.
    Truncated(u64),
    /// An address that names no block.
    Address(u64),
    /// A variant whose templates are not generated.
    Variant(Variant),
    /// A template did something the state cannot express.
    Template(&'static str),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Undefined(t) => write!(f, "undefined encoding ({t:?})"),
            LiftError::Unsupported(t) => write!(f, "{t:?} is not lifted"),
            LiftError::Truncated(a) => write!(f, "the bytes end inside the instruction at {a:#x}"),
            LiftError::Address(a) => write!(f, "{a:#x} names no block"),
            LiftError::Variant(v) => write!(f, "{v:?} has no generated templates"),
            LiftError::Template(e) => f.write_str(e),
        }
    }
}

impl core::error::Error for LiftError {}

/// One lifted block.
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// Its length in bytes: 2 or 4, 0 for an entry block.
    pub len: u32,
    /// Whether the block is the illegal instruction exception.
    pub illegal: bool,
}

/// Whether `variant` has a template for encoding `e`.
#[must_use]
pub fn has_template(variant: Variant, e: crate::Encoding) -> bool {
    generated::template(variant, e).is_some()
}

fn half(bytes: &[u8], at: usize) -> Option<u16> {
    Some(u16::from_le_bytes([*bytes.get(at)?, *bytes.get(at + 1)?]))
}

/// Runs `f` on `word` at `pc` (an instruction of `len` bytes) and finishes
/// the block.
fn run(f: GenFn, word: u32, pc: u32, len: u32, opts: &Options) -> Result<(Block, bool), LiftError> {
    let mut b = Builder::new(regs::regs(), Width::W32, u64::from(pc));
    let mut st = St::new(opts.io, opts.bus, pc, len);
    f(word, &mut b, &mut st)?;
    let stops = st.stops;
    let fin = st.finish(&mut b).map_err(LiftError::Template)?;
    let block = b.finish(
        len,
        Exit {
            next: fin.next,
            flow: fin.flow,
        },
    );
    Ok((block, stops))
}

/// The PSW fields whose writes may make an interrupt acceptable.
const PSW_MASK: [relift_ir::Reg; 4] = [regs::ID, regs::IL, regs::EP, regs::NP];

/// Classifies the accesses of `block` and places its sync point.
fn finish(block: Block, opts: &Options, control: bool) -> Block {
    let mut block = relift_ir::dce(&classify_io(&block, &opts.map));
    let mask = block
        .insts
        .iter()
        .any(|i| matches!(i.op, Op::Set(r, _) if PSW_MASK.contains(&r)));
    let stores = || {
        block
            .insts
            .iter()
            .any(|i| matches!(i.op, Op::IoStore { .. }))
    };
    let sync = control
        || mask
        || match opts.sync {
            SyncPolicy::Blocks => false,
            SyncPolicy::IoStores => stores(),
            SyncPolicy::Every => true,
        };
    if sync {
        block.insts.push(relift_ir::Inst {
            op: Op::Sync,
            width: None,
        });
    }
    block
}

/// Lifts the block at `pc`: a plain address is the instruction there
/// (`bytes` should hold 4 bytes; a 16-bit instruction needs 2); [`entry`]
/// names an entry block (any `bytes`).
///
/// # Errors
///
/// The bytes end inside the instruction, the address names no block, or
/// the variant has no templates.
pub fn lift_bytes(bytes: &[u8], pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    if pc & !0xFFFF_FFFF == ENTRY {
        let low = (pc & 0xFFFF_FFFF) as u32;
        let kind = low >> 16;
        if !(1..=4).contains(&kind) || (kind == 1 && low & 0xFFF0 != 0) {
            return Err(LiftError::Address(pc));
        }
        let f =
            generated::entry(opts.variant, kind as u8).ok_or(LiftError::Variant(opts.variant))?;
        let (mut block, _) = run(f, low, 0, 0, opts)?;
        block.pc = pc;
        block.len = 0;
        return Ok(Lifted {
            block: finish(block, opts, true),
            len: 0,
            illegal: false,
        });
    }
    if pc > 0xFFFF_FFFF || pc & 1 != 0 {
        return Err(LiftError::Address(pc));
    }
    let at = pc as u32;
    let h0 = half(bytes, 0).ok_or(LiftError::Truncated(pc))?;
    let h1 = half(bytes, 2);
    let word = (u32::from(h0) << 16) | u32::from(h1.unwrap_or(0));
    let Some((e, len)) = decode(word, opts.variant) else {
        let f = generated::entry(opts.variant, 0).ok_or(LiftError::Variant(opts.variant))?;
        let (block, _) = run(f, 0, at, 2, opts)?;
        return Ok(Lifted {
            block: finish(block, opts, true),
            len: 2,
            illegal: true,
        });
    };
    if len == 4 && h1.is_none() {
        return Err(LiftError::Truncated(pc));
    }
    let f = generated::template(opts.variant, e).ok_or(LiftError::Variant(opts.variant))?;
    let (block, stops) = run(f, word, at, len, opts)?;
    let after = u64::from(at.wrapping_add(len));
    let control = stops
        || !matches!(block.exit.flow, Flow::Jump)
        || !matches!(block.exit.next, relift_ir::Next::Const(n) if n == after);
    Ok(Lifted {
        block: finish(block, opts, control),
        len,
        illegal: false,
    })
}
