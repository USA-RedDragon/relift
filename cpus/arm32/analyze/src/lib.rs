//! Function discovery for 32-bit Arm code across ARM and Thumb state.
//!
//! The machine comes from a [`Platform`]: the CPU profile, the memory map,
//! the code image and what its BIOS calls, DMA and IRQ vector do. The guest
//! crates (`relift-gba-analyze`) are thin layers that describe their machine
//! and pick the roots.
//!
//! A code location ([`Loc`]) is an address, the CPU state (ARM or Thumb)
//! and, for code in work RAM, the copy whose bytes are there. The analysis
//! starts at the roots the caller gives ([`discover`]) and at every handler
//! stored to the IRQ vector, lifts each instruction with
//! `relift-cpu-arm32` and runs the lifted IR over abstract values:
//! constants, partly known bits, an entry register plus an offset, a word
//! loaded from a constant RAM address, a word of the caller's frame, a
//! table index (`base + stride * i`) and a word read from a table. Every rule below follows from the
//! instruction semantics in the IR; nothing is taken from a byte pattern.
//!
//! - State: the state of an instruction is the Thumb bit the IR leaves.
//!   `BX` with a known register interworks by bit 0, `B`, `BL`, `MOV PC`,
//!   `LDR PC` and `POP {PC}` keep the state (ARMv4T), a Thumb `BL` pair is
//!   the two halves the lifter links through `LR`.
//! - Calls: `BL`, and any jump made with `LR` holding the address after it
//!   (`MOV LR,PC` then `BX` or `LDR PC`). The code after a call is reached
//!   only when the callee has a path back to its entry `LR`. A callee that
//!   leaves through a word its caller pushed (a `BL` to a shared epilogue)
//!   ends the caller's frame instead. A jump to another function's entry
//!   (a tail call, a `BX` to code in RAM) returns where that function
//!   returns and keeps what it keeps. A callee that jumps to an address in
//!   an argument register (a `BX` veneer) is resolved with the caller's
//!   value.
//! - Data: words read at constant image addresses (literal pools, tables)
//!   are data and never decoded; [`Report::conflicts`] lists instructions
//!   that a read also covers. Code in RAM reads its own copy as constants
//!   only in literal (PC-relative) loads: the rest of a copy may be
//!   variables the program changes.
//! - Jump tables: a computed jump after a compare with a constant and a
//!   conditional branch on it is run for every index the check lets
//!   through. A jump through a word of an image table with a constant base
//!   and stride follows the entries from the base while each is a code
//!   address, and only as many as the index can reach by its known bits
//!   (a byte load, a mask, a shift). The table ends before the next stop:
//!   the base of another table that code takes as a constant, or a
//!   function entry. Stops are known only once the code is, so discovery
//!   runs again while a stop found falls inside a table read past it. A
//!   value not known times a constant is an index with that stride (a
//!   table of structures).
//! - Pointers: a constant word stored to a constant RAM address and later
//!   jumped through or called gives the target; so do the words of a copy
//!   in RAM. An odd word in the image that discovered code reads as a
//!   constant, or the entries of an image table of such words that code
//!   reads and stores, is a Thumb function entry once its own run lifts
//!   without an undefined instruction and overlaps no data and no other
//!   decoding ([`Origin::AddressTaken`]).
//! - Code in RAM: a BIOS copy call ([`BiosCall::CpuSet`],
//!   [`BiosCall::CpuFastSet`]), an immediate DMA with constant source,
//!   destination and count, or a call whose registers (`r0`-`r12`) hold an
//!   image and a RAM address and which runs to its return on constants
//!   alone (a copy loop, a decompressor) makes a [`RamCopy`]; code reached
//!   in its destination is lifted from those bytes at its run address. Two
//!   RAM addresses work the same way: a word such a run loads from RAM it
//!   did not write and stores unchanged to a constant address is moved
//!   there, and the pointers known at the source hold at the destination
//!   too (a table copied within RAM).
//! - Wrappers: a function that passes an argument on to a callee that
//!   both loads and stores through pointers (a copy) is run again at each
//!   call that gives it a constant image or RAM address, with those
//!   constants; what that run copies and stores is the caller's. Such
//!   runs nest three deep.
//! - RAM tables: a word loaded from a RAM address plus a scaled index
//!   reads the pointers known at each entry.
//! - Rewritten code: a constant stored to a constant RAM address that
//!   changes an instruction found in a copy makes a
//!   [`CopyKind::Rewrite`] of that copy, and the instruction becomes an
//!   entry ([`Origin::Rewritten`]) in both; so does the first instruction
//!   of each run where copies at one address differ, and any such
//!   instruction a branch reaches. Lifted code in RAM checks each
//!   instruction as it is fetched and goes on at these entries when the
//!   bytes are not the ones it was lifted from. A new copy runs again the
//!   functions that transfer into its range.
//! - Rewritten fields: a word loaded from a constant RAM address, with one
//!   field of up to six bits above bit 0 cleared and then ORed with a
//!   value not known, is that word with the field set
//!   (a field symbol). A run that stores such words to
//!   constant addresses is taken to set the same field value in each, and
//!   makes a rewrite for every value of the field. This is a prediction:
//!   an instruction whose bytes the program set otherwise finds no lifted
//!   code and stops the program with a report.
//!
//! Function runs are repeated until the summaries (returns, registers
//! kept, argument effects), the entries and the RAM facts stop changing.
//! A transfer whose target or state stays unknown is listed in
//! [`Report::unresolved`], never guessed. A store to an unknown address is
//! taken not to overwrite the stack frame of the function being run.

mod analysis;
mod conc;
mod config;
mod eval;
mod func;
mod image;
mod loc;
mod platform;
mod report;
mod resume;
mod val;

pub use analysis::discover;
pub use config::{Config, Options};
pub use loc::Loc;
pub use platform::{BiosCall, Dma, Kind, Platform};
pub use relift_cpu_arm32::decode::Profile;
pub use report::{
    CopyKind, Edge, EdgeKind, Function, Limit, Origin, RamCopy, RegionCoverage, Report, Swi, Table,
    Unresolved, UnresolvedKind,
};
pub use resume::{banked_saved_pc, is_cpsr_control_write};
