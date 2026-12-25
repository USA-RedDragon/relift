//! Lifting SuperH instructions to `relift-ir` from the templates generated
//! from the Sail models (`cpus/sh/sail`), and the template state `St` they
//! run against.
//!
//! A block is one instruction at its address; a delayed branch and its
//! delay slot are one block of 4 bytes, the slot's template run inline at
//! the point the model says (after the branch has taken its target and
//! written PR). A slot that holds an illegal word or an instruction that
//! may not be in a slot (one that branches) makes the block the slot
//! illegal instruction exception (vector [`SLOT_ILLEGAL`]), which stacks
//! the address of the branch; an illegal word elsewhere is the general
//! illegal instruction exception (vector [`ILLEGAL`]), which stacks its
//! own address.
//!
//! The entry blocks run exception processing for the runtime: at
//! [`entry`]`(kind, vector)` they stack SR and then the return address
//! (which the runtime stores in [`regs::RET`](crate::regs::RET) first) on
//! R15 and jump through the longword at VBR plus four times the vector; an
//! interrupt's ([`Entry::Interrupt`]) also sets the mask to
//! [`regs::LEVEL`](crate::regs::LEVEL) after SR is stacked.
//!
//! Every data access is an `IoLoad` or `IoStore` of kind `Any` in the
//! variant's byte order ([`Variant::endian`], or [`Options::endian`]), so
//! the guest's [`IoMap`] decides whether one reaches a device; the words
//! of the instructions are read in the same order. The issue cycles of the
//! manual are ticked at the end of the block (a taken conditional branch
//! ticks its taken count). `SLEEP` calls the intrinsic [`SLEEP`].

mod generated;
pub mod rt;

pub use generated::Template;

use core::fmt;

use relift_ir::{Block, Builder, Endian, Exit, Flow, IoMap, Op, Width, classify_io};

use crate::{Variant, decode, regs};
use rt::St;

/// A template: the instruction word, the builder and the state.
pub(crate) type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), LiftError>;

/// The address of the entry blocks: this plus [`entry`]'s low bits.
pub const ENTRY: u64 = 0x1_0000_0000;

/// The vector of the general illegal instruction exception.
pub const ILLEGAL: u8 = 4;

/// The vector of the slot illegal instruction exception.
pub const SLOT_ILLEGAL: u8 = 6;

/// The intrinsic `SLEEP` calls once its cycles are charged: `()`. The
/// per-CPU layer waits until an interrupt above the mask is pending (or a
/// reset); the block goes on to the next instruction and its sync point
/// takes the interrupt, which returns after the `SLEEP`.
pub const SLEEP: &str = "sh_sleep";

/// The intrinsic SH-4 `PREF @Rn` calls: `(address, in_store_queue_area)`,
/// the second 1 when the address is in 0xE0000000 to 0xE3FFFFFF, where it
/// flushes a store queue.
pub const PREF: &str = "sh4_pref";

/// The intrinsic of the SH-4 cache operations: `(op, address)`, `op` 0
/// `OCBI`, 1 `OCBP`, 2 `OCBWB`, 3 `MOVCA.L` (after its store).
pub const CACHE: &str = "sh4_cache";

/// The intrinsic SH-4 `LDTLB` calls: `()`, PTEH, PTEL and PTEA to the TLB
/// entry MMUCR.URC names.
pub const LDTLB: &str = "sh4_ldtlb";

/// The guard code of an FPU instruction while SR.FD is set: the runtime
/// takes the FPU disabled exception (EXPEVT 0x800) at the block's address
/// through the entry block of kind [`Entry::Exception`], vector 0x40.
pub const FPU_DISABLED: u32 = 0x800;

/// The guard code of an FPU instruction in a delay slot while SR.FD is set:
/// the slot FPU disabled exception (EXPEVT 0x820, vector 0x41) at the
/// branch's address.
pub const SLOT_FPU_DISABLED: u32 = 0x820;

