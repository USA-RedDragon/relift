//! Discovery for 6502 family code on a machine a guest describes.
//!
//! The machine comes from a [`Machine`]: the CPU variant, what each
//! 256-byte page of the address space shows (a guest-named source and the
//! offset there) for reads, opcode fetches and writes in each control
//! state, and how every bus cycle changes that state. Bank registers keyed
//! by data, soft switches that flip on reads and latches that need two reads
//! in a row (a language card) are all the guest's state, followed through
//! [`Machine::access`], which the walk calls for every bus cycle of each
//! lifted instruction: dummy reads and both writes of a read-modify-write
//! included.
//!
//! Paths of abstract states ([`eval`]) run from the roots and from every
//! interrupt entry in every control state reached. A value is a constant, a
//! function of one unknown byte, or unknown, so the two bytes a table gives
//! for one index stay correlated: jump tables, pushed-address `RTS`
//! dispatch and `JMP (abs)` through a vector a loop filled give exactly
//! their targets, and a branch on a comparison narrows the index. A code
//! location ([`Loc`]) is the CPU address with the source and offset the
//! CPU fetches it from, the key the runtime dispatches by.
//!
//! RAM code: the build-time concrete run ([`concrete`], a
//! [`ConcreteMachine`] with its devices, interrupts and an input script)
//! runs the machine from RESET, so code a loader, a decompressor or the
//! system's own boot puts in RAM is found as it ran, each version with a
//! snapshot of the RAM it ran in; the walk is seeded from those versions
//! for their untaken paths. A RAM instruction is matched on its opcode and,
//! for a control transfer, its operands ([`Mask6502`]); other operands
//! are read live when it runs ([`relift_cpu_mos6502::lift_bytes_live`]).
//! [`Report::versions`] gives the RAM code versions for `relift-ramcode`. What cannot be followed is reported
//! ([`Miss`]), never run.

pub mod concrete;
pub mod eval;
pub mod machine;
mod report;
pub mod val;
pub mod walk;

pub use machine::{
    Access, BusCycle, ConcreteMachine, Entry, Machine, PageMap, RamView, SourceId, SourceKind,
};
pub use report::{Loc, Mask6502, Miss, RamForm, Report};
pub use walk::{Config, ENTRY_SRC, Input, Load, ROOT_S, Root, Seed, analyze, options};
