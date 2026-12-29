//! The parts the NVIDIA shader front ends share: decoded instructions
//! ([`Inst`], with nvdisasm's text form), their named values ([`fields`]),
//! programs and their headers ([`program`]), and the translator from those
//! instructions to SPIR-V ([`translate`]).
//!
//! The SM86 decoder (`relift-gpu-sm86`) produces these instructions from
//! Ampere words; the SM53 lowering (`relift-gpu-sm53`) produces them from
//! Maxwell instructions, plus the pseudo-instructions of
//! [`translate::pseudo`] where no SM86 form matches.

#![cfg_attr(not(feature = "std"), no_std)]

extern crate alloc;

#[cfg(feature = "std")]
pub mod control;
#[cfg(feature = "std")]
pub mod fields;
#[cfg(feature = "std")]
mod inst;
#[cfg(feature = "std")]
pub mod lower64;
#[cfg(feature = "std")]
pub mod program;
pub mod spirv;
#[cfg(feature = "std")]
pub mod translate;

#[cfg(feature = "std")]
pub use fields::Fields;
#[cfg(feature = "std")]
pub use inst::{CBank, Inst, Operand, RegMods, Sched, Swz, f16_to_f64, fmt_f64, fmt_hex};
