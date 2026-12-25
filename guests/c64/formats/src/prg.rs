//! Program files: a PRG is a little-endian load address and the bytes that
//! load there; a P00 (PC64) wraps one CBM file in a 26-byte header.

use crate::error::{Error, Result};
use crate::petscii;

/// A program: where it loads and what it loads.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Prg {
    /// The load address from the first two bytes.
    pub load: u16,
    /// The bytes after the load address.
    pub data: Vec<u8>,
}

/// The start of the BASIC program area of the stock memory map.
pub const BASIC_START: u16 = 0x0801;

impl Prg {
    /// Read a PRG.
    ///
    /// # Errors
    ///
    /// The file has fewer than two bytes, or its data runs past `$FFFF`.
    pub fn parse(bytes: &[u8]) -> Result<Prg> {
        Error::need("PRG", 2, bytes.len())?;
        let load = u16::from_le_bytes([bytes[0], bytes[1]]);
        let data = bytes[2..].to_vec();
        if usize::from(load) + data.len() > 0x1_0000 {
            return Err(Error::malformed(
                "PRG",
                format!("{} bytes at ${load:04X} run past $FFFF", data.len()),
            ));
        }
        Ok(Prg { load, data })
    }

    /// The first address after the program.
    #[must_use]
    pub fn end(&self) -> u32 {
        u32::from(self.load) + self.data.len() as u32
    }

    /// The file bytes: load address, then data.
    #[must_use]
    pub fn to_bytes(&self) -> Vec<u8> {
        let mut v = self.load.to_le_bytes().to_vec();
        v.extend_from_slice(&self.data);
        v
    }

    /// The `SYS` address of a one-line BASIC stub (`<line> SYS <n>`) when
    /// the program loads at [`BASIC_START`] and starts with one.
    #[must_use]
    pub fn sys_address(&self) -> Option<u16> {
        if self.load != BASIC_START || self.data.len() < 6 {
            return None;
        }
        let line = &self.data[4..];
        let at = line.iter().take_while(|&&b| b == b' ').count();
        if line.get(at) != Some(&0x9E) {
            return None;
        }
        let digits: String = line[at + 1..]
            .iter()
            .skip_while(|&&b| b == b' ' || b == b'(')
            .take_while(|b| b.is_ascii_digit())
            .map(|&b| char::from(b))
            .collect();
        digits.parse().ok()
    }
}

/// A PC64 P00 file: the C64 name, the record size and the wrapped program.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct P00 {
    /// The C64 file name, without padding.
    pub name: Vec<u8>,
    /// The REL record size, 0 for other files.
    pub record_len: u8,
    /// The file contents after the header.
    pub data: Vec<u8>,
}

/// The P00 signature.
pub const P00_MAGIC: &[u8; 8] = b"C64File\0";

/// The P00 header length.
pub const P00_HEADER: usize = 26;

impl P00 {
    /// Read a P00.
    ///
    /// # Errors
    ///
    /// The header is short or the signature is missing.
    pub fn parse(bytes: &[u8]) -> Result<P00> {
        Error::need("P00", P00_HEADER, bytes.len())?;
        if &bytes[..8] != P00_MAGIC {
            return Err(Error::Signature("P00"));
        }
        Ok(P00 {
            name: petscii::trim(&bytes[8..24], false),
            record_len: bytes[25],
            data: bytes[P00_HEADER..].to_vec(),
        })
    }

    /// The wrapped file as a program.
    ///
    /// # Errors
    ///
    /// The wrapped file is not a valid PRG.
    pub fn prg(&self) -> Result<Prg> {
        Prg::parse(&self.data)
    }
}
