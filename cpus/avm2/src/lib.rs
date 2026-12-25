//! The AVM2 (ActionScript 3) frontend of the Flash guest.
//!
//! [`Module::read`] parses an ABC file with Ruffle's `swf` crate (or
//! [`Module::from_swf`] takes every `DoABC` tag of a SWF), and [`verify`]
//! checks one method body the way Ruffle's and avmplus's verifiers do: it
//! decodes the instructions reachable from offset 0 and from the exception
//! handlers, builds the control-flow graph, and fixes the operand-stack and
//! scope-stack height at every instruction. Those heights are what makes the
//! lift a register window: slot `i < num_locals` is local `i`, and stack
//! depth `d` is slot `num_locals + d`.
//!
//! [`decode`] decodes one instruction through the templates generated from
//! our Sail model `cpus/avm2/sail/avm2.sail` (`cpus/avm2/gen`); the
//! verifier still reads code with the `swf` crate, and the two agree on
//! every instruction of the corpus (`tests/decode.rs`). [`lift()`] lifts a
//! verified instruction to `relift-ir` through the same templates, for the
//! instructions whose semantics the model holds (stack, locals, branches,
//! arithmetic, conversions and comparisons on number tags, domain memory);
//! the rest touch the object model and are refused for now.

mod decode;
mod effect;
mod error;
pub mod lift;
mod module;
mod verify;

pub use decode::{DecodeError, Insn, Operand, decode};
pub use effect::{Effect, ScopeEffect, can_throw, effect, is_terminator};
pub use error::{Pool, ReadError, Refusal, VerifyError};
pub use lift::{Group, LiftError, Lifted, TRAP_RANGE, TRAP_SLOW, has_template, lift};
pub use module::Module;
pub use swf::avm2::types::Op;
pub use verify::{Block, Edge, EdgeKind, Handler, Instruction, Verified, verify};
