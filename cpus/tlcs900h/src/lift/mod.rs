//! Lifting TLCS-900/H instructions to `relift-ir` from the templates
//! generated from the Sail model (`cpus/tlcs900h/sail/tlcs900h.sail`).
//!
//! One instruction is one block, with two kinds of synthetic address:
//!
//! * A conditional `CALL` or `RET` is two blocks: the part up to the
//!   decision, and a continuation for the taken case at the instruction's
//!   address plus [`HALF`], because the IR has no conditional store or pop.
//! * An interrupt entry (vector `4n` for entry `n`, 0 to 63) is the block
//!   at [`ENTRY`] plus `n`; it reads the address it returns to from
//!   [`regs::PC`](crate::regs::PC), which the runtime stores first, and the
//!   runtime sets IFF to the level it accepts before it runs the entry.
//!
//! The data accesses are `IoLoad` and `IoStore` operations of kind `Any`
//! with the width of the operand (1, 2 or 4 bytes, little-endian) on a
//! 24-bit address, so the guest's [`IoMap`] decides whether one reaches a
//! device. The clock is charged in the clocks ares counts before each
//! access, and the rest at the end. Micro-DMA is the runtime's: its
//! registers are guest state the runtime reads.
//!
//! Control transfers end in a sync point, and so do `HALT` and the
//! instructions that set IFF, which call [`IFF`] with the new level just
//! before it; other instructions follow the [`SyncPolicy`]. A repeat ends
//! in one like any control transfer, both on its branch back to itself and
//! when it ends: the CPU samples interrupt requests after every item a
//! repeat loads (TLCS-900 user's manual, LDIR and LDDR). An interrupt taken
//! at the branch back returns to the repeat, which the per-CPU layer starts
//! over by clearing REP.
//!
//! With [`Options::prefetch`] the clock goes through the per-CPU layer's
//! model of the prefetch queue and the bus ([`SPEND`], [`FETCH`],
//! [`FLUSH`], [`ACCESS`], [`INVALIDATE`]) instead of ticks.

mod generated;
mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, IoMap, Op, Width, classify_io};

use crate::decode::{DecodeError, Group, decode};
use crate::regs;
use rt::{MAX_LEN, St};

/// A generated template.
pub(crate) type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), rt::LiftError>;

/// Added to the address of a conditional `CALL` or `RET` to name the block
/// of its taken case. The low 24 bits are the address of the instruction.
pub const HALF: u64 = 0x100_0000;

/// The address of the interrupt entry blocks: [`ENTRY`] plus the entry
/// number (the vector divided by 4).
pub const ENTRY: u64 = 0x200_0000;

/// The number of interrupt entries.
pub const ENTRIES: u8 = 64;

/// The intrinsic `HALT` calls once its clocks are charged: `()`. The
/// per-CPU layer waits until an interrupt is taken; the block goes on to
/// the instruction after `HALT`.
pub const HALT: &str = "tlcs900h_halt";

/// The intrinsic that tells the per-CPU layer the interrupt level an
/// instruction gives IFF (`EI`, `POP SR`, `RETI`, the entries): `(iff)`.
/// It comes just before the sync point that ends such a block.
pub const IFF: &str = "tlcs900h_iff";

/// The clocks the model counts: `(cond, n, at)`, `n` clocks when `cond` is
/// 1, which the prefetch queue may spend reading at `at` (the address of
/// the next instruction byte) plus its length.
pub const SPEND: &str = "tlcs900h_spend";

/// The instruction takes its byte at `at` from the prefetch queue, reading
/// it when the queue is empty: `(skip, at)`, nothing when `skip` is 1 (a
/// repeat's next round).
pub const FETCH: &str = "tlcs900h_fetch";

/// Before a data access that is not the stack's: the counted clocks are
/// spent. `()`.
pub const FLUSH: &str = "tlcs900h_flush";

/// The bus cycles of a data access: `(addr, size, phase)`, phase 0 the
/// first, before the access, and 1 the rest, after it.
pub const ACCESS: &str = "tlcs900h_access";

/// A control transfer when `cond` is 1: the counted clocks are spent and
/// the queue is emptied. `(cond)`.
pub const INVALIDATE: &str = "tlcs900h_invalidate";

/// Where a block's sync point goes, besides control transfers, `HALT` and
/// the instructions that set IFF.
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
    /// The clock goes through the prefetch queue and bus model of the
    /// per-CPU layer; otherwise each count is a tick where the model has it.
    pub prefetch: bool,
}

impl Options {
    /// The default policy over `map`.
    pub fn new(map: IoMap) -> Options {
        Options {
            map,
            sync: SyncPolicy::default(),
            prefetch: false,
        }
    }
}

/// Why an instruction was not lifted.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// The bytes end inside an instruction, or its prefix or addressing
    /// mode is undefined.
    Decode(DecodeError),
    /// An opcode the CPU does not define (on this page, with this operand
    /// size or addressing mode).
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
}

