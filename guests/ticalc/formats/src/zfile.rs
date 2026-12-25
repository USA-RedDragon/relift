//! Z80-family variable files, groups and backups: `**TI83**` and `**TI83F*`.

use crate::check::{le16, name, slice, sum16};
use crate::error::{Error, Result};
use crate::model::Family;
use crate::program::{Program, classify};

/// The length of the signature, the three further bytes and the comment.
pub const HEADER_LEN: usize = 55;
/// The comment length.
pub const COMMENT_LEN: usize = 42;

/// Which signature the file has.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Sig {
    /// `**TI83**`: the TI-83.
    Ti83,
    /// `**TI83F*`: the 83 Plus, 84 Plus and 84 Plus CE.
    Ti83f,
}

impl Sig {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Sig::Ti83 => "TI83",
            Sig::Ti83f => "TI83F",
        }
    }
}

/// One variable entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The type id.
    pub type_id: u8,
    /// The name up to its first NUL byte, lossily decoded.
    pub name: String,
    /// The version byte, when the entry has the 13-byte header.
    pub version: Option<u8>,
    /// Whether the archived flag (0x80) is set.
    pub archived: bool,
    /// The variable data.
    pub data: Vec<u8>,
    /// The program classification of a program variable.
    pub program: Option<Program>,
}

/// The three sections of a backup.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Backup {
    /// The type id in the backup header.
    pub type_id: u8,
    /// The memory address in the backup header.
    pub address: u16,
    /// The first section.
    pub first: Vec<u8>,
    /// The second section.
    pub second: Vec<u8>,
    /// The third section.
    pub third: Vec<u8>,
}

/// What the data section holds.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Body {
    /// Variable entries: one variable, or a group.
    Vars(Vec<Entry>),
    /// A system backup.
    Backup(Backup),
}

/// A parsed variable file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ZFile {
    /// The signature.
    pub sig: Sig,
    /// The comment up to its first NUL byte.
    pub comment: String,
    /// The contents.
    pub body: Body,
    /// The checksum stored at the end.
    pub stored_checksum: u16,
    /// The checksum computed from the data section.
    pub computed_checksum: u16,
}

impl ZFile {
    /// Whether the stored checksum matches.
    #[must_use]
    pub fn checksum_ok(&self) -> bool {
        self.stored_checksum == self.computed_checksum
    }

    /// The model family the signature implies.
    #[must_use]
    pub fn family(&self) -> Family {
        Family::Z80
    }
}

/// The name of a type id on the 83 Plus family.
#[must_use]
pub fn type_name(id: u8) -> &'static str {
    match id {
        0x00 => "real",
        0x01 => "real list",
        0x02 => "matrix",
        0x03 => "equation",
        0x04 => "string",
        0x05 => "program",
        0x06 => "locked program",
        0x07 => "picture",
        0x08 => "gdb",
        0x0B | 0x0F => "window settings",
        0x0C => "complex",
        0x0D => "complex list",
        0x10 => "saved window settings",
        0x11 => "table setup",
        0x13 => "backup",
        0x14 => "delete flash app",
        0x15 => "appvar",
        0x17 => "group",
        0x19 => "directory",
        0x23 => "flash os",
        0x24 => "flash app",
        0x26 => "id list",
        0x27 => "certificate request",
        0x29 => "clock",
        _ => "unknown",
    }
}

/// The signature of `bytes`, or why it is not a Z80-family variable file.
///
/// # Errors
///
/// The bytes are empty, carry the signature of a model the reader does not
/// take, or no known signature.
pub fn signature(bytes: &[u8]) -> Result<Sig> {
    if bytes.is_empty() {
        return Err(Error::Empty);
    }
    let head = bytes.get(..8).unwrap_or(bytes);
    sig_of(head)
}

/// coverage: ticalc/formats sig.ti83 sig.ti83f sig.ti82 sig.ti85 sig.ti86
fn sig_of(head: &[u8]) -> Result<Sig> {
    match head {
        b"**TI83**" => Ok(Sig::Ti83),
        b"**TI83F*" => Ok(Sig::Ti83f),
        b"**TI82**" => Err(Error::UnsupportedModel("TI-82")),
        b"**TI85**" => Err(Error::UnsupportedModel("TI-85")),
        b"**TI86**" => Err(Error::UnsupportedModel("TI-86")),
        _ => Err(Error::UnknownSignature),
    }
}

