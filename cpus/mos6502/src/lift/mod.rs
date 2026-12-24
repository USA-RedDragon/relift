//! Lifting 6502 instructions to `relift-ir` from the templates generated
//! from the Sail model (`cpus/mos6502/sail/mos6502.sail`).
//!
//! One instruction is one block, with two kinds of synthetic address:
//!
//! * An instruction whose bus cycles depend on a run-time condition (a
//!   taken branch, an indexed read that crosses a page) is two blocks: the
//!   path not taken, and the taken path at the instruction's address plus
//!   [`HALF`], because the IR has no conditional load. The first exits to
//!   the second when the condition holds.
//! * An interrupt entry (IRQ, NMI, RESET) is the block at [`ENTRY`] plus
//!   [`Entry`]; it reads the address it returns to from
//!   [`regs::PC`](crate::regs::PC), which the runtime stores first.
//!
//! Every bus cycle, the dummy reads and the first write of a
//! read-modify-write included, is an `IoLoad` or `IoStore` of kind `Any`,
//! so the guest's [`IoMap`] decides (at lift time for a constant address)
//! whether one reaches a device; the instruction's own bytes are lift-time
//! constants. The clock is charged in cycles up to each access before the
//! access, and the rest at the end.
//!
//! Control transfers end in a sync point, and so do the instructions that
//! write I; other instructions follow the [`SyncPolicy`].

mod generated;
mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, IoMap, Next, Op, Width, classify_io};

use crate::decode::{DecodeError, Group, decode};
use crate::regs;
use rt::St;

/// A generated template: emits the instruction's operations.
type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), rt::LiftError>;

/// Added to the address of an instruction that decides to name the block of
/// its taken path. The low 16 bits are the address of the instruction.
pub const HALF: u64 = 0x1_0000;

/// The address of the interrupt entry blocks: [`ENTRY`] plus the
/// [`Entry`].
pub const ENTRY: u64 = 0x2_0000;

/// The intrinsic `JAM` calls: `()`. The per-CPU layer stops the CPU; the
/// block jumps to itself.
pub const JAM: &str = "mos6502_jam";

/// An interrupt entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Entry {
    /// IRQ: pushes PC and P with B clear, sets I, jumps through 0xFFFE.
    Irq = 0,
    /// NMI: the same through 0xFFFA.
    Nmi = 1,
    /// RESET: three stack reads in place of the pushes, sets I, jumps
    /// through 0xFFFC.
    Reset = 2,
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
    /// The instruction length in bytes (0 for an entry and a taken path).
    pub len: u16,
    /// The instruction bytes fetched: offset from the instruction's address
    /// and cycle.
    pub fetches: Vec<(u16, u32)>,
    /// The block exits to the taken path at the address plus [`HALF`].
    pub decides: bool,
}

fn run(group: Group, code: u8, bytes: [u8; 3], pc: u16, taken: bool) -> Result<Lifted, LiftError> {
    let template = generated::template(group as u8, code)
        .ok_or(LiftError::Unsupported("an opcode without a template"))?;
    let elapsed = if taken {
        let mut probe = Builder::new(regs::regs(), Width::W16, u64::from(pc));
        let mut st = St::new(bytes, pc, false, 0);
        let Ok(()) = template(u32::from(code), &mut probe, &mut st);
        st.finish(&mut probe)
            .map_err(LiftError::Unsupported)?
            .elapsed
    } else {
        0
    };
    let mut b = Builder::new(regs::regs(), Width::W16, u64::from(pc));
    let mut st = St::new(bytes, pc, taken, elapsed);
    let Ok(()) = template(u32::from(code), &mut b, &mut st);
    let fetches = st.fetches.clone();
    let fin = st.finish(&mut b).map_err(LiftError::Unsupported)?;
    let len = if taken || group == Group::Accept {
        0
    } else {
        fin.len
    };
    let mut block = b.finish(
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
    if taken {
        block.pc = HALF | u64::from(pc);
    }
    Ok(Lifted {
        block,
        len,
        fetches,
        decides: fin.decided && !taken,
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
    let sync = !l.decides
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
/// instruction there; the instruction's address plus [`HALF`] is its taken
/// path; [`ENTRY`] plus an [`Entry`] is an interrupt entry. `bytes` start at
/// the instruction (any for an entry); three are enough for any
/// instruction.
///
/// # Errors
///
/// The bytes end inside an instruction, or the address names no block.
pub fn lift_bytes(bytes: &[u8], pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    if pc & !0xFFFF == ENTRY {
        let code = u8::try_from(pc & 0xFFFF)
            .ok()
            .filter(|c| *c < 3)
            .ok_or(LiftError::Address(pc))?;
        let l = run(Group::Accept, code, [0; 3], 0, false)?;
        let mut l = finish(l, opts, true);
        l.block.pc = pc;
        return Ok(l);
    }
    let taken = match pc & !0xFFFF {
        0 => false,
        HALF => true,
        _ => return Err(LiftError::Address(pc)),
    };
    let real = (pc & 0xFFFF) as u16;
    let (group, code) = decode(bytes)?;
    let mut window = [0u8; 3];
    for (w, b) in window.iter_mut().zip(bytes) {
        *w = *b;
    }
    let plain = run(group, code, window, real, false)?;
    if usize::from(plain.len) > bytes.len() {
        return Err(LiftError::Decode(DecodeError::Short));
    }
    if taken && !plain.decides {
        return Err(LiftError::Address(pc));
    }
    let len = plain.len;
    let l = if taken {
        run(group, code, window, real, true)?
    } else {
        plain
    };
    let after = u64::from(real.wrapping_add(len));
    let control = l
        .block
        .insts
        .iter()
        .any(|i| matches!(&i.op, Op::Intrinsic(c) if c.name == JAM))
        || !matches!(l.block.exit.flow, Flow::Jump)
        || !matches!(l.block.exit.next, Next::Const(n) if n == after);
    Ok(finish(l, opts, control))
}
