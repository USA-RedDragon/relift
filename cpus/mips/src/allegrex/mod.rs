//! The Allegrex profile (the PlayStation Portable CPU): MIPS32 with 32-bit
//! general registers, little-endian memory, no load delay slot, likely
//! branches, LL and SC, and the Allegrex's integer additions (CLZ, CLO,
//! MIN, MAX, MADD and its relatives, ROTR, SEB, SEH, WSBH, WSBW, BITREV,
//! EXT, INS, HALT, MFIC, MTIC).
//!
//! The `int`, `ldst`, `branch` and `system` classes have templates,
//! generated from sail-cheri-mips plus `gen/allegrex.sail`. The FPU (COP1)
//! and the VFPU (COP2) are later stages: their words decode as reserved.

pub mod decode;
pub mod lift;
pub mod regs;
