//! A CPU the discovery walks, with its lifter, its memory map and the
//! entry state of a frame.

use std::cell::RefCell;
use std::collections::HashMap;
use std::rc::Rc;

use relift_ir::{Block, Flow, Next};

use crate::val::Val;

/// What an instruction's block does to control, as the table and
/// plausibility rules see it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// Goes on to the next instruction, or branches conditionally.
    Plain,
    /// Always branches to a known address.
    Bra,
    /// Jumps through a computed address.
    Jmp,
    /// Returns.
    Ret,
    /// Takes an exception that does not come back, stops or resets: no
    /// code a table points at does this first.
    Bad,
}

/// One lifted instruction.
pub struct Insn {
    pub block: Block,
    pub len: u8,
    pub kind: Kind,
}

/// Memoizes lifts and misses for one immutable image and its CPU options.
/// Use a fresh cache when RAM code, mapping or options change. The full
/// block address distinguishes continuations at the same instruction.
#[derive(Default)]
pub struct LiftCache(RefCell<HashMap<u64, Option<Rc<Insn>>>>);

impl LiftCache {
    /// Lift a block on its first lookup, outside the map borrow so that
    /// the lifter may also look up another block.
    pub fn get(&self, pc: u64, lift: impl FnOnce() -> Option<Rc<Insn>>) -> Option<Rc<Insn>> {
        if let Some(insn) = self.0.borrow().get(&pc) {
            return insn.clone();
        }
        let insn = lift();
        self.0.borrow_mut().insert(pc, insn.clone());
        insn
    }
}

/// A CPU and the memory it sees.
pub trait Arch {
    /// The address width in bits, also the width of a pointer.
    fn aw(&self) -> u32;
    /// Whether memory is big endian.
    fn big(&self) -> bool;
    /// The stack pointer slot.
    fn sp(&self) -> u16;
    /// The slots whose constant values make a call context.
    fn arg_slots(&self) -> &'static [u16];
    /// Whether an entry slot is likely to be a pointer for discovery heuristics.
    fn aligned(&self, slot: u8) -> bool;
    /// The instruction at block address `pc`.
    fn lift(&self, pc: u64) -> Option<Rc<Insn>>;
    /// The instruction address a block address belongs to, if it is an
    /// instruction of its own.
    fn insn_addr(&self, pc: u64) -> Option<u32>;
    /// Whether code can be at `a` (else it is RAM or a device).
    fn code(&self, a: u32) -> bool;
    /// The constant `size` bytes at `a`, when the bytes never change.
    fn rom(&self, a: u32, size: u8) -> Option<u32>;
    /// Image bytes available to back distinct table entries or branch targets.
    fn image_len(&self) -> usize {
        0
    }

    /// A byte proven immutable. A snapshot of writable code is not enough.
    fn immutable_byte(&self, _a: u32) -> Option<u8> {
        None
    }
    /// True only for a complete callee known to leave the slot unchanged.
    fn preserves(&self, _entry: u32, _slot: u16) -> bool {
        false
    }
    /// True only if no interrupt handler, other processor or DMA can
    /// change RAM, including the stack, between separate memory accesses.
    fn isolated_ram(&self) -> bool {
        false
    }
    /// The canonical address of RAM at `a`.
    fn ram(&self, a: u32) -> Option<u32>;
    /// The state at a frame's entry before its context.
    fn entry(&self) -> Vec<Val>;
    /// What the walk assumes after every block.
    fn fixup(&self, regs: &mut [Val]);
    /// Whether intrinsic `name` with `args` stops the CPU for good.
    fn halts(&self, name: &str, args: &[Val]) -> bool;
    /// The block address of a halted CPU.
    fn halt(&self) -> Option<u64>;
    /// The known handler for a fault guard at this instruction.
    fn fault_target(&self, _pc: u64, _code: u32) -> Option<u32> {
        None
    }
    /// Whether to follow a table inferred from plausibility without a finite index.
    fn guess_tables(&self) -> bool {
        true
    }
    /// The smallest plausible code address.
    fn low(&self) -> u32;
}

/// The kind of `block` at `pc` of `len` bytes; `bad` when it takes an
/// exception that does not come back.
#[must_use]
pub fn kind_of(block: &Block, pc: u64, len: u8, bad: bool) -> Kind {
    if bad {
        return Kind::Bad;
    }
    match (block.exit.flow, block.exit.next) {
        (Flow::Return, _) => Kind::Ret,
        (Flow::Jump, Next::Const(n)) if n != pc + u64::from(len) => Kind::Bra,
        (Flow::Jump, Next::Dynamic(_)) => Kind::Jmp,
        _ => Kind::Plain,
    }
}
