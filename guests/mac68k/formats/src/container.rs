//! Disk image and file containers: raw volumes, Disk Copy 4.2, DART,
//! MacBinary, AppleSingle, AppleDouble and BinHex, unwrapped to a block
//! device or to a single file with its forks.

use crate::error::{Error, Result};
use crate::util::code_str;

/// A single file with its forks and Finder info.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct MacFile {
    /// The Mac name the container records.
    pub name: Option<String>,
    /// The file type.
    pub file_type: Option<[u8; 4]>,
    /// The creator.
    pub creator: Option<[u8; 4]>,
    /// The Finder flags.
    pub finder_flags: Option<u16>,
    /// The data fork.
    pub data_fork: Vec<u8>,
    /// The resource fork.
    pub resource_fork: Vec<u8>,
}

impl MacFile {
    /// The type as text, or an empty string.
    pub fn type_str(&self) -> String {
        self.file_type.map(code_str).unwrap_or_default()
    }

    /// The creator as text, or an empty string.
    pub fn creator_str(&self) -> String {
        self.creator.map(code_str).unwrap_or_default()
    }
}

/// What a container held.
#[derive(Debug, Clone, PartialEq, Eq)]
#[non_exhaustive]
pub enum Kind {
    /// Bare blocks, with no wrapper.
    Raw,
    /// A Disk Copy 4.2 image.
    DiskCopy42 {
        /// The disk name in the header.
        name: String,
        /// Whether the data checksum matches the sectors.
        data_checksum_ok: bool,
        /// Whether the tag checksum matches the tags.
        tag_checksum_ok: bool,
        /// The tag bytes kept with the image.
        tag_size: usize,
    },
    /// A DART image, decoded.
    Dart {
        /// The source disk size in KiB.
        size_kib: u16,
    },
    /// MacBinary; the number is 1, 2 or 3.
    MacBinary(u8),
    /// AppleSingle.
    AppleSingle,
    /// AppleDouble.
    AppleDouble,
    /// BinHex 4.0.
    BinHex,
}

impl Kind {
    /// A short name for listings.
    pub fn name(&self) -> &'static str {
        match self {
            Kind::Raw => "raw",
            Kind::DiskCopy42 { .. } => "dc42",
            Kind::Dart { .. } => "dart",
            Kind::MacBinary(_) => "macbinary",
            Kind::AppleSingle => "applesingle",
            Kind::AppleDouble => "appledouble",
            Kind::BinHex => "binhex",
        }
    }
}

/// The payload of an opened container.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Content {
    /// A block device: volume or partitioned disk bytes.
    Blocks(Vec<u8>),
    /// A single file.
    File(MacFile),
}

/// An opened container.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Image {
    /// The wrapper that was removed.
    pub kind: Kind,
    /// What it held.
    pub content: Content,
}

impl Image {
    /// The block bytes, if this is a block device.
    pub fn blocks(&self) -> Option<&[u8]> {
        match &self.content {
            Content::Blocks(b) => Some(b),
            Content::File(_) => None,
        }
    }

    /// The file, if this is a single file.
    pub fn file(&self) -> Option<&MacFile> {
        match &self.content {
            Content::File(f) => Some(f),
            Content::Blocks(_) => None,
        }
    }
}

const MACBINARY_HEADER: usize = 128;

/// Open a container by its content, never by name.
///
/// # Errors
///
/// The bytes are empty, a damaged container, or none of the known layouts.
pub fn open(bytes: &[u8]) -> Result<Image> {
    if bytes.is_empty() {
        return Err(Error::Empty);
    }
    if let Some(img) = dc42(bytes)? {
        return Ok(img);
    }
    if let Some(img) = dart(bytes)? {
        return Ok(img);
    }
    if bytes.starts_with(&[0x00, 0x05, 0x16, 0x00]) {
        return wrapped(
            Kind::AppleSingle,
            fs_mac::resource_fork::parse_applesingle(bytes),
        );
    }
    if bytes.starts_with(&[0x00, 0x05, 0x16, 0x07]) {
        return wrapped(
            Kind::AppleDouble,
            fs_mac::resource_fork::parse_appledouble(bytes),
        );
    }
    if find(bytes, b"(This file must be converted with BinHex").is_some() {
        let f = fs_mac::binhex::parse_binhex(bytes).map_err(|e| Error::Malformed(e.to_string()))?;
        return Ok(Image {
            kind: Kind::BinHex,
            content: Content::File(MacFile {
                name: Some(f.name),
                file_type: Some(f.type_code),
                creator: Some(f.creator_code),
                finder_flags: Some(f.flags),
                data_fork: f.data_fork,
                resource_fork: f.resource_fork,
            }),
        });
    }
    if let Some(img) = macbinary(bytes) {
        return Ok(img);
    }
    if bytes.len() >= 1024 && bytes.len().is_multiple_of(512) {
        return Ok(Image {
            kind: Kind::Raw,
            content: Content::Blocks(bytes.to_vec()),
        });
    }
    Err(Error::Unsupported(format!(
        "{} bytes match no known container and are not whole 512-byte blocks",
        bytes.len()
    )))
}