/// The guard code of an FPU instruction run with FPSCR mode bits
/// ([`FPSCR_MODE_BITS`]) other than those its block was lifted for
/// ([`Options::fpscr`]): the runtime goes on in the block lifted for the
/// mode in force.
pub const FPSCR_MODE: u32 = 0x1_0000;

/// The FPSCR bits that change what an FPU instruction does: SZ (20), PR
/// (19), DN (18) and RM (1 to 0).
pub const FPSCR_MODE_BITS: u32 = 0x001C_0003;

/// FPSCR after a reset: DN set, RM = 01 (round to zero).
pub const FPSCR_RESET: u32 = 0x0004_0001;

/// The kind of an entry block.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Entry {
    /// An exception the runtime raises (an address error, a reset of the
    /// handler state): SR and the return address go on the stack, the mask
    /// stays.
    Exception = 0,
    /// An interrupt (NMI with level 15 too): as an exception, and the mask
    /// becomes the interrupt's level.
    Interrupt = 1,
}

/// The entry block of `kind` with vector `vector`.
#[must_use]
pub const fn entry(kind: Entry, vector: u8) -> u64 {
    ENTRY | ((kind as u64) << 8) | vector as u64
}

/// Where a block's sync point goes besides control transfers, `SLEEP` and
/// the instructions that write the interrupt mask.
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
    /// The byte order of data and instruction words, when not the
    /// variant's own ([`Variant::endian`]).
    pub endian: Option<Endian>,
    /// The FPSCR the block runs with (SH-4): its mode bits
    /// ([`FPSCR_MODE_BITS`]) are lift-time values, which a guard checks.
    pub fpscr: u32,
}

impl Options {
    /// The default policy over `map` for `variant`.
    #[must_use]
    pub fn new(map: IoMap, variant: Variant) -> Options {
        Options {
            map,
            sync: SyncPolicy::default(),
            variant,
            endian: None,
            fpscr: FPSCR_RESET,
        }
    }

    /// The byte order in use.
    #[must_use]
    pub fn byte_order(&self) -> Endian {
        self.endian.unwrap_or(self.variant.endian())
    }
}

/// Why an instruction was not lifted.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// An encoding the model leaves undefined.
    Undefined(Template),
    /// An instruction the templates do not lift.
    Unsupported(Template),
    /// The delay slot of the branch at this address may not hold its
    /// instruction (internal: the lifter lifts the exception instead).
    SlotIllegal(u64),
    /// The bytes end inside the block that starts at this address.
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
            LiftError::SlotIllegal(a) => write!(f, "illegal delay slot of {a:#x}"),
            LiftError::Truncated(a) => write!(f, "the bytes end inside the block at {a:#x}"),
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
    /// Its length in bytes: 2, 4 for a delayed branch and its slot, 0 for
    /// an entry block.
    pub len: u32,
    /// The vector of the exception the block takes, if it is one.
    pub vector: Option<u8>,
}

/// Whether `variant` has a template for encoding `e`.
#[must_use]
pub fn has_template(variant: Variant, e: crate::Encoding) -> bool {
    generated::template(variant, e).is_some()
}

fn word(bytes: &[u8], at: usize, endian: Endian) -> Option<u16> {
    let b = [*bytes.get(at)?, *bytes.get(at + 1)?];
    Some(match endian {
        Endian::Big => u16::from_be_bytes(b),
        Endian::Little => u16::from_le_bytes(b),
    })
}

