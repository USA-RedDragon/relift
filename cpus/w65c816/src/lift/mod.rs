//! Lifting 65C816 instructions to `relift-ir` from the templates generated
//! from the Sail model (`cpus/w65c816/sail/w65c816.sail`).
//!
//! One instruction is one block. A block address is the 24-bit address
//! K:PC with the mode field above it (bits 24 to 27, [`MODE_SHIFT`]): 8
//! plus E, M and X as [`Mode::bits`] names the template set; 0 takes the
//! set from [`Options::mode`]. Every exit carries the field, so discovery
//! follows each instruction in the mode it runs in: the instructions that
//! change E, M or X (REP, SEP, XCE, PLP, RTI, the RESET entry) end their
//! block, and their exit gives the new mode, at lift time when it is known
//! (REP, SEP) and computed from `fe`, `fm` and `fx` otherwise. An
//! interrupt entry (IRQ, NMI, ABORT, RESET) is the block at [`ENTRY`] plus
//! the mode field plus the [`Entry`]; it reads the address it returns to
//! from [`regs::PC`](crate::regs::PC), which the runtime stores first.
//!
//! Every memory cycle is an `IoLoad` or `IoStore` of kind `Any`, so the
//! guest's [`IoMap`] decides (at lift time for a constant address) whether
//! one reaches a device; the instruction's own bytes are lift-time
//! constants, and an internal cycle is only its clock (a `TickIf` when it
//! depends on run-time state). With [`Options::trace`] the block also
//! calls [`IDLE`] for each internal cycle and [`CYCLE`] before each memory
//! cycle, so a test sees every cycle the CPU puts on the bus.
//!
//! Control transfers end in a sync point, and so do the instructions that
//! write I, WAI and STP; other instructions follow the [`SyncPolicy`].

mod generated;
mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, IoMap, Next, Op, Width, classify_io};

use crate::decode::{DecodeError, Group, Mode, decode};
use crate::regs;
use rt::St;

/// A generated template: emits the instruction's operations.
type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), rt::LiftError>;

/// The position of the mode field in a block address.
pub const MODE_SHIFT: u32 = 24;

/// The mode field's bit that says the field names the set.
pub const MODE_SET: u64 = 8 << MODE_SHIFT;

/// The address of the interrupt entry blocks: [`ENTRY`] plus the mode
/// field plus the [`Entry`].
pub const ENTRY: u64 = 1 << 28;

/// The intrinsic WAI calls: `()`. The per-CPU layer waits for an
/// interrupt; the block goes on to the next instruction.
pub const WAI: &str = "w65c816_wai";

/// The intrinsic STP calls: `()`. The per-CPU layer stops the CPU until
/// RESET.
pub const STP: &str = "w65c816_stp";

/// The intrinsic of an internal cycle under [`Options::trace`]:
/// `(on, addr, kind)`, the cycle taken when `on` is 1, `addr` the 24-bit
/// address on the bus, `kind` 2 when the cycle is locked (a
/// read-modify-write) and 0 otherwise.
pub const IDLE: &str = "w65c816_idle";

/// The intrinsic before a memory cycle under [`Options::trace`]: `(kind)`,
/// 0 a data cycle, 1 a vector pull, 2 a locked cycle of a
/// read-modify-write, 3 its emulation-mode dummy write (which drives no
/// data address).
pub const CYCLE: &str = "w65c816_cycle";

/// An interrupt entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Entry {
    /// IRQ: pushes K (native mode), PC and P (B clear in emulation mode),
    /// sets I, clears D, jumps through 0xFFEE (native) or 0xFFFE.
    Irq = 0,
    /// NMI: the same through 0xFFEA or 0xFFFA.
    Nmi = 1,
    /// ABORT: the same through 0xFFE8 or 0xFFF8.
    Abort = 2,
    /// RESET: three stack reads in place of the pushes, emulation mode,
    /// D and DB cleared, jumps through 0xFFFC.
    Reset = 3,
}

impl Entry {
    /// The address of its block in `mode`.
    pub fn addr(self, mode: Mode) -> u64 {
        ENTRY | mode_field(mode) | self as u64
    }
}

/// The mode field of a block address that names `mode`.
pub fn mode_field(mode: Mode) -> u64 {
    MODE_SET | u64::from(mode.bits()) << MODE_SHIFT
}

