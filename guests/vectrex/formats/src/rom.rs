//! Checks of a user-supplied system ROM. relift never ships one; this only
//! says whether a file the user imports has the shape of one.

use crate::error::{Error, Result};

/// The system ROM size: mapped at 0xE000-0xFFFF.
pub const LEN: usize = 0x2000;

/// The address the ROM is mapped at.
pub const BASE: u16 = 0xE000;

/// The MC6809 vectors, from 0xFFF2: SWI3, SWI2, FIRQ, IRQ, SWI, NMI, RESET.
pub const VECTORS: [&str; 7] = ["swi3", "swi2", "firq", "irq", "swi", "nmi", "reset"];

/// A checked system ROM.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SystemRom {
    /// The vectors in [`VECTORS`] order.
    pub vectors: [u16; 7],
}

impl SystemRom {
    /// Check a system ROM image.
    ///
    /// # Errors
    ///
    /// The image is not 8 KiB, or its RESET vector points outside the ROM.
    pub fn parse(bytes: &[u8]) -> Result<SystemRom> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        if bytes.len() != LEN {
            return Err(Error::Unsupported(format!(
                "{} bytes: the system ROM is {LEN} bytes",
                bytes.len()
            )));
        }
        let mut vectors = [0u16; 7];
        for (i, v) in vectors.iter_mut().enumerate() {
            let at = 0x1FF2 + 2 * i;
            *v = u16::from_be_bytes([bytes[at], bytes[at + 1]]);
        }
        if vectors[6] < BASE {
            return Err(Error::Unsupported(format!(
                "RESET vector ${:04X} is outside the ROM",
                vectors[6]
            )));
        }
        Ok(SystemRom { vectors })
    }
}
