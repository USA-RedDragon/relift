//! The SAMDOS directory: 256-byte entries, two per sector, on the first
//! four tracks of side 0 (more on MasterDOS disks), the 9-byte file header
//! and the sector chain of a file.

use crate::error::{Error, Result};
use crate::image::Image;

/// Bytes in a directory entry.
pub const ENTRY: usize = 256;
/// Bytes in the header at the start of a file's data.
pub const FILE_HEADER: usize = 9;
/// Data bytes in a chained sector; the last two are the next track and
/// sector.
pub const CHAIN_DATA: usize = 510;

/// The DOS that wrote the disk, from the first entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Dos {
    /// SAMDOS: no label.
    Samdos,
    /// MasterDOS: a label at byte 210 and a count of extra directory tracks.
    MasterDos,
    /// BDOS: `BDOS` at byte 232 of the first entry.
    Bdos,
}

impl Dos {
    /// The name used in reports.
    pub fn name(self) -> &'static str {
        match self {
            Dos::Samdos => "SAMDOS",
            Dos::MasterDos => "MasterDOS",
            Dos::Bdos => "BDOS",
        }
    }
}

/// A directory entry's file type (the low five bits of byte 0).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FileType {
    /// An unused slot.
    None,
    /// Spectrum BASIC (MGT +D compatible).
    ZxBasic,
    /// Spectrum numeric array.
    ZxData,
    /// Spectrum string array.
    ZxDataStr,
    /// Spectrum CODE.
    ZxCode,
    /// Spectrum 48K snapshot.
    ZxSnapshot48,
    /// Microdrive file.
    ZxMicrodrive,
    /// Spectrum SCREEN$.
    ZxScreen,
    /// A special file of raw sectors.
    Special,
    /// Spectrum 128K snapshot.
    ZxSnapshot128,
    /// An OPENTYPE stream file.
    OpenType,
    /// An execute file loaded at 0x1BD6.
    ZxExecute,
    /// SAM BASIC program.
    Basic,
    /// SAM numeric array.
    Data,
    /// SAM string array.
    DataStr,
    /// SAM CODE.
    Code,
    /// SAM SCREEN$.
    Screen,
    /// A MasterDOS subdirectory.
    Directory,
    /// A driver application.
    DriverApp,
    /// A driver boot file.
    DriverBoot,
    /// Another type number.
    Other(u8),
}

impl FileType {
    /// The type of byte 0 of an entry.
    pub fn from_byte(b: u8) -> FileType {
        match b & 0x1f {
            0 => FileType::None,
            1 => FileType::ZxBasic,
            2 => FileType::ZxData,
            3 => FileType::ZxDataStr,
            4 => FileType::ZxCode,
            5 => FileType::ZxSnapshot48,
            6 => FileType::ZxMicrodrive,
            7 => FileType::ZxScreen,
            8 => FileType::Special,
            9 => FileType::ZxSnapshot128,
            10 => FileType::OpenType,
            11 => FileType::ZxExecute,
            16 => FileType::Basic,
            17 => FileType::Data,
            18 => FileType::DataStr,
            19 => FileType::Code,
            20 => FileType::Screen,
            21 => FileType::Directory,
            22 => FileType::DriverApp,
            23 => FileType::DriverBoot,
            n => FileType::Other(n),
        }
    }

    /// The name used in reports.
    pub fn name(self) -> String {
        match self {
            FileType::None => "none".into(),
            FileType::ZxBasic => "zx-basic".into(),
            FileType::ZxData => "zx-data".into(),
            FileType::ZxDataStr => "zx-data-str".into(),
            FileType::ZxCode => "zx-code".into(),
            FileType::ZxSnapshot48 => "zx-snapshot-48k".into(),
            FileType::ZxMicrodrive => "zx-microdrive".into(),
            FileType::ZxScreen => "zx-screen".into(),
            FileType::Special => "special".into(),
            FileType::ZxSnapshot128 => "zx-snapshot-128k".into(),
            FileType::OpenType => "opentype".into(),
            FileType::ZxExecute => "zx-execute".into(),
            FileType::Basic => "basic".into(),
            FileType::Data => "data".into(),
            FileType::DataStr => "data-str".into(),
            FileType::Code => "code".into(),
            FileType::Screen => "screen".into(),
            FileType::Directory => "dir".into(),
            FileType::DriverApp => "driver-app".into(),
            FileType::DriverBoot => "driver-boot".into(),
            FileType::Other(n) => format!("type-{n}"),
        }
    }

