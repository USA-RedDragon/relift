//! The attributes file, listed only: each leaf record's owner, name and
//! kind. Attribute data is not read.

use crate::be;
use crate::error::{Error, Result};
use crate::hfsplus::catalog::{name_string, uni_str};
use crate::hfsplus::fork::ForkData;

/// `recordType` of inline attribute data.
pub const INLINE_DATA: u32 = 0x10;
/// `recordType` of a fork data attribute.
pub const FORK_DATA: u32 = 0x20;
/// `recordType` of an extension attribute (more extents).
pub const EXTENTS: u32 = 0x30;

/// What an attribute record holds.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum AttributeKind {
    /// Inline data of this many bytes.
    Inline(u32),
    /// A fork of this many bytes.
    Fork(u64),
    /// More extents of a fork attribute.
    Extents,
    /// A record type this crate does not know.
    Other(u32),
}

impl AttributeKind {
    /// A short name.
    pub fn name(self) -> &'static str {
        match self {
            AttributeKind::Inline(_) => "inline",
            AttributeKind::Fork(_) => "fork",
            AttributeKind::Extents => "extents",
            AttributeKind::Other(_) => "unknown",
        }
    }
}

/// One attributes file leaf record.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Attribute {
    /// `fileID`: the catalog id it belongs to.
    pub file_id: u32,
    /// `startBlock` of the key.
    pub start_block: u32,
    /// The attribute name.
    pub name: String,
    /// The record kind.
    pub kind: AttributeKind,
}

impl Attribute {
    /// Read a leaf record from its key and data.
    ///
    /// # Errors
    ///
    /// The key or the data is short.
    pub fn parse(key: &[u8], data: &[u8]) -> Result<Attribute> {
        let len = usize::from(be::u16(key, 0, "attribute keyLength")?);
        if len < 12 {
            return Err(Error::Malformed(format!("attribute keyLength {len}")));
        }
        let name = uni_str(key, 12, "attribute name")?;
        let t = be::u32(data, 0, "attribute recordType")?;
        let kind = match t {
            INLINE_DATA => AttributeKind::Inline(be::u32(data, 12, "attrSize")?),
            FORK_DATA => AttributeKind::Fork(ForkData::parse(data, 8)?.logical_size),
            EXTENTS => AttributeKind::Extents,
            t => AttributeKind::Other(t),
        };
        Ok(Attribute {
            file_id: be::u32(key, 4, "attribute fileID")?,
            start_block: be::u32(key, 8, "attribute startBlock")?,
            name: name_string(&name),
            kind,
        })
    }
}
