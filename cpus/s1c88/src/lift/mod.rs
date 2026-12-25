//! Lifting S1C88 instructions to `relift-ir` from the templates generated
//! from the Sail model (`cpus/s1c88/sail/s1c88.sail`).
//!
//! A block's address is the physical address of its instruction: a logical
//! address below 0x8000 is itself (bank 0), one above is CB times 0x8000
//! plus its low 15 bits ([`block_of`]); while CB is 0 the bank area is
//! marked with [`BANK0`], since its bytes are the common area's but its
//! logical addresses are not ([`physical`] drops the mark). A branch to the bank area goes to
//! the block of the bank CB holds once the branch has loaded it from NB,
//! a computed address. Two kinds of synthetic address:
//!
//! * A conditional call, and DIV, whose zero divide runs the exception, is
//!   two blocks: the part up to the decision, and a continuation for the
//!   taken case at the block's address plus [`HALF`], because the IR has no
//!   conditional store.
//! * An exception entry (vector word `2n` for entry `n`, 0 to 127) is the
//!   block at [`ENTRY`] plus `n`; it reads the logical address it returns
//!   to from [`regs::PC`](crate::regs::PC) and the interrupt level it sets
//!   from [`regs::LVL`](crate::regs::LVL), which the runtime stores first.
//!
//! The data accesses are byte `IoLoad` and `IoStore` operations of kind
//! `Any` on a 24-bit address, so the guest's [`IoMap`] decides whether one
//! reaches a device. The clock is charged in oscillator clocks (four to a
//! bus cycle) up to the start of each access's cycle before the access,
//! and the rest at the end.
//!
//! Control transfers end in a sync point, and so do `HALT`, `SLP` and the
//! instructions that write SC, which call [`LEVEL`] with the new interrupt
//! level just before it; other instructions follow the [`SyncPolicy`].

mod generated;
mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, IoMap, Op, Width, classify_io};

use crate::decode::{DecodeError, Group, decode};
use crate::regs;
use rt::{MAX_LEN, St};

/// A generated template.
pub(crate) type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), rt::LiftError>;

/// Added to the block address of a conditional call or of DIV to name the
/// block of its taken case. The low 24 bits are the instruction's block.
pub const HALF: u64 = 0x100_0000;

/// The address of the exception entry blocks: [`ENTRY`] plus the entry
/// number (the vector address divided by 2).
pub const ENTRY: u64 = 0x200_0000;

/// The number of exception entries.
pub const ENTRIES: u8 = 128;

/// The intrinsic `HALT` calls once its clocks are charged: `()`. The
/// per-CPU layer waits until an interrupt is taken; the block goes on to
/// the instruction after `HALT`.
pub const HALT: &str = "s1c88_halt";

/// The intrinsic `SLP` calls once its clocks are charged: `()`. The
/// per-CPU layer stops the oscillator until an interrupt from outside the
/// chip; the block goes on to the instruction after `SLP`.
pub const SLEEP: &str = "s1c88_sleep";

/// The intrinsic that tells the per-CPU layer the interrupt level (I1 I0)
/// an instruction gives SC: `(level)`. It comes just before the sync point
/// that ends such a block.
pub const LEVEL: &str = "s1c88_level";

/// Bit 23 of a block address: the bank area while CB is 0, which shows
/// the same bytes as the common area (A23 is 0 on every program fetch,
/// so the bit names no program memory of its own).
pub const BANK0: u64 = 0x80_0000;

/// The block address of logical address `pc` with `bank` in CB.
pub fn block_of(pc: u16, bank: u8) -> u64 {
    match (pc < 0x8000, bank) {
        (true, _) => u64::from(pc),
        (false, 0) => BANK0 | u64::from(pc & 0x7FFF),
        (false, b) => u64::from(b) << 15 | u64::from(pc & 0x7FFF),
    }
}

/// The logical address and the bank of block address `addr` (24 bits).
pub fn logical(addr: u64) -> (u16, u8) {
    let a = addr & 0xFF_FFFF;
    if a & BANK0 != 0 {
        (0x8000 | (a & 0x7FFF) as u16, 0)
    } else if a < 0x8000 {
        (a as u16, 0)
    } else {
        (0x8000 | (a & 0x7FFF) as u16, (a >> 15) as u8)
    }
}

/// The physical address of the instruction at block address `addr`.
pub fn physical(addr: u64) -> u32 {
    (addr & 0x7F_FFFF) as u32
}