    /// Whether the file's data starts with the 9-byte file header.
    pub fn has_header(self) -> bool {
        matches!(
            self,
            FileType::ZxBasic
                | FileType::ZxData
                | FileType::ZxDataStr
                | FileType::ZxCode
                | FileType::ZxScreen
                | FileType::Basic
                | FileType::Data
                | FileType::DataStr
                | FileType::Code
                | FileType::Screen
                | FileType::DriverApp
                | FileType::DriverBoot
        )
    }
}

/// The disk-wide facts kept in the first directory entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DiskInfo {
    /// The DOS that wrote the disk.
    pub dos: Dos,
    /// Directory tracks, 4 to 39.
    pub dir_tracks: u8,
    /// The disk label, if any.
    pub label: Option<String>,
}

impl DiskInfo {
    /// Read the facts from the first directory entry.
    pub fn parse(first: &[u8]) -> DiskInfo {
        let ascii = |b: &[u8]| {
            let s: String = b.iter().map(|c| char::from(c & 0x7f)).collect();
            s.trim_end_matches([' ', '\0']).to_string()
        };
        if first.get(232..236) == Some(b"BDOS") {
            let label = (first[210] != 0).then(|| {
                let mut b = first[210..220].to_vec();
                b.extend_from_slice(&first[250..256]);
                ascii(&b)
            });
            return DiskInfo {
                dos: Dos::Bdos,
                dir_tracks: 4,
                label,
            };
        }
        if first[210] != 0 && first[210] != 0xff {
            let label = (first[210] != b'*').then(|| ascii(&first[210..220]));
            return DiskInfo {
                dos: Dos::MasterDos,
                dir_tracks: (4 + first[255]).clamp(4, 39),
                label,
            };
        }
        DiskInfo {
            dos: Dos::Samdos,
            dir_tracks: 4,
            label: None,
        }
    }

    /// How many directory slots the disk has.
    pub fn slots(&self) -> usize {
        let reserved = if self.dir_tracks > 4 { 2 } else { 0 };
        usize::from(self.dir_tracks) * 20 - reserved
    }
}

/// One used directory entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The slot, from 1.
    pub slot: usize,
    /// The type.
    pub file_type: FileType,
    /// Bit 7 of byte 0.
    pub hidden: bool,
    /// Bit 6 of byte 0.
    pub protected: bool,
    /// The name, trailing spaces removed.
    pub name: String,
    /// Sectors used (big-endian at byte 11).
    pub sectors: u16,
    /// The first sector of the chain: track byte and sector.
    pub first: (u8, u8),
    /// The 195-byte sector address map.
    pub map: Vec<u8>,
    /// SAM files: the load address in the 512K address space (page × 16384
    /// + offset, from byte 236).
    pub start: Option<u32>,
    /// The length in bytes (SAM files from byte 239, Spectrum files from
    /// byte 212).
    pub length: u32,
    /// CODE files: the execution address, or none (byte 242 is 0xFF).
    pub execute: Option<u32>,
    /// BASIC files: the auto-run line, or none.
    pub autorun_line: Option<u16>,
}

fn triple(b: &[u8]) -> (u32, u32) {
    (
        u32::from(b[0] & 0x1f),
        u32::from(b[2] & 0x7f) << 8 | u32::from(b[1]),
    )
}