fn find(hay: &[u8], needle: &[u8]) -> Option<usize> {
    hay.windows(needle.len()).position(|w| w == needle)
}

fn wrapped(kind: Kind, f: Option<disk_core::filesystem::ImportedResourceFork>) -> Result<Image> {
    let f = f.ok_or_else(|| Error::Malformed(format!("damaged {}", kind.name())))?;
    Ok(Image {
        kind,
        content: Content::File(MacFile {
            name: f.name,
            file_type: f.type_code,
            creator: f.creator_code,
            finder_flags: f.finder_flags,
            data_fork: f.data_fork.unwrap_or_default(),
            resource_fork: f.data,
        }),
    })
}

fn dc42(bytes: &[u8]) -> Result<Option<Image>> {
    let mut cur = std::io::Cursor::new(bytes);
    let Some(h) = dsk_apple::dc42::detect_dc42(&mut cur, bytes.len() as u64) else {
        return Ok(None);
    };
    let start = dsk_apple::dc42::DC42_HEADER_SIZE as usize;
    let payload = bytes
        .get(start..)
        .ok_or(Error::Truncated("Disk Copy header"))?;
    let (data, rest) = payload
        .split_at_checked(h.data_size as usize)
        .ok_or(Error::Truncated("Disk Copy data"))?;
    let tags = rest
        .get(..h.tag_size as usize)
        .ok_or(Error::Truncated("Disk Copy tags"))?;
    let tag_ok = if tags.is_empty() {
        h.tag_checksum == 0
    } else {
        dsk_apple::dc42::dc42_checksum(tags.get(12..).unwrap_or(&[])) == h.tag_checksum
    };
    Ok(Some(Image {
        kind: Kind::DiskCopy42 {
            name: h.disk_name.clone(),
            data_checksum_ok: dsk_apple::dc42::dc42_checksum(data) == h.data_checksum,
            tag_checksum_ok: tag_ok,
            tag_size: tags.len(),
        },
        content: Content::Blocks(data.to_vec()),
    }))
}

fn dart(bytes: &[u8]) -> Result<Option<Image>> {
    if !dsk_apple::dart::is_dart(bytes, bytes.len() as u64) {
        return Ok(None);
    }
    let img = dsk_apple::dart::decode_dart_bytes(bytes).map_err(Error::Malformed)?;
    Ok(Some(Image {
        kind: Kind::Dart {
            size_kib: img.src_size,
        },
        content: Content::Blocks(img.data),
    }))
}

fn macbinary(b: &[u8]) -> Option<Image> {
    if b.len() < MACBINARY_HEADER || b[0] != 0 || b[74] != 0 {
        return None;
    }
    let name_len = b[1] as usize;
    if name_len == 0 || name_len > 63 {
        return None;
    }
    let u32at = |o: usize| u32::from_be_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]]) as usize;
    let (dlen, rlen) = (u32at(83), u32at(87));
    let pad = |n: usize| n.div_ceil(128).checked_mul(128);
    let dpad = pad(dlen)?;
    let rpad = pad(rlen)?;
    let version = if b[122] >= 129 {
        let crc = fs_mac::resource_fork::macbinary_crc16(&b[0..124]);
        if crc != u16::from_be_bytes([b[124], b[125]]) {
            return None;
        }
        if b[122] == 129 { 2 } else { 3 }
    } else {
        if b[82] != 0 || b[122] != 0 || b[123] != 0 {
            return None;
        }
        1
    };
    let d0 = MACBINARY_HEADER;
    let r0 = d0.checked_add(dpad)?;
    let end = r0.checked_add(rlen)?;
    if end > b.len() || b.len() > r0.saturating_add(rpad).saturating_add(128) {
        return None;
    }
    let flags = if version >= 2 {
        u16::from_be_bytes([b[73], b[101]])
    } else {
        u16::from(b[73]) << 8
    };
    let t: [u8; 4] = b[65..69].try_into().ok()?;
    let c: [u8; 4] = b[69..73].try_into().ok()?;
    Some(Image {
        kind: Kind::MacBinary(version),
        content: Content::File(MacFile {
            name: Some(fs_mac::mac_roman::decode_mac_filename(&b[2..2 + name_len])),
            file_type: (t != [0; 4]).then_some(t),
            creator: (c != [0; 4]).then_some(c),
            finder_flags: Some(flags),
            data_fork: b[d0..d0 + dlen].to_vec(),
            resource_fork: b[r0..r0 + rlen].to_vec(),
        }),
    })
}
