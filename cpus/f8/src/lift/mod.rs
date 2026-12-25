//! Lifting F8 instructions to `relift-ir` from the templates generated
//! from the Sail model (`cpus/f8/sail/f8.sail`).
//!
//! One instruction is one block. The interrupt entry is the block at
//! [`ENTRY`] plus [`Entry`]; it reads the address it returns to from
//! [`regs::PC`](crate::regs::PC), which the runtime stores first. The
//! runtime takes an interrupt only when ICB is set, a request is pending
//! and the instruction just run is not [`privileged`].
//!
//! Every access outside the instruction's own bytes (memory through DC0,
//! the scratchpad, the I/O ports and the interrupt vector) is an `IoLoad`
//! or `IoStore` of kind `Any` at its address in [`regs`], so the guest's
//! [`IoMap`] decides (at lift time for a constant address) whether one
//! reaches a device. The clock is charged in clocks up to each access
//! before the access, and the rest at the end.
//!
//! Control transfers end in a sync point, and so do the instructions that
//! set ICB; other instructions follow the [`SyncPolicy`].

mod generated;
mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, IoMap, Next, Op, Width, classify_io};

use crate::decode::{DecodeError, Group, decode};
use crate::regs;
use rt::St;

/// A generated template: emits the instruction's operations.
type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), rt::LiftError>;

/// The address of the interrupt entry blocks: [`ENTRY`] plus the
/// [`Entry`].
pub const ENTRY: u64 = 0x1_0000;

/// An interrupt entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Entry {
    /// The vectored interrupt of a 3853 SMI or another interrupting
    /// device: PC1 takes the return address, ICB is cleared and execution
    /// goes to the vector read from [`regs::VECTOR`](crate::regs::VECTOR).
    Interrupt = 0,
}

/// Whether the opcode `code` is privileged: no interrupt is taken right
/// after it (PK, EI, POP, LR W,J, OUT, PI, JMP and OUTS 4 to 15).
pub fn privileged(code: u8) -> bool {
    matches!(
        code,
        0x0C | 0x1B | 0x1C | 0x1D | 0x27 | 0x28 | 0x29 | 0xB4..=0xBF
    )
}

impl Entry {
    /// The address of its block.
    pub fn addr(self) -> u64 {
        ENTRY + self as u64
    }
}

/// Where a block's sync point goes, besides control transfers and the
/// instructions that set ICB.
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
    /// A combination the templates cannot express, or an undefined opcode.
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
    /// The instruction length in bytes (0 for an entry).
    pub len: u16,
    /// The instruction bytes fetched: offset from the instruction's address
    /// and clock.
    pub fetches: Vec<(u16, u32)>,
}

fn run(group: Group, code: u8, bytes: [u8; 3], pc: u16) -> Result<Lifted, LiftError> {
    let template = generated::template(group as u8, code)
        .ok_or(LiftError::Unsupported("an opcode without a template"))?;
    let mut b = Builder::new(regs::regs(), Width::W32, u64::from(pc));
    let mut st = St::new(bytes, pc);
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
    Ok(Lifted {
        block,
        len,
        fetches,
    })
}

/// Places the sync point of `block` and classifies its accesses.
fn finish(mut l: Lifted, opts: &Options, control: bool) -> Lifted {
    let mut block = relift_ir::dce(&classify_io(&l.block, &opts.map));
    let enables = block
        .insts
        .iter()
        .any(|i| matches!(i.op, Op::Set(r, _) if r == regs::ICB));
    let stores = || {
        block
            .insts
            .iter()
            .any(|i| matches!(&i.op, Op::IoStore { .. } | Op::Store { .. }))
    };
    let sync = control
        || enables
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
    l.block = block;
    l
}

/// Lifts the block at `pc` as the frontend does: a plain address (16
/// bits) is the instruction there; [`ENTRY`] plus an [`Entry`] is the
/// interrupt entry. `bytes` start at the instruction (any for an entry);
/// three are enough for any instruction.
///
/// # Errors
///
/// The bytes end inside an instruction, the opcode is undefined, or the
/// address names no block.
pub fn lift_bytes(bytes: &[u8], pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    if pc & !0xFFFF == ENTRY {
        let code = u8::try_from(pc & 0xFFFF)
            .ok()
            .filter(|c| *c < 1)
            .ok_or(LiftError::Address(pc))?;
        let l = run(Group::Accept, code, [0; 3], 0)?;
        let mut l = finish(l, opts, true);
        l.block.pc = pc;
        return Ok(l);
    }
    if pc > 0xFFFF {
        return Err(LiftError::Address(pc));
    }
    let real = pc as u16;
    let (group, code) = decode(bytes)?;
    let mut window = [0u8; 3];
    for (w, b) in window.iter_mut().zip(bytes) {
        *w = *b;
    }
    let l = run(group, code, window, real)?;
    if usize::from(l.len) > bytes.len() {
        return Err(LiftError::Decode(DecodeError::Short));
    }
    let after = u64::from(rt::advance(real, l.len));
    let control = !matches!(l.block.exit.flow, Flow::Jump)
        || !matches!(l.block.exit.next, Next::Const(n) if n == after);
    Ok(finish(l, opts, control))
}