/// Runs `f` on `word` at `pc` and finishes the block.
fn run(
    f: GenFn,
    word: u32,
    words: [u16; 2],
    pc: u32,
    ret: Option<u32>,
    opts: &Options,
) -> Result<(Block, bool), LiftError> {
    let start = |slot_fpu: bool| {
        let mut b = Builder::new(regs::file(opts.variant), Width::W32, u64::from(pc));
        let mut st = St::new(opts.variant, opts.byte_order(), words, pc);
        st.set_fp_mode(opts.fpscr);
        if let Some(r) = ret {
            st.set_ret(r);
        }
        if slot_fpu {
            st.slot_fpu_check(&mut b);
        }
        (b, st)
    };
    let (mut b, mut st) = start(false);
    f(word, &mut b, &mut st)?;
    if st.slot_fpu {
        (b, st) = start(true);
        f(word, &mut b, &mut st)?;
    }
    let slept = st.slept;
    let fin = st.finish(&mut b).map_err(LiftError::Template)?;
    let block = b.finish(
        fin.len,
        Exit {
            next: fin.next,
            flow: fin.flow,
        },
    );
    Ok((block, slept))
}

/// The block of the exception with `vector` taken by the instruction at
/// `pc`, which it stacks.
fn exception(pc: u32, vector: u8, opts: &Options) -> Result<Lifted, LiftError> {
    let f = generated::entry(opts.variant, 2).ok_or(LiftError::Variant(opts.variant))?;
    let (mut block, _) = run(f, 0x200 | u32::from(vector), [0, 0], pc, Some(pc), opts)?;
    block.len = 2;
    Ok(Lifted {
        block: finish(block, opts, true),
        len: 2,
        vector: Some(vector),
    })
}

/// Classifies the accesses of `block` and places its sync point.
fn finish(block: Block, opts: &Options, control: bool) -> Block {
    let mut block = relift_ir::dce(&classify_io(&block, &opts.map));
    let mask = block
        .insts
        .iter()
        .any(|i| matches!(i.op, Op::Set(r, _) if r == regs::IMASK));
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

/// Lifts the block at `pc`: a plain address is the instruction there (with
/// its delay slot, so `bytes` should hold 4 bytes); [`entry`] names an entry
/// block (any `bytes`).
///
/// # Errors
///
/// The bytes end inside the block, the address names no block, or the
/// variant has no templates.
pub fn lift_bytes(bytes: &[u8], pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    let endian = opts.byte_order();
    if pc & !0xFFFF_FFFF == ENTRY {
        let low = (pc & 0xFFFF_FFFF) as u32;
        let kind = low >> 8;
        if kind > 1 {
            return Err(LiftError::Address(pc));
        }
        let f =
            generated::entry(opts.variant, kind as u8).ok_or(LiftError::Variant(opts.variant))?;
        let (mut block, _) = run(f, low, [0, 0], 0, None, opts)?;
        block.pc = pc;
        block.len = 0;
        return Ok(Lifted {
            block: finish(block, opts, true),
            len: 0,
            vector: Some(low as u8),
        });
    }
    if pc > 0xFFFF_FFFF || pc & 1 != 0 {
        return Err(LiftError::Address(pc));
    }
    let at = pc as u32;
    let w0 = word(bytes, 0, endian).ok_or(LiftError::Truncated(pc))?;
    let Some(e) = decode(w0, opts.variant) else {
        return exception(at, ILLEGAL, opts);
    };
    let f = generated::template(opts.variant, e).ok_or(LiftError::Variant(opts.variant))?;
    let w1 = word(bytes, 2, endian);
    match run(f, u32::from(w0), [w0, w1.unwrap_or(0)], at, None, opts) {
        Ok((block, slept)) => {
            if block.len == 4 && w1.is_none() {
                return Err(LiftError::Truncated(pc));
            }
            let len = block.len;
            let after = u64::from(at.wrapping_add(len));
            let control = slept
                || !matches!(block.exit.flow, Flow::Jump)
                || !matches!(block.exit.next, relift_ir::Next::Const(n) if n == after);
            Ok(Lifted {
                block: finish(block, opts, control),
                len,
                vector: None,
            })
        }
        Err(LiftError::SlotIllegal(_)) if w1.is_none() => Err(LiftError::Truncated(pc)),
        Err(LiftError::SlotIllegal(_)) => exception(at, SLOT_ILLEGAL, opts),
        Err(e) => Err(e),
    }
}
