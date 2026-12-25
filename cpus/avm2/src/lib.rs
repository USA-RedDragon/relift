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
//! The decoder is kept apart from the lifter so a Sail model of AVM2 can
//! replace it later.

mod effect;
mod error;
mod module;
mod verify;

pub use effect::{Effect, ScopeEffect, can_throw, effect, is_terminator};
pub use error::{Pool, ReadError, Refusal, VerifyError};
pub use module::Module;
pub use swf::avm2::types::Op;
pub use verify::{Block, Edge, EdgeKind, Handler, Instruction, Verified, verify};
