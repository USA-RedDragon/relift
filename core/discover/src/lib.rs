//! Build-time code discovery over abstract values of the lifted IR,
//! generic over a CPU ([`arch::Arch`]): the engine walks frames (a
//! function with a context of constant argument registers), follows direct
//! branches and calls, resolves indirect transfers through constants, ROM
//! tables, pushed return addresses and code pointers stored to RAM, and
//! reports every transfer it cannot resolve. [`upload`] recovers the
//! memory images a program builds at run time (code copied to RAM, a
//! sound driver uploaded) by running their writers concretely on the
//! lifted blocks. It knows no CPU and no guest.

pub mod arch;
pub mod bounds;
pub mod engine;
pub mod eval;
mod evidence;
mod landings;
pub mod loaded;
pub mod ram;
mod sym;
pub mod targets;
pub mod upload;
pub mod val;
pub mod widen;
pub mod word;

pub use landings::landings;

#[cfg(test)]
mod tests;
