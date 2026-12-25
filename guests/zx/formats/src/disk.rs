//! Disks: CPCEMU DSK and Extended DSK through `relift_diskimg::edsk`,
//! with the format family from the first sector ID, the CP/M directory of
//! the standard single-sided layouts, and AMSDOS and +3DOS file headers.
//!
//! The directory reader handles 9 sectors of 512 bytes per track on one
//! side and 1 KiB allocation blocks, the layout of the CPC data and system
//! formats and of the +3's 180 KiB format; any other geometry gives no
//! directory, not an error.

use relift_diskimg::edsk::Edsk;
pub use relift_diskimg::edsk::{EdskSector as Sector, EdskTrack as Track};

use crate::error::{Error, Result};
use crate::machine::Machine;

/// Which disk layout the first sector ID names.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DiskFamily {
    /// Sector IDs from `$C1`: the CPC data format, no reserved tracks.
    CpcData,
    /// Sector IDs from `$41`: the CPC system format, two reserved tracks.
    CpcSystem,
    /// Sector IDs from `$01`: IBM-style, which is the +3's format.
    IbmOrPlus3,
    /// Any other first ID, or no sector at all.
    Other(Option<u8>),
}

impl DiskFamily {
    /// A short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            DiskFamily::CpcData => "cpc-data",
            DiskFamily::CpcSystem => "cpc-system",
            DiskFamily::IbmOrPlus3 => "ibm-or-plus3",
            DiskFamily::Other(_) => "other",
        }
    }

    /// The machine the layout implies.
    #[must_use]
    pub fn machine(self) -> Option<Machine> {
        match self {
            DiskFamily::CpcData | DiskFamily::CpcSystem => Some(Machine::Cpc6128),
            DiskFamily::IbmOrPlus3 => Some(Machine::ZxPlus3),
            DiskFamily::Other(_) => None,
        }
    }

    fn reserved_tracks(self) -> usize {
        match self {
            DiskFamily::CpcData | DiskFamily::Other(_) => 0,
            DiskFamily::CpcSystem => 2,
            DiskFamily::IbmOrPlus3 => 1,
        }
    }
}

/// The kind of file header a file starts with.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum FileHeader {
    /// A 128-byte AMSDOS header with a good checksum.
    Amsdos {
        /// The file type: 0 BASIC, 1 protected BASIC, 2 binary.
        file_type: u8,
        /// Load address.
        load: u16,
        /// Length.
        length: u16,
        /// Entry address.
        entry: u16,
    },
    /// A 128-byte `PLUS3DOS` header with a good checksum.
    Plus3Dos {
        /// Issue number.
        issue: u8,
        /// Version number.
        version: u8,
        /// The file length including the header.
        total: u32,
        /// The BASIC type: 0 program, 1 number array, 2 character array, 3 code.
        basic_type: u8,
        /// The BASIC length.
        length: u16,
        /// BASIC parameter 1.
        param1: u16,
        /// BASIC parameter 2.
        param2: u16,
    },
}

/// Find an AMSDOS or +3DOS header at the start of `bytes`.
#[must_use]
pub fn file_header(bytes: &[u8]) -> Option<FileHeader> {
    let h = bytes.get(..128)?;
    if &h[..8] == b"PLUS3DOS" && h[8] == 0x1A {
        let sum = h[..127].iter().fold(0u8, |a, b| a.wrapping_add(*b));
        if sum == h[127] {
            let w = |a: usize| u16::from_le_bytes([h[a], h[a + 1]]);
            return Some(FileHeader::Plus3Dos {
                issue: h[9],
                version: h[10],
                total: u32::from_le_bytes([h[11], h[12], h[13], h[14]]),
                basic_type: h[15],
                length: w(16),
                param1: w(18),
                param2: w(20),
            });
        }
    }
    let sum: u16 = h[..67].iter().map(|b| u16::from(*b)).sum();
    if sum == u16::from_le_bytes([h[67], h[68]]) && sum != 0 {
        let w = |a: usize| u16::from_le_bytes([h[a], h[a + 1]]);
        return Some(FileHeader::Amsdos {
            file_type: h[18],
            load: w(21),
            length: w(24),
            entry: w(26),
        });
    }
    None
}

/// One file of the CP/M directory.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DirFile {
    /// The user number.
    pub user: u8,
    /// The name and extension, `NAME.EXT`.
    pub name: String,
    /// The read-only, system and archive attribute bits (extension high bits).
    pub attributes: u8,
    /// The size in bytes the directory records state (128 per record).
    pub size: usize,
    /// The header at the start of the file, when it has one.
    pub header: Option<FileHeader>,
}

