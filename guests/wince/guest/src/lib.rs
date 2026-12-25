//! The Windows CE and Windows Mobile guest: a CE ARM program as a module
//! and its code lifted into C over the ARMv4T and ARMv5TE frontend of
//! `relift-cpu-arm32`.
//!
//! - [`program`]: the PE32 image mapped at its preferred base or any base,
//!   its roots, and its imports as HLE ids bound into the import address
//!   table.
//! - [`reloc`]: the base relocations that move an image.
//! - [`frontend`]: the lifter's blocks reshaped for the runtime's CE layer:
//!   import calls, the Thumb `BL` pair, host frames for calls.
//! - [`lift`]: discovery over `relift-cpu-arm32-analyze` and emission, with
//!   a structured report of what did not lift.

pub mod frontend;
pub mod lift;
pub mod program;
pub mod reloc;

pub use frontend::Wince;
pub use lift::{Discovered, Lifted, Unlifted, discover, lift};
pub use program::{Import, Program, ProgramError, Symbol};
