//! 68k variable files: `**TI89**`, `**TI92P*`, `**TI92**` and `**V200**`.

use crate::check::{le16, le32, name, slice, sum16};
use crate::error::{Error, Result};

/// The length of the header before the variable table.
pub const HEADER_LEN: usize = 60;
/// The length of a variable table entry.
pub const ENTRY_LEN: usize = 16;
/// The type id of a folder entry.
pub const FOLDER_TYPE: u8 = 0x1F;
/// The signature after the file size in the data section.
pub const DATA_SIG: [u8; 2] = [0xA5, 0x5A];
/// The tag byte that ends an assembly program's content.
pub const ASM_TAG: u8 = 0xF3;

/// Which signature the file has.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Sig {
    /// `**TI89**`.
    Ti89,
    /// `**TI92P*`.
    Ti92p,
    /// `**TI92**`.
    Ti92,
    /// `**V200**`.
    V200,
}

impl Sig {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Sig::Ti89 => "TI89",
            Sig::Ti92p => "TI92P",
            Sig::Ti92 => "TI92",
            Sig::V200 => "V200",
        }
    }
}

/// An entry of the variable table.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Var {
    /// The folder the variable belongs to; empty for the default folder.
    pub folder: String,
    /// The name.
    pub name: String,
    /// The type id.
    pub type_id: u8,
    /// The attribute byte: 0 none, 1 locked, 2 archived (0x1D, 0x26, 0x27 in the
    /// enhanced group form).
    pub attribute: u8,
    /// The variable data without its checksum.
    pub data: Vec<u8>,
    /// The checksum stored after the data.
    pub stored_checksum: u16,
    /// The checksum computed over the data.
    pub computed_checksum: u16,
    /// The assembly summary, for type 0x21 and 0x1C.
    pub asm: Option<Asm>,
}

impl Var {
    /// Whether the stored checksum matches.
    #[must_use]
    pub fn checksum_ok(&self) -> bool {
        self.stored_checksum == self.computed_checksum
    }
}

/// What the content of an assembly or other-file variable shows.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Asm {
    /// The size word (big-endian) at the front of the content.
    pub size_word: u16,
    /// Whether the size word is the content length minus two.
    pub size_ok: bool,
    /// The last byte of the content.
    pub tag: u8,
    /// Whether the last byte is [`ASM_TAG`].
    pub tag_ok: bool,
    /// The code bytes between the size word and the tag.
    pub code_len: usize,
}

/// A folder entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Folder {
    /// The name.
    pub name: String,
    /// The number of variables the entry declares.
    pub vars: u16,
}

/// A parsed 68k variable file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct MFile {
    /// The signature.
    pub sig: Sig,
    /// The default folder; empty means the current folder of the receiver.
    pub default_folder: String,
    /// The comment.
    pub comment: String,
    /// The folders of the table.
    pub folders: Vec<Folder>,
    /// The variables.
    pub vars: Vec<Var>,
    /// The file size field in the data section.
    pub declared_size: u32,
}

impl MFile {
    /// Whether every variable checksum matches.
    #[must_use]
    pub fn checksums_ok(&self) -> bool {
        self.vars.iter().all(Var::checksum_ok)
    }
}

/// The name of a type id on the 68k family.
#[must_use]
pub fn type_name(id: u8) -> &'static str {
    match id {
        0x00 => "expression",
        0x04 => "list",
        0x06 => "matrix",
        0x0A => "data",
        0x0B => "text",
        0x0C => "string",
        0x0D => "gdb",
        0x0E => "figure",
        0x10 => "picture",
        0x12 => "program",
        0x13 => "function",
        0x14 => "macro",
        0x1C => "other file",
        0x1D => "backup",
        0x1F => "folder",
        0x21 => "assembly program",
        0x23 => "flash os",
        0x24 => "flash app",
        0x25 => "certificate",
        _ => "unknown",
    }
}

/// coverage: ticalc/formats sig.ti89 sig.ti92p sig.ti92 sig.v200
fn sig_of(head: &[u8]) -> Result<Sig> {
    match head {
        b"**TI89**" => Ok(Sig::Ti89),
        b"**TI92P*" => Ok(Sig::Ti92p),
        b"**TI92**" => Ok(Sig::Ti92),
        b"**V200**" | b"**TIV2**" => Ok(Sig::V200),
        _ => Err(Error::UnknownSignature),
    }
}