/// A disk image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Disk {
    /// The lossless model of the image.
    pub image: Edsk,
    /// The layout the first sector ID names.
    pub family: DiskFamily,
    /// The directory, when the layout allows reading it.
    pub directory: Option<Vec<DirFile>>,
}

impl Disk {
    /// Read a DSK or EDSK.
    ///
    /// # Errors
    ///
    /// The signature, geometry or a track extent is wrong.
    pub fn parse(bytes: &[u8]) -> Result<Disk> {
        let image = Edsk::from_bytes(bytes).map_err(|e| Error::Malformed(e.to_string()))?;
        let first = image
            .tracks
            .iter()
            .find_map(|t| t.sectors.first())
            .map(|s| s.r);
        let family = match first {
            Some(0xC1) => DiskFamily::CpcData,
            Some(0x41) => DiskFamily::CpcSystem,
            Some(0x01) => DiskFamily::IbmOrPlus3,
            o => DiskFamily::Other(o),
        };
        let mut d = Disk {
            image,
            family,
            directory: None,
        };
        d.directory = d.read_directory();
        Ok(d)
    }

    /// Whether the image is an Extended DSK.
    #[must_use]
    pub fn extended(&self) -> bool {
        self.image.extended
    }

    /// The slot of a cylinder and side.
    #[must_use]
    pub fn track(&self, cylinder: u8, side: u8) -> Option<&Track> {
        self.image.track(cylinder, side)
    }

    /// A sector by cylinder, side and record number.
    #[must_use]
    pub fn sector(&self, cylinder: u8, side: u8, record: u8) -> Option<&Sector> {
        self.track(cylinder, side)?
            .sectors
            .iter()
            .find(|s| s.r == record)
    }

    fn standard_layout(&self) -> Option<u8> {
        if self.image.sides != 1 || matches!(self.family, DiskFamily::Other(_)) {
            return None;
        }
        let t = self.track(self.family.reserved_tracks() as u8, 0)?;
        let first = t.sectors.first()?.r;
        if t.sectors.len() == 9
            && t.sectors
                .iter()
                .all(|s| s.n == 2 && s.nominal_size() <= s.data.len())
        {
            Some(first)
        } else {
            None
        }
    }

    fn block(&self, first_id: u8, block: usize) -> Option<Vec<u8>> {
        let mut v = Vec::with_capacity(1024);
        for half in 0..2 {
            let abs = block * 2 + half;
            let cyl = self.family.reserved_tracks() + abs / 9;
            let id = first_id + (abs % 9) as u8;
            let s = self.sector(u8::try_from(cyl).ok()?, 0, id)?;
            v.extend_from_slice(s.copy(0)?);
        }
        Some(v)
    }

    fn read_directory(&self) -> Option<Vec<DirFile>> {
        let first_id = self.standard_layout()?;
        let mut dir = self.block(first_id, 0)?;
        dir.extend(self.block(first_id, 1)?);
        let mut files: Vec<DirFile> = Vec::new();
        let mut firsts: Vec<Option<usize>> = Vec::new();
        for e in dir.as_chunks::<32>().0 {
            if e[0] == 0xE5 || e[0] > 15 {
                continue;
            }
            let strip = |b: &[u8]| -> String {
                b.iter()
                    .map(|c| (c & 0x7F) as char)
                    .collect::<String>()
                    .trim_end()
                    .to_string()
            };
            let name = format!("{}.{}", strip(&e[1..9]), strip(&e[9..12]));
            let attributes = (e[9] >> 7) | (e[10] >> 7) << 1 | (e[11] >> 7) << 2;
            let extent = usize::from(e[12] & 0x1F) | usize::from(e[14] & 0x3F) << 5;
            let records = usize::from(e[15]);
            if let Some(f) = files.iter_mut().find(|f| f.user == e[0] && f.name == name) {
                f.size += records * 128;
                if extent == 0 {
                    let i = files
                        .iter()
                        .position(|f| f.user == e[0] && f.name == name)
                        .unwrap_or(0);
                    firsts[i] = Some(usize::from(e[16]));
                }
                continue;
            }
            files.push(DirFile {
                user: e[0],
                name,
                attributes,
                size: records * 128,
                header: None,
            });
            firsts.push((extent == 0).then_some(usize::from(e[16])));
        }
        for (f, b) in files.iter_mut().zip(firsts) {
            if let Some(b) = b
                && let Some(data) = self.block(first_id, b)
            {
                f.header = file_header(&data);
            }
        }
        Some(files)
    }
}