impl Entry {
    /// Read the entry in `raw` at `slot`; `None` for an unused one.
    pub fn parse(slot: usize, raw: &[u8]) -> Option<Entry> {
        let file_type = FileType::from_byte(raw[0]);
        if file_type == FileType::None {
            return None;
        }
        let name: String = raw[1..11].iter().map(|&c| char::from(c)).collect();
        let sam = matches!(
            file_type,
            FileType::Basic
                | FileType::Data
                | FileType::DataStr
                | FileType::Code
                | FileType::Screen
                | FileType::DriverApp
                | FileType::DriverBoot
        );
        let (start, length) = if sam {
            let (page, off) = triple(&raw[236..239]);
            let (pages, rem) = triple(&raw[239..242]);
            (Some(page * 0x4000 + off + 0x4000), pages * 0x4000 + rem)
        } else {
            let len =
                u32::from(raw[210]) << 16 | u32::from(u16::from_le_bytes([raw[212], raw[213]]));
            let start = matches!(
                file_type,
                FileType::ZxCode | FileType::ZxScreen | FileType::ZxBasic
            )
            .then(|| u32::from(u16::from_le_bytes([raw[214], raw[215]])));
            (start, len)
        };
        let execute = match file_type {
            FileType::Code if raw[242] != 0xff => {
                let (page, off) = triple(&raw[242..245]);
                Some(page * 0x4000 + off)
            }
            FileType::ZxCode if raw[219] != 0 => {
                Some(u32::from(u16::from_le_bytes([raw[218], raw[219]])))
            }
            _ => None,
        };
        let autorun_line = match file_type {
            FileType::Basic if raw[242] != 0xff => Some(u16::from_le_bytes([raw[243], raw[244]])),
            _ => None,
        };
        Some(Entry {
            slot,
            file_type,
            hidden: raw[0] & 0x80 != 0,
            protected: raw[0] & 0x40 != 0,
            name: name.trim_end_matches([' ', '\0']).to_string(),
            sectors: u16::from_be_bytes([raw[11], raw[12]]),
            first: (raw[13], raw[14]),
            map: raw[15..210].to_vec(),
            start,
            length,
            execute,
            autorun_line,
        })
    }

    /// The file's bytes, header included when the type has one, read along
    /// the sector chain and cut to the header plus `length`.
    ///
    /// # Errors
    ///
    /// The chain leaves the disk, loops, or ends before the length.
    pub fn data(&self, image: &Image<'_>) -> Result<Vec<u8>> {
        let want = if self.file_type.has_header() {
            FILE_HEADER
        } else {
            0
        } + self.length as usize;
        let mut out = Vec::with_capacity(want);
        let mut seen = std::collections::HashSet::new();
        let (mut track, mut sector) = self.first;
        while out.len() < want {
            if (track, sector) == (0, 0) {
                return Err(Error::Truncated("file chain"));
            }
            if !seen.insert((track, sector)) {
                return Err(Error::Unsupported(format!(
                    "file chain loops at track {track:#x} sector {sector}"
                )));
            }
            let s = image.sector(track, sector)?;
            out.extend_from_slice(&s[..CHAIN_DATA]);
            (track, sector) = (s[CHAIN_DATA], s[CHAIN_DATA + 1]);
        }
        out.truncate(want);
        Ok(out)
    }
}

/// The 256-byte directory entry at `slot` (from 0).
///
/// # Errors
///
/// The slot's sector is outside the image.
pub fn raw_entry<'a>(image: &Image<'a>, info: &DiskInfo, slot: usize) -> Result<&'a [u8]> {
    let index = if info.dir_tracks > 4 && slot >= 80 {
        slot + 2
    } else {
        slot
    };
    let track = (index / 20) as u8;
    let sector = ((index % 20) / 2 + 1) as u8;
    let s = image.sector(track, sector)?;
    let off = (index % 2) * ENTRY;
    Ok(&s[off..off + ENTRY])
}

/// The disk facts and every used entry, stopping at the first never-used
/// slot (name byte zero).
///
/// # Errors
///
/// A directory sector is outside the image.
pub fn read(image: &Image<'_>) -> Result<(DiskInfo, Vec<Entry>)> {
    let first = image.sector(0, 1)?;
    let info = DiskInfo::parse(&first[..ENTRY]);
    let mut entries = Vec::new();
    for slot in 0..info.slots() {
        let raw = raw_entry(image, &info, slot)?;
        match Entry::parse(slot + 1, raw) {
            Some(e) => entries.push(e),
            None if raw[1] == 0 => break,
            None => {}
        }
    }
    Ok((info, entries))
}
