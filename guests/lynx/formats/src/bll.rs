//! BLL homebrew programs: the 10-byte header `80 08`, a big-endian load
//! address, a big-endian length and the tag `BS93`.

use crate::error::{Error, Result};

/// The header length.
pub const HEADER_LEN: usize = 10;

/// A decoded BLL header.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Bll {
    /// Where the program loads in the console's RAM.
    pub load_address: u16,
    /// The length field, which counts the header.
    pub length: u16,
    /// Bytes of program data present after the header.
    pub payload: usize,
    /// Whether the length field matches the bytes present.
    pub length_ok: bool,
}

impl Bll {
    /// Whether `bytes` carry the BLL header signature.
    pub fn is_present(bytes: &[u8]) -> bool {
        bytes.len() >= HEADER_LEN
            && bytes[0] == 0x80
            && bytes[1] == 0x08
            && &bytes[6..10] == b"BS93"
    }

    /// Decode the header.
    ///
    /// # Errors
    ///
    /// The signature is missing.
    pub fn parse(bytes: &[u8]) -> Result<Bll> {
        if !Bll::is_present(bytes) {
            return Err(Error::Unsupported("no BLL header".into()));
        }
        let load_address = u16::from_be_bytes([bytes[2], bytes[3]]);
        let length = u16::from_be_bytes([bytes[4], bytes[5]]);
        let payload = bytes.len() - HEADER_LEN;
        Ok(Bll {
            load_address,
            length,
            payload,
            length_ok: usize::from(length) == bytes.len(),
        })
    }
}
