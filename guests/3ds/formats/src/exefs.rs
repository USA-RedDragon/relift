//! ExeFS: a 0x200-byte header of up to ten files, then their contents.

use sha2::{Digest, Sha256};

use crate::bytes::{array_at, ascii, slice, u32_at};
use crate::error::{Error, Result};
use crate::lz;

/// Bytes of the header.
pub const HEADER_SIZE: usize = 0x200;
/// Files the header can hold.
pub const MAX_FILES: usize = 10;

/// One file entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The name, up to 8 characters.
    pub name: String,
    /// Offset after the header.
    pub offset: u32,
    /// Size in bytes.
    pub size: u32,
    /// The SHA-256 recorded for the file.
    pub hash: [u8; 32],
}

/// A parsed ExeFS.
#[derive(Clone, Debug)]
pub struct ExeFs<'a> {
    bytes: &'a [u8],
    entries: Vec<Entry>,
}

impl<'a> ExeFs<'a> {
    /// Parse the header and check that every file fits.
    ///
    /// # Errors
    ///
    /// A short header, an unprintable name or a file outside `bytes`.
    pub fn parse(bytes: &'a [u8]) -> Result<Self> {
        slice(bytes, "ExeFS header", 0, HEADER_SIZE as u64)?;
        let mut entries = Vec::new();
        for i in 0..MAX_FILES {
            let at = 16 * i as u64;
            let raw: [u8; 8] = array_at(bytes, "ExeFS file header", at)?;
            if raw == [0; 8] {
                continue;
            }
            if !raw
                .iter()
                .take_while(|b| **b != 0)
                .all(|b| b.is_ascii_graphic())
            {
                return Err(Error::Malformed("ExeFS file name is not printable ASCII"));
            }
            let offset = u32_at(bytes, "ExeFS file header", at + 8)?;
            let size = u32_at(bytes, "ExeFS file header", at + 12)?;
            slice(
                bytes,
                "ExeFS file",
                HEADER_SIZE as u64 + u64::from(offset),
                u64::from(size),
            )?;
            let hash = array_at(bytes, "ExeFS file hash", 0x1E0 - 32 * i as u64)?;
            entries.push(Entry {
                name: ascii(&raw),
                offset,
                size,
                hash,
            });
        }
        Ok(ExeFs { bytes, entries })
    }

    /// The file entries in header order.
    pub fn entries(&self) -> &[Entry] {
        &self.entries
    }

    /// The bytes of the file called `name`.
    pub fn file(&self, name: &str) -> Option<&'a [u8]> {
        let e = self.entries.iter().find(|e| e.name == name)?;
        let at = HEADER_SIZE + e.offset as usize;
        self.bytes.get(at..at + e.size as usize)
    }

    /// Whether the recorded SHA-256 of `name` matches its contents.
    pub fn hash_ok(&self, name: &str) -> Option<bool> {
        let e = self.entries.iter().find(|e| e.name == name)?;
        let data = self.file(name)?;
        Some(<[u8; 32]>::from(Sha256::digest(data)) == e.hash)
    }

    /// The `.code` file, decompressed when `compressed` is set.
    ///
    /// # Errors
    ///
    /// There is no `.code` or its stream does not decode.
    pub fn code(&self, compressed: bool) -> Result<Vec<u8>> {
        let raw = self
            .file(".code")
            .ok_or(Error::Malformed("ExeFS has no .code file"))?;
        if compressed {
            lz::decompress(raw)
        } else {
            Ok(raw.to_vec())
        }
    }
}