/// Where a block's sync point goes, besides control transfers, `HALT`,
/// `SLP` and the instructions that write SC.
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
    /// An opcode the CPU does not define.
    Undefined(Group, u8),
    /// A combination the templates cannot express.
    Unsupported(&'static str),
    /// A synthetic address that names no block.
    Address(u64),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Decode(e) => e.fmt(f),
            LiftError::Undefined(g, c) => write!(f, "opcode {c:#04x} of {g:?} is not defined"),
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

/// One lifted block.
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// The instruction length in bytes (0 for an entry).
    pub len: u32,
    /// The instruction is two blocks: a conditional call, or DIV.
    pub split: bool,
}

fn run(
    group: Group,
    code: u8,
    bytes: [u8; MAX_LEN],
    at: u64,
    taken: bool,
) -> Result<Lifted, LiftError> {
    let template =
        generated::template(group as u8, code).ok_or(LiftError::Undefined(group, code))?;
    let (pc, bank) = logical(at);
    let refused = |_| LiftError::Undefined(group, code);
    let mut b = Builder::new(regs::regs(), Width::W32, at);
    let elapsed = if taken {
        let mut probe = Builder::new(regs::regs(), Width::W32, at);
        let mut st = St::new(bytes, pc, bank, false, 0);
        template(u32::from(code), &mut probe, &mut st).map_err(refused)?;
        st.finish(&mut probe)
            .map_err(LiftError::Unsupported)?
            .elapsed
    } else {
        0
    };
    let mut st = St::new(bytes, pc, bank, taken, elapsed);
    template(u32::from(code), &mut b, &mut st).map_err(refused)?;
    let fin = st.finish(&mut b).map_err(LiftError::Unsupported)?;
    let len = if taken || group == Group::Accept {
        0
    } else {
        u32::from(fin.len)
    };
    let mut block = b.finish(
        len,
        Exit {
            next: fin.next,
            flow: if group == Group::Accept {
                Flow::Jump
            } else {
                fin.flow
            },
        },
    );
    if taken {
        block.pc = HALF | at;
    }
    Ok(Lifted {
        block,
        len,
        split: fin.split,
    })
}

/// Places the sync point of `block` and classifies its accesses.
fn finish(mut l: Lifted, opts: &Options, half: bool, control: bool) -> Lifted {
    let mut block = relift_ir::dce(&classify_io(&l.block, &opts.map));
    let level = block
        .insts
        .iter()
        .any(|i| matches!(&i.op, Op::Intrinsic(c) if c.name == LEVEL));
    let stores = || {
        block
            .insts
            .iter()
            .any(|i| matches!(&i.op, Op::IoStore { .. }))
    };
    let sync = !half
        && (control
            || level
            || match opts.sync {
                SyncPolicy::Blocks => false,
                SyncPolicy::IoStores => stores(),
                SyncPolicy::Every => true,
            });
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
/// instruction at that physical address; the address plus [`HALF`] is the
/// taken continuation of a conditional call or of DIV; [`ENTRY`] plus `n`
/// is exception entry `n`. `bytes` start at the instruction (any for an
/// entry); four are enough for any instruction.
///
/// # Errors
///
/// The bytes are not an instruction, the opcode is undefined, or the
/// address names no block.
pub fn lift_bytes(bytes: &[u8], pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    if pc & !0xFF_FFFF == ENTRY {
        let code = u8::try_from(pc & 0xFF_FFFF)
            .ok()
            .filter(|c| *c < ENTRIES)
            .ok_or(LiftError::Address(pc))?;
        let l = run(Group::Accept, code, [0; MAX_LEN], 0, false)?;
        let mut l = finish(l, opts, false, true);
        l.block.pc = pc;
        return Ok(l);
    }
    let taken = match pc & !0xFF_FFFF {
        0 => false,
        HALF => true,
        _ => return Err(LiftError::Address(pc)),
    };
    let real = pc & 0xFF_FFFF;
    let (group, code) = decode(bytes)?;
    let mut window = [0u8; MAX_LEN];
    for (w, b) in window.iter_mut().zip(bytes) {
        *w = *b;
    }
    let plain = run(group, code, window, real, false)?;
    let is_half = plain.split;
    if taken && !is_half {
        return Err(LiftError::Address(pc));
    }
    let l = if taken {
        run(group, code, window, real, true)?
    } else {
        plain
    };
    let (lpc, bank) = logical(real);
    let after = block_of(lpc.wrapping_add(l.len as u16), bank);
    let control = l
        .block
        .insts
        .iter()
        .any(|i| matches!(&i.op, Op::Intrinsic(c) if c.name == HALT || c.name == SLEEP))
        || !matches!(l.block.exit.flow, relift_ir::Flow::Jump)
        || !matches!(l.block.exit.next, relift_ir::Next::Const(n) if n == after);
    Ok(finish(l, opts, is_half && !taken, control))
}