/// Parse a Z80-family variable file. A checksum mismatch is reported in the
/// result, see [`ZFile::checksum_ok`].
///
/// # Errors
///
/// The signature is unknown or unsupported, or a length runs past the data.
pub fn parse(bytes: &[u8]) -> Result<ZFile> {
    let sig = signature(bytes)?;
    if bytes.get(8..11) != Some(&[0x1A, 0x0A, 0x00]) {
        return Err(Error::Malformed(
            "the three bytes after the signature are not 1A 0A 00".into(),
        ));
    }
    let comment = name(slice(bytes, 11, COMMENT_LEN, "the comment")?);
    let data_len = usize::from(le16(bytes, 53, "the data length")?);
    let data = slice(bytes, HEADER_LEN, data_len, "the data section")?;
    let stored_checksum = le16(bytes, HEADER_LEN + data_len, "the checksum")?;
    if bytes.len() != HEADER_LEN + data_len + 2 {
        return Err(Error::Malformed("bytes follow the checksum".into()));
    }
    let computed_checksum = sum16(data);
    let body = if le16(data, 0, "the first entry").ok() == Some(9) {
        Body::Backup(backup(data)?)
    } else {
        Body::Vars(entries(data, sig)?)
    };
    Ok(ZFile {
        sig,
        comment,
        body,
        stored_checksum,
        computed_checksum,
    })
}

/// Parse and fail on a checksum mismatch.
///
/// # Errors
///
/// As [`parse`], and [`Error::Checksum`] when the checksum is wrong.
pub fn parse_strict(bytes: &[u8]) -> Result<ZFile> {
    let f = parse(bytes)?;
    if !f.checksum_ok() {
        return Err(Error::Checksum {
            what: "file",
            stored: f.stored_checksum,
            computed: f.computed_checksum,
        });
    }
    Ok(f)
}

/// coverage: ticalc/formats z80.entry.short z80.entry.long z80.archived z80.group
fn entries(data: &[u8], sig: Sig) -> Result<Vec<Entry>> {
    let mut at = 0;
    let mut out = Vec::new();
    while at < data.len() {
        let hl = usize::from(le16(data, at, "an entry header")?);
        if hl != 0x0B && hl != 0x0D {
            return Err(Error::Malformed(format!(
                "entry header length {hl}, not 11 or 13"
            )));
        }
        if hl == 0x0D && sig == Sig::Ti83 {
            return Err(Error::Malformed(
                "a 13-byte entry header in a TI-83 file".into(),
            ));
        }
        let len = usize::from(le16(data, at + 2, "an entry")?);
        let type_id = *data.get(at + 4).ok_or(Error::Truncated("an entry"))?;
        let nm = name(slice(data, at + 5, 8, "an entry name")?);
        let (version, flag, copy_at) = if hl == 0x0D {
            let v = *data.get(at + 13).ok_or(Error::Truncated("an entry"))?;
            let f = *data.get(at + 14).ok_or(Error::Truncated("an entry"))?;
            (Some(v), f, at + 15)
        } else {
            (None, 0, at + 13)
        };
        let copy = usize::from(le16(data, copy_at, "an entry")?);
        if copy != len {
            return Err(Error::Malformed(format!(
                "entry {nm:?}: the second length {copy} differs from {len}"
            )));
        }
        let body = slice(data, copy_at + 2, len, "variable data")?.to_vec();
        let program = if type_id == 0x05 || type_id == 0x06 {
            classify(Family::Z80, &body)
        } else {
            None
        };
        out.push(Entry {
            type_id,
            name: nm,
            version,
            archived: flag & 0x80 != 0,
            data: body,
            program,
        });
        at = copy_at + 2 + len;
    }
    Ok(out)
}

/// coverage: ticalc/formats z80.backup
fn backup(data: &[u8]) -> Result<Backup> {
    let l1 = usize::from(le16(data, 2, "the backup header")?);
    let type_id = *data.get(4).ok_or(Error::Truncated("the backup header"))?;
    let l2 = usize::from(le16(data, 5, "the backup header")?);
    let l3 = usize::from(le16(data, 7, "the backup header")?);
    let address = le16(data, 9, "the backup header")?;
    let mut at = 11;
    let mut parts = Vec::new();
    for want in [l1, l2, l3] {
        let l = usize::from(le16(data, at, "a backup section length")?);
        if l != want {
            return Err(Error::Malformed(format!(
                "backup section length {l} differs from the header's {want}"
            )));
        }
        parts.push(slice(data, at + 2, l, "a backup section")?.to_vec());
        at += 2 + l;
    }
    if at != data.len() {
        return Err(Error::Malformed("bytes follow the backup sections".into()));
    }
    let third = parts.pop().unwrap_or_default();
    let second = parts.pop().unwrap_or_default();
    let first = parts.pop().unwrap_or_default();
    Ok(Backup {
        type_id,
        address,
        first,
        second,
        third,
    })
}
