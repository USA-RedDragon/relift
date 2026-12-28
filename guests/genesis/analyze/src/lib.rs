//! Build-time code discovery for Mega Drive and Genesis cartridges, with
//! no trace and no per-game input.
//!
//! The 68000 walk starts at the reset vector and every exception and
//! interrupt vector and runs the lifted IR of each instruction
//! (`relift-cpu-m68k`) on abstract values, per frame: a function with a
//! context of constant argument registers. It follows direct branches and
//! calls; resolves `jmp`/`jsr` through constants, ROM tables indexed by an
//! unknown (word offset tables, long pointer tables, `jmp (pc,dn)` branch
//! tables, record tables of a stride), pushed return addresses
//! (`move.l x,-(sp); rts`), code pointers stored to RAM cells, object
//! fields and RAM tables (collected over the whole walk and replayed into
//! every site that loads the cell), and pointers callers pass; resumes a
//! caller at whatever return address the callee's stack leaves. A path
//! ends after a block whose only exit stops the CPU for good: `STOP` with
//! every interrupt masked, a branch to itself, a double fault, or an
//! exception that does not come back (illegal, line A/F, address error),
//! whose handler is walked as its own root.
//!
//! The Z80 driver images come from running, concretely on the same lifted
//! blocks, each 68000 frame that writes `$A00000-$A03FFF`, from its call
//! contexts, so plain copies and compressed uploads need no pattern. Each
//! image is walked from 0x0000 and 0x0038 with the Z80 lifter.
//!
//! Every transfer the walk cannot resolve is reported with its site; the
//! walk never guesses past one.

mod analysis;
mod arch;
mod report;
pub mod synth;
mod upload;

use relift_discover::{engine, eval};

pub use analysis::{Config, analyze, vector_name, z80_resume_code, z80_upload_code};
pub use report::{Access, Code, Image, Moment, Open, Report, Run, Site, Stop, WriteSpan};