/// The signature of `bytes`.
///
/// # Errors
///
/// The bytes are empty or carry no 68k signature.
pub fn signature(bytes: &[u8]) -> Result<Sig> {
    if bytes.is_empty() {
        return Err(Error::Empty);
    }
    sig_of(bytes.get(..8).unwrap_or(bytes))
}

/// Parse a 68k variable file. Checksum mismatches are reported per variable,
/// see [`Var::checksum_ok`].
///
/// # Errors
///
/// The signature is unknown, or a length or offset runs past the data.
pub fn parse(bytes: &[u8]) -> Result<MFile> {
    let sig = signature(bytes)?;
    if bytes.get(8..10) != Some(&[0x01, 0x00]) {
        return Err(Error::Malformed(
            "the two bytes after the signature are not 01 00".into(),
        ));
    }
    let default_folder = name(slice(bytes, 10, 8, "the default folder")?);
    let comment = name(slice(bytes, 18, 40, "the comment")?);
    let count = usize::from(le16(bytes, 58, "the entry count")?);
    let table = slice(bytes, HEADER_LEN, count * ENTRY_LEN, "the variable table")?;
    let sig_at = HEADER_LEN + count * ENTRY_LEN;
    let declared_size = le32(bytes, sig_at, "the file size")?;
    if bytes.get(sig_at + 4..sig_at + 6) != Some(&DATA_SIG) {
        return Err(Error::Malformed(
            "the data section lacks the A5 5A signature".into(),
        ));
    }
    let mut starts = Vec::new();
    for e in table.chunks(ENTRY_LEN) {
        starts.push(le32(e, 0, "an entry")? as usize);
    }
    let mut folders = Vec::new();
    let mut vars = Vec::new();
    let mut folder = default_folder.clone();
    for (i, e) in table.chunks(ENTRY_LEN).enumerate() {
        let nm = name(&e[4..12]);
        let type_id = e[12];
        if type_id == FOLDER_TYPE {
            folder.clone_from(&nm);
            folders.push(Folder {
                name: nm,
                vars: le16(e, 14, "a folder")?,
            });
            continue;
        }
        let from = starts[i];
        let to = starts.get(i + 1).copied().unwrap_or(bytes.len());
        if to < from + 2 || to > bytes.len() {
            return Err(Error::Truncated("a variable"));
        }
        let data = bytes[from..to - 2].to_vec();
        let stored_checksum = le16(bytes, to - 2, "a variable checksum")?;
        let computed_checksum = sum16(&data);
        let asm = if type_id == 0x21 || type_id == 0x1C {
            asm_of(&data)
        } else {
            None
        };
        vars.push(Var {
            folder: folder.clone(),
            name: nm,
            type_id,
            attribute: e[13],
            data,
            stored_checksum,
            computed_checksum,
            asm,
        });
    }
    Ok(MFile {
        sig,
        default_folder,
        comment,
        folders,
        vars,
        declared_size,
    })
}

/// Parse and fail on the first variable checksum mismatch.
///
/// # Errors
///
/// As [`parse`], and [`Error::Checksum`] when a checksum is wrong.
pub fn parse_strict(bytes: &[u8]) -> Result<MFile> {
    let f = parse(bytes)?;
    if let Some(v) = f.vars.iter().find(|v| !v.checksum_ok()) {
        return Err(Error::Checksum {
            what: "variable",
            stored: v.stored_checksum,
            computed: v.computed_checksum,
        });
    }
    Ok(f)
}

/// coverage: ticalc/formats m68k.asm.size m68k.asm.tag
fn asm_of(data: &[u8]) -> Option<Asm> {
    let content = data.get(4..)?;
    if content.len() < 3 {
        return None;
    }
    let size_word = u16::from_be_bytes([content[0], content[1]]);
    let tag = content[content.len() - 1];
    Some(Asm {
        size_word,
        size_ok: usize::from(size_word) + 2 == content.len(),
        tag,
        tag_ok: tag == ASM_TAG,
        code_len: content.len() - 3,
    })
}
