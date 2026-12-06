//! The R5900 profile (the Emotion Engine core of the PlayStation 2): MIPS
//! III with 128-bit general registers, the R5900's three-operand multiply,
//! the second multiply/divide pipeline (HI1, LO1) and the multimedia
//! instructions (MMI), plus MIPS IV's MOVN, MOVZ and PREF.
//!
//! The `int` and `mmi` classes have templates, generated from
//! sail-cheri-mips plus `gen/r5900.sail` and `gen/r5900-mmi.sail`. The
//! loads and stores, branches, COP0, the FPU (COP1) and VU0 macro mode
//! (COP2) decode but have no templates yet (`.work/design/ps2-ee.md`).

pub mod decode;
pub mod lift;
pub mod regs;