/// The block address of the instruction at the 24-bit address `pc` in
/// `mode`.
pub fn block_addr(pc: u32, mode: Mode) -> u64 {
    mode_field(mode) | u64::from(pc & 0xFF_FFFF)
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
    /// The mode of a block address without a mode field.
    pub mode: Mode,
    /// Calls [`IDLE`] and [`CYCLE`] for every cycle.
    pub trace: bool,
}

impl Options {
    /// The default policy over `map`, from emulation mode (the mode after
    /// RESET).
    pub fn new(map: IoMap) -> Options {
        Options {
            map,
            sync: SyncPolicy::default(),
            mode: Mode::EMULATION,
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
    /// A block address that names no block.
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

/// Whether the opcode byte `code` of `group` has a generated template in
/// `mode`.
pub fn has_template(group: Group, mode: Mode, code: u8) -> bool {
    generated::template(group as u8, mode.index(), code).is_some()
}

/// One lifted block with what the template recorded.
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// The instruction length in bytes (0 for an entry).
    pub len: u16,
    /// The instruction bytes fetched: offset from the instruction's address
    /// and cycle.
    pub fetches: Vec<(u16, u32)>,
    /// The mode the block runs in.
    pub mode: Mode,
    /// The block writes E, M or X; its exit gives the new mode.
    pub mode_change: bool,
}

fn run(
    group: Group,
    mode: Mode,
    code: u8,
    bytes: [u8; 4],
    pc: u32,
    trace: bool,
) -> Result<(Lifted, bool), LiftError> {
    let template = generated::template(group as u8, mode.index(), code)
        .ok_or(LiftError::Unsupported("an opcode without a template"))?;
    let mut b = Builder::new(regs::regs(), Width::W32, block_addr(pc, mode));
    let mut st = St::new(bytes, pc, mode, trace);
    let Ok(()) = template(u32::from(code), &mut b, &mut st);
    let fetches = st.fetches.clone();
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
    Ok((
        Lifted {
            block,
            len,
            fetches,
            mode,
            mode_change: fin.mode_change,
        },
        fin.halts,
    ))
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

/// The mode a block address names, given the default.
fn mode_of(pc: u64, opts: &Options) -> Result<Mode, LiftError> {
    let field = (pc >> MODE_SHIFT) & 0xF;
    if field == 0 {
        return Ok(opts.mode);
    }
    if field & 8 == 0 {
        return Err(LiftError::Address(pc));
    }
    Mode::from_bits((field & 7) as u8).ok_or(LiftError::Address(pc))
}

/// Lifts the block at `pc` as the frontend does: a 24-bit address with a
/// mode field is the instruction there in that mode; [`ENTRY`] plus a
/// mode field plus an [`Entry`] is an interrupt entry. `bytes` start at
/// the instruction (any for an entry); four are enough for any
/// instruction.
///
/// # Errors
///
/// The bytes end inside an instruction, or the address names no block.
pub fn lift_bytes(bytes: &[u8], pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    let mode = mode_of(pc, opts)?;
    if pc & ENTRY != 0 {
        let code = u8::try_from(pc & 0xFF_FFFF)
            .ok()
            .filter(|c| *c < 4 && pc >> 29 == 0)
            .ok_or(LiftError::Address(pc))?;
        let (l, _) = run(Group::Accept, mode, code, [0; 4], 0, opts.trace)?;
        let mut l = finish(l, opts, true);
        l.block.pc = pc;
        return Ok(l);
    }
    if pc >> 28 != 0 {
        return Err(LiftError::Address(pc));
    }
    let real = (pc & 0xFF_FFFF) as u32;
    let (group, code) = decode(bytes)?;
    let mut window = [0u8; 4];
    for (w, b) in window.iter_mut().zip(bytes) {
        *w = *b;
    }
    let (l, halts) = run(group, mode, code, window, real, opts.trace)?;
    if usize::from(l.len) > bytes.len() {
        return Err(LiftError::Decode(DecodeError::Short));
    }
    let after = u64::from(real & 0xFF_0000 | u32::from((real as u16).wrapping_add(l.len)));
    let control = halts
        || !matches!(l.block.exit.flow, Flow::Jump)
        || !matches!(l.block.exit.next, Next::Const(n) if n == block_addr(after as u32, mode));
    let mut l = finish(l, opts, control);
    l.block.pc = pc;
    Ok(l)
}
