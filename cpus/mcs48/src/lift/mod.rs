//! Lifting 8048 instructions to `relift-ir` from the templates generated
//! from the Sail model (`cpus/mcs48/sail/mcs48.sail`).
//!
//! One instruction is one block. An interrupt entry (external, timer) is
//! the block at [`ENTRY`] plus [`Entry`]; it reads the address it returns
//! to from [`regs::PC`](crate::regs::PC), which the runtime stores first.
//!
//! Every access outside the instruction's own bytes (internal RAM,
//! external data memory, program memory reads, the BUS, the ports, PROG
//! and the test pins) is an `IoLoad` or `IoStore` of kind `Any` at its
//! address in [`regs`], so the guest's [`IoMap`] decides (at lift time
//! for a constant address) whether one reaches a device. The clock is
//! charged in machine cycles up to each access before the access, and the
//! rest at the end.
//!
//! Control transfers end in a sync point, and so do the instructions that
//! enable an interrupt; other instructions follow the [`SyncPolicy`].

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
    /// External INT: pushes PC and PSW's high nibble, calls 0x003.
    External = 0,
    /// Timer overflow: the same to 0x007, clearing the pending overflow.
    Timer = 1,
}

impl Entry {
    /// The address of its block.
    pub fn addr(self) -> u64 {
        ENTRY + self as u64
    }
}

/// Where a block's sync point goes, besides control transfers and the
/// instructions that enable an interrupt.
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

/// The internal RAM size of a family member.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Ram {
    /// 64 bytes: 8048, 8035, 8748.
    #[default]
    B64,
    /// 128 bytes: 8049, 8039, 8749.
    B128,
    /// 256 bytes: 8050, 8040.
    B256,
}

impl Ram {
    /// The size less one, the mask of a RAM address.
    pub fn mask(self) -> u8 {
        match self {
            Ram::B64 => 0x3F,
            Ram::B128 => 0x7F,
            Ram::B256 => 0xFF,
        }
    }
}

/// What lifting needs to know besides the instruction.
#[derive(Clone, Debug)]
pub struct Options {
    /// Which addresses are memory and which reach a device.
    pub map: IoMap,
    /// Where sync points go.
    pub sync: SyncPolicy,
    /// The internal RAM size.
    pub ram: Ram,
}

impl Options {
    /// The default policy over `map` for an 8048.
    pub fn new(map: IoMap) -> Options {
        Options {
            map,
            sync: SyncPolicy::default(),
            ram: Ram::default(),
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
    /// and machine cycle.
    pub fetches: Vec<(u16, u32)>,
}

fn run(group: Group, code: u8, bytes: [u8; 2], pc: u16, ram: Ram) -> Result<Lifted, LiftError> {
    let template = generated::template(group as u8, code)
        .ok_or(LiftError::Unsupported("an opcode without a template"))?;
    let mut b = Builder::new(regs::regs(), Width::W16, u64::from(pc));
    let mut st = St::new(bytes, pc, ram.mask());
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
        .any(|i| matches!(i.op, Op::Set(r, _) if r == regs::XIE || r == regs::TIE));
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

/// Lifts the block at `pc` as the frontend does: a plain address (12
/// bits) is the instruction there; [`ENTRY`] plus an [`Entry`] is an
/// interrupt entry. `bytes` start at the instruction (any for an entry);
/// two are enough for any instruction.
///
/// # Errors
///
/// The bytes end inside an instruction, the opcode is undefined, or the
/// address names no block.
pub fn lift_bytes(bytes: &[u8], pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    if pc & !0xFFFF == ENTRY {
        let code = u8::try_from(pc & 0xFFFF)
            .ok()
            .filter(|c| *c < 2)
            .ok_or(LiftError::Address(pc))?;
        let l = run(Group::Accept, code, [0; 2], 0, opts.ram)?;
        let mut l = finish(l, opts, true);
        l.block.pc = pc;
        return Ok(l);
    }
    if pc > 0xFFF {
        return Err(LiftError::Address(pc));
    }
    let real = pc as u16;
    let (group, code) = decode(bytes)?;
    let mut window = [0u8; 2];
    for (w, b) in window.iter_mut().zip(bytes) {
        *w = *b;
    }
    let l = run(group, code, window, real, opts.ram)?;
    if usize::from(l.len) > bytes.len() {
        return Err(LiftError::Decode(DecodeError::Short));
    }
    let after = u64::from(rt::advance(real, l.len));
    let control = !matches!(l.block.exit.flow, Flow::Jump)
        || !matches!(l.block.exit.next, Next::Const(n) if n == after);
    Ok(finish(l, opts, control))
}