/// Runs the addressing mode's template for a memory page, then the
/// template of `code` in `group`.
fn exec(
    group: Group,
    code: u8,
    bytes: &[u8; MAX_LEN],
    b: &mut Builder,
    st: &mut St,
) -> Result<(), LiftError> {
    let refused = |_| LiftError::Undefined(group, code);
    if group.memory() {
        let mode = generated::template(Group::Mode as u8, bytes[0])
            .ok_or(LiftError::Decode(DecodeError::Invalid))?;
        st.begin_mode();
        mode(u32::from(bytes[0]), b, st).map_err(|_| LiftError::Decode(DecodeError::Invalid))?;
        st.end_mode(b);
    }
    let template =
        generated::template(group as u8, code).ok_or(LiftError::Undefined(group, code))?;
    template(u32::from(code), b, st).map_err(refused)
}

/// Runs the template of `code` in `group` for the instruction `bytes` at
/// `pc`; `taken` lifts the taken continuation of a conditional `CALL` or
/// `RET`, and `split` says the instruction is such a pair of blocks.
fn state(
    bytes: [u8; MAX_LEN],
    pc: u32,
    taken: bool,
    elapsed: u32,
    group: Group,
    prefetch: bool,
) -> St {
    let mut st = St::new(bytes, pc, taken, elapsed);
    if prefetch {
        st.queue();
    }
    if group == Group::Accept {
        st.entry();
    }
    st
}

fn run(
    group: Group,
    code: u8,
    bytes: [u8; MAX_LEN],
    pc: u32,
    taken: bool,
    split: bool,
    prefetch: bool,
) -> Result<Lifted, LiftError> {
    let mut b = Builder::new(regs::regs(), Width::W32, u64::from(pc));
    let elapsed = if taken {
        let mut probe = Builder::new(regs::regs(), Width::W32, u64::from(pc));
        let mut st = state(bytes, pc, false, 0, group, prefetch);
        exec(group, code, &bytes, &mut probe, &mut st)?;
        st.finish(&mut probe)
            .map_err(LiftError::Unsupported)?
            .elapsed
    } else {
        0
    };
    let mut st = state(bytes, pc, taken, elapsed, group, prefetch);
    if split {
        st.defer_mode();
    }
    exec(group, code, &bytes, &mut b, &mut st)?;
    let fin = st.finish(&mut b).map_err(LiftError::Unsupported)?;
    let len = if taken || group == Group::Accept {
        0
    } else {
        fin.len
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
        block.pc = HALF | u64::from(pc);
    }
    Ok(Lifted { block, len })
}

/// Places the sync point of `block` and classifies its accesses.
fn finish(mut l: Lifted, opts: &Options, half: bool, control: bool) -> Lifted {
    let mut block = relift_ir::dce(&classify_io(&l.block, &opts.map));
    let iff = block.insts.iter().rev().find_map(|i| match i.op {
        Op::Set(r, v) if r == regs::IFF => Some(v),
        _ => None,
    });
    let stores = || {
        block
            .insts
            .iter()
            .any(|i| matches!(&i.op, Op::IoStore { .. }))
    };
    let sync = !half
        && (control
            || iff.is_some()
            || match opts.sync {
                SyncPolicy::Blocks => false,
                SyncPolicy::IoStores => stores(),
                SyncPolicy::Every => true,
            });
    if let Some(v) = iff {
        block.insts.push(relift_ir::Inst {
            op: Op::intrinsic(IFF, vec![v]),
            width: None,
        });
    }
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
/// instruction there; the instruction's address plus [`HALF`] is the taken
/// continuation of a conditional `CALL` or `RET`; [`ENTRY`] plus `n` is
/// interrupt entry `n`. `bytes` start at the instruction (any for an
/// entry); twelve are enough for any instruction.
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
        let l = run(
            Group::Accept,
            code,
            [0; MAX_LEN],
            0,
            false,
            false,
            opts.prefetch,
        )?;
        let mut l = finish(l, opts, false, true);
        l.block.pc = pc;
        return Ok(l);
    }
    let taken = match pc & !0xFF_FFFF {
        0 => false,
        HALF => true,
        _ => return Err(LiftError::Address(pc)),
    };
    let real = (pc & 0xFF_FFFF) as u32;
    let (group, code, _) = decode(bytes)?;
    let mut window = [0u8; MAX_LEN];
    for (w, b) in window.iter_mut().zip(bytes) {
        *w = *b;
    }
    let plain = run(group, code, window, real, false, false, opts.prefetch)?;
    let is_half = matches!(plain.block.exit.next, relift_ir::Next::Select { taken, .. } if taken == HALF | u64::from(real));
    if taken && !is_half {
        return Err(LiftError::Address(pc));
    }
    let l = if is_half {
        run(group, code, window, real, taken, true, opts.prefetch)?
    } else {
        plain
    };
    let after = u64::from(real.wrapping_add(l.len) & 0xFF_FFFF);
    let control = l
        .block
        .insts
        .iter()
        .any(|i| matches!(&i.op, Op::Intrinsic(c) if c.name == HALT))
        || !matches!(l.block.exit.flow, relift_ir::Flow::Jump)
        || !matches!(l.block.exit.next, relift_ir::Next::Const(n) if n == after);
    Ok(finish(l, opts, is_half && !taken, control))
}
