//! The ProDOS volume: volume directory header, directory blocks and entries,
//! with subdirectories listed by bounded recursion. Read only.

use std::collections::BTreeSet;

use crate::error::{Error, Result};
use crate::sector::SectorImage;

/// Subdirectory levels listed below the volume directory.
pub const MAX_DEPTH: usize = 8;

/// A directory entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ProEntry {
    /// The path below the volume, `/`-separated.
    pub path: String,
    /// The storage type nibble.
    pub storage: u8,
    /// The file type byte.
    pub file_type: u8,
    /// The key block.
    pub key_block: u16,
    /// Blocks used.
    pub blocks: u16,
    /// End-of-file position.
    pub eof: u32,
    /// The access byte.
    pub access: u8,
    /// The auxiliary type.
    pub aux_type: u16,
    /// Whether this is a subdirectory.
    pub is_dir: bool,
}

/// A ProDOS volume's directory tree.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ProCatalog {
    /// The volume name.
    pub name: String,
    /// Total blocks the header says.
    pub total_blocks: u16,
    /// Files and directories in the volume directory header.
    pub file_count: u16,
    /// Every entry, directories followed by their contents.
    pub entries: Vec<ProEntry>,
}

fn name_of(b: &[u8], len: usize) -> String {
    b[..len.min(15)]
        .iter()
        .map(|&c| char::from(c & 0x7F))
        .collect()
}

fn valid_name(b: &[u8], len: usize) -> bool {
    (1..=15).contains(&len)
        && b[..len].iter().all(|&c| {
            let c = c & 0x7F;
            c.is_ascii_alphanumeric() || c == b'.'
        })
        && b[0].is_ascii_alphabetic()
}

/// Check block 2 of `img` for a volume directory header: the number of
/// checks that pass and what they say.
#[must_use]
pub fn probe(img: &SectorImage) -> (u32, Vec<String>) {
    let mut score = 0;
    let mut reasons = Vec::new();
    let Some(b) = img.block(2) else {
        return (0, vec!["no block 2".into()]);
    };
    let mut ok = |cond: bool, text: &str| {
        if cond {
            score += 1;
            reasons.push(format!("block 2: {text}"));
        }
    };
    let len = usize::from(b[4] & 15);
    ok(
        b[4] >> 4 == 0xF,
        "storage type $F (volume directory header)",
    );
    ok(b[0] == 0 && b[1] == 0, "no previous block");
    ok(valid_name(&b[5..20], len), "valid volume name");
    ok(
        b[0x23] == 0x27 && b[0x24] == 0x0D,
        "entry length $27, 13 per block",
    );
    let blocks = u16::from_le_bytes([b[0x29], b[0x2A]]);
    ok(
        blocks == 280 || (blocks > 0 && usize::from(blocks) <= img.data.len() / 512),
        "total blocks fit the image",
    );
    (score, reasons)
}

/// Read the directory tree of a ProDOS volume.
///
/// # Errors
///
/// Block 2 is not a volume directory header, or a directory chain is damaged.
pub fn catalog(img: &SectorImage) -> Result<ProCatalog> {
    if probe(img).0 < 5 {
        return Err(Error::NoFileSystem);
    }
    let b = img.block(2).ok_or(Error::NoFileSystem)?;
    let mut cat = ProCatalog {
        name: name_of(&b[5..20], usize::from(b[4] & 15)),
        total_blocks: u16::from_le_bytes([b[0x29], b[0x2A]]),
        file_count: u16::from_le_bytes([b[0x25], b[0x26]]),
        entries: Vec::new(),
    };
    let mut seen = BTreeSet::new();
    list(img, 2, "", 0, &mut seen, &mut cat.entries)?;
    Ok(cat)
}

fn list(
    img: &SectorImage,
    key: usize,
    prefix: &str,
    depth: usize,
    seen: &mut BTreeSet<usize>,
    out: &mut Vec<ProEntry>,
) -> Result<()> {
    let mut block = key;
    let mut first = true;
    while block != 0 {
        if !seen.insert(block) {
            return Err(Error::Malformed(format!("directory loop at block {block}")));
        }
        let b = img
            .block(block)
            .ok_or_else(|| Error::Malformed(format!("directory block {block} is off the disk")))?;
        let start = usize::from(first);
        first = false;
        for i in start..13 {
            let e = &b[4 + 0x27 * i..4 + 0x27 * (i + 1)];
            let storage = e[0] >> 4;
            if storage == 0 || storage > 0xD {
                continue;
            }
            let len = usize::from(e[0] & 15);
            let path = format!("{prefix}{}", name_of(&e[1..16], len));
            let is_dir = storage == 0xD;
            let key_block = u16::from_le_bytes([e[0x11], e[0x12]]);
            out.push(ProEntry {
                path: path.clone(),
                storage,
                file_type: e[0x10],
                key_block,
                blocks: u16::from_le_bytes([e[0x13], e[0x14]]),
                eof: u32::from_le_bytes([e[0x15], e[0x16], e[0x17], 0]),
                access: e[0x1E],
                aux_type: u16::from_le_bytes([e[0x1F], e[0x20]]),
                is_dir,
            });
            if is_dir && depth < MAX_DEPTH && usize::from(key_block) != 0 {
                list(
                    img,
                    usize::from(key_block),
                    &format!("{path}/"),
                    depth + 1,
                    seen,
                    out,
                )?;
            }
        }
        block = usize::from(u16::from_le_bytes([b[2], b[3]]));
    }
    Ok(())
}
