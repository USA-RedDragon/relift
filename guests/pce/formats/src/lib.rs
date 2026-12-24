//! The PC Engine / TurboGrafx-16 HuCard format: the optional 512-byte copier
//! header, dumps with their bits in reverse order (found from the interrupt
//! vectors at the end of the first 8 KiB bank), the 8 KiB bank map with the
//! mirroring of sizes that are not a power of two, the 2.5 MiB Street
//! Fighter II style mapper and the SuperGrafx flag (`.sgx` extension or an
//! explicit choice). Console system cards are supplied by the user and only
//! their size is checked. Every test builds its input with [`synth`]; no
//! game data is involved.

pub mod card;
pub mod error;
pub mod synth;
pub mod syscard;

pub use card::{BANK_SIZE, COPIER_LEN, Card, Mapper, Options, System};
pub use error::{Error, Result};
pub use syscard::{SYSCARD_LEN, check_syscard};
