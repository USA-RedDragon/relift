//! The Nintendo 64DD disk image formats: the 64 MiB NDD dump (every logical
//! block address in order), the physical image (every track and both
//! sides as they lie on the magnetic disk, the layout the ares drive model
//! calls its own) and the development D64 image (a 0x200-byte header and
//! then only the used blocks). A [`Disk`] holds the physical image and
//! converts to the LBA-ordered NDD form.
//!
//! The layout tables, the validity checks of the system area and the
//! conversions are ported from ares (mia/medium/nintendo-64dd.cpp and
//! n64/dd/drive.cpp), which carries this notice:
//!
//! Copyright (c) 2004-2025 ares team, Near et al
//!
//! Permission to use, copy, modify, and/or distribute this software for any
//! purpose with or without fee is hereby granted, provided that the above
//! copyright notice and this permission notice appear in all copies.
//!
//! THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
//! WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
//! MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
//! ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
//! WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
//! ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
//! OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
//!
//! One deliberate difference: ares stamps a random manufacture line and the
//! current time into the disk id blocks of every image it loads, so that
//! swapped disks differ. That stamp is not applied here; the output is a
//! pure function of the input.
//!
//! The system area (0xE8 bytes, repeated 0x55 times in a block) is read as
//! ares does: byte 0 to 3 region magic, byte 4 format type (0x10), byte 5
//! disk type (0x10 plus the type 0 to 6), byte 6 and 7 the IPL load size in
//! blocks (big-endian), bytes 8 to 0x17 the cumulative defect track count
//! of each physical zone, bytes 0x18 to 0x1B all 0xFF, bytes 0x1C to 0x1F
//! the IPL load address (big-endian, 0x80 in the first byte) and from 0x20
//! the defect track numbers.

use crate::error::{Error, Result};
use std::ops::Range;

/// The size of an NDD dump: every LBA, in order.
pub const NDD_SIZE: usize = 0x3DEC800;
/// The size of the physical image.
pub const PHYSICAL_SIZE: usize = 0x435B0C0;
/// The number of logical block addresses on a disk.
pub const LBA_COUNT: u32 = 0x10DC;
/// The size of the D64 header; its data starts at LBA 24.
pub const D64_HEADER: usize = 0x200;
/// The first LBA of the user area, where a D64 image's data begins.
pub const USER_LBA: u32 = 24;
/// The size of the system area record.
pub const SYSTEM_SIZE: usize = 0xE8;
/// The length of the error table: 1175 tracks, 2 blocks, 2 sides.
pub const ERROR_TABLE_SIZE: usize = 1175 * 2 * 2;

const D64_MIN: usize = 0x4F08;
const D64_MAX: usize = 0x3D79140;
const BLOCK0: usize = 0x4D08;
const SYSTEM_BLOCKS: [usize; 4] = [0, 1, 8, 9];
const DISK_ID_BLOCKS: [usize; 2] = [14, 15];

/// The data size of a block in each of the nine track size classes.
pub const BLOCK_SIZES: [u32; 9] = [
    0x4D08, 0x47B8, 0x4510, 0x3FC0, 0x3A70, 0x3520, 0x2FD0, 0x2A80, 0x2530,
];

/// For each disk type, the LBA at which each of the 16 virtual zones ends.
pub const VZONE_LBA: [[u16; 16]; 7] = [
    [
        0x0124, 0x0248, 0x035A, 0x047E, 0x05A2, 0x06B4, 0x07C6, 0x08D8, 0x09EA, 0x0AB6, 0x0B82,
        0x0C94, 0x0DA6, 0x0EB8, 0x0FCA, 0x10DC,
    ],
    [
        0x0124, 0x0248, 0x035A, 0x046C, 0x057E, 0x06A2, 0x07C6, 0x08D8, 0x09EA, 0x0AFC, 0x0BC8,
        0x0C94, 0x0DA6, 0x0EB8, 0x0FCA, 0x10DC,
    ],
    [
        0x0124, 0x0248, 0x035A, 0x046C, 0x057E, 0x0690, 0x07A2, 0x08C6, 0x09EA, 0x0AFC, 0x0C0E,
        0x0CDA, 0x0DA6, 0x0EB8, 0x0FCA, 0x10DC,
    ],
    [
        0x0124, 0x0248, 0x035A, 0x046C, 0x057E, 0x0690, 0x07A2, 0x08B4, 0x09C6, 0x0AEA, 0x0C0E,
        0x0D20, 0x0DEC, 0x0EB8, 0x0FCA, 0x10DC,
    ],
    [
        0x0124, 0x0248, 0x035A, 0x046C, 0x057E, 0x0690, 0x07A2, 0x08B4, 0x09C6, 0x0AD8, 0x0BEA,
        0x0D0E, 0x0E32, 0x0EFE, 0x0FCA, 0x10DC,
    ],
    [
        0x0124, 0x0248, 0x035A, 0x046C, 0x057E, 0x0690, 0x07A2, 0x086E, 0x0980, 0x0A92, 0x0BA4,
        0x0CB6, 0x0DC8, 0x0EEC, 0x1010, 0x10DC,
    ],
    [
        0x0124, 0x0248, 0x035A, 0x046C, 0x057E, 0x0690, 0x07A2, 0x086E, 0x093A, 0x0A4C, 0x0B5E,
        0x0C70, 0x0D82, 0x0E94, 0x0FB8, 0x10DC,
    ],
];

/// For each disk type, the physical zone (0 to 7 on the first side, 8 to 15
/// on the second) of each virtual zone.
pub const VZONE_TO_PZONE: [[u8; 16]; 7] = [
    [
        0x0, 0x1, 0x2, 0x9, 0x8, 0x3, 0x4, 0x5, 0x6, 0x7, 0xF, 0xE, 0xD, 0xC, 0xB, 0xA,
    ],
    [
        0x0, 0x1, 0x2, 0x3, 0xA, 0x9, 0x8, 0x4, 0x5, 0x6, 0x7, 0xF, 0xE, 0xD, 0xC, 0xB,
    ],
    [
        0x0, 0x1, 0x2, 0x3, 0x4, 0xB, 0xA, 0x9, 0x8, 0x5, 0x6, 0x7, 0xF, 0xE, 0xD, 0xC,
    ],
    [
        0x0, 0x1, 0x2, 0x3, 0x4, 0x5, 0xC, 0xB, 0xA, 0x9, 0x8, 0x6, 0x7, 0xF, 0xE, 0xD,
    ],
    [
        0x0, 0x1, 0x2, 0x3, 0x4, 0x5, 0x6, 0xD, 0xC, 0xB, 0xA, 0x9, 0x8, 0x7, 0xF, 0xE,
    ],
    [
        0x0, 0x1, 0x2, 0x3, 0x4, 0x5, 0x6, 0x7, 0xE, 0xD, 0xC, 0xB, 0xA, 0x9, 0x8, 0xF,
    ],
    [
        0x0, 0x1, 0x2, 0x3, 0x4, 0x5, 0x6, 0x7, 0xF, 0xE, 0xD, 0xC, 0xB, 0xA, 0x9, 0x8,
    ],
];

/// For each physical zone, the track number its tracks are counted from
/// (the second side counts down from the first track of its zone).
pub const TRACK_PHYSICAL: [u16; 16] = [
    0x000, 0x09E, 0x13C, 0x1D1, 0x266, 0x2FB, 0x390, 0x425, 0x091, 0x12F, 0x1C4, 0x259, 0x2EE,
    0x383, 0x418, 0x48A,
];

/// For each physical zone, its byte offset in the physical image.
pub const START_OFFSET: [u32; 16] = [
    0x0, 0x5F15E0, 0xB79D00, 0x10801A0, 0x1523720, 0x1963D80, 0x1D414C0, 0x20BBCE0, 0x23196E0,
    0x28A1E00, 0x2DF5DC0, 0x3299340, 0x36D99A0, 0x3AB70E0, 0x3E31900, 0x4149200,
];

/// How a disk image is stored.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum DiskFormat {
    /// The NDD dump: every LBA in order, defect tracks skipped.
    Ndd,
    /// The D64 image: a 0x200-byte header and the used LBAs from 24.
    D64,
    /// The physical image of every track.
    Physical,
}

/// Whether `bytes` are a 64DD disk image: an NDD, D64 or physical image
/// that parses.
#[must_use]
pub fn is_disk_image(bytes: &[u8]) -> bool {
    DiskFormat::detect(bytes).is_ok() && Disk::parse(bytes).is_ok()
}

/// Whether the file at `path` is a 64DD disk image; its size is checked
/// before it is read.
#[must_use]
pub fn is_disk_file(path: &std::path::Path) -> bool {
    let sized = std::fs::metadata(path)
        .ok()
        .and_then(|m| usize::try_from(m.len()).ok())
        .and_then(DiskFormat::from_len)
        .is_some();
    sized && std::fs::read(path).is_ok_and(|b| is_disk_image(&b))
}

impl DiskFormat {
    /// The format a size can be, without looking at the content; a D64 size
    /// is only a candidate here, [`DiskFormat::detect`] checks it.
    #[must_use]
    pub fn from_len(len: usize) -> Option<DiskFormat> {
        if len == NDD_SIZE {
            Some(DiskFormat::Ndd)
        } else if len == PHYSICAL_SIZE {
            Some(DiskFormat::Physical)
        } else if (D64_MIN..D64_MAX).contains(&len) {
            Some(DiskFormat::D64)
        } else {
            None
        }
    }

    /// The format of `bytes`: by size, and for a D64 image the size its
    /// header lays out must equal the length.
    pub fn detect(bytes: &[u8]) -> Result<DiskFormat> {
        match DiskFormat::from_len(bytes.len()) {
            None => Err(Error::TooShort(bytes.len())),
            Some(DiskFormat::D64) => {
                let layout = D64Layout::read(bytes)?;
                if layout.data_size() + D64_HEADER == bytes.len() {
                    Ok(DiskFormat::D64)
                } else {
                    Err(Error::Disk(
                        "the size does not match the layout in the header",
                    ))
                }
            }
            Some(f) => Ok(f),
        }
    }
}

/// The region a disk was made for.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Region {
    /// Retail, first magic byte 0xE8.
    Japan,
    /// Retail, any other valid magic.
    Usa,
    /// A development disk: zero magic, no retail system area.
    Dev,
}

/// Where the first stage boot code is loaded and how much of it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct LoadInfo {
    /// The load address, big-endian at system area byte 0x1C.
    pub load_addr: u32,
    /// The number of blocks to load, big-endian at system area byte 6.
    pub load_blocks: u16,
}

/// The size in bytes of a block of physical zone `pzone` (0 to 15; larger
/// values are taken as 15).
#[must_use]
pub fn block_size(pzone: u8) -> u32 {
    let p = usize::from(pzone.min(15));
    BLOCK_SIZES[if p > 7 { p - 7 } else { p }]
}

fn vzone_of(disk_type: usize, lba: u32) -> usize {
    VZONE_LBA[disk_type].partition_point(|&e| u32::from(e) <= lba)
}

fn pzone_of(disk_type: usize, lba: u32) -> usize {
    usize::from(VZONE_TO_PZONE[disk_type][vzone_of(disk_type, lba).min(15)])
}

/// The size in bytes of the data of `lba`, or 0 when out of range.
#[must_use]
pub fn lba_size(disk_type: u8, lba: u32) -> u32 {
    let t = usize::from(disk_type);
    if t > 6 || lba >= LBA_COUNT {
        return 0;
    }
    block_size(pzone_of(t, lba) as u8)
}

/// Where the data of `lba` lies in the physical image: its byte offset and
/// its size. `sys` is the system area (at least 0xE8 bytes for a disk with
/// defects): the cumulative defect counts at 8 to 0x17 and the defect
/// track list from 0x20 push a block to the next good track, exactly as in
/// ares' conversion. A block is two per track, the first and last LBA of
/// every four on the first block of the track.
pub fn lba_to_physical(disk_type: u8, sys: &[u8], lba: u32) -> Result<(usize, usize)> {
    let t = usize::from(disk_type);
    if t > 6 {
        return Err(Error::Disk("disk type above 6"));
    }
    if lba >= LBA_COUNT {
        return Err(Error::Disk("LBA out of range"));
    }
    let vz = vzone_of(t, lba);
    let pz = usize::from(VZONE_TO_PZONE[t][vz]);
    let head = pz > 7;
    let in_zone = lba
        - if vz > 0 {
            u32::from(VZONE_LBA[t][vz - 1])
        } else {
            0
        };
    let track_start = u32::from(TRACK_PHYSICAL[if head { pz - 8 } else { pz }]);
    let base = u32::from(TRACK_PHYSICAL[pz]);
    let mut track = if head {
        base.checked_sub(in_zone >> 1)
    } else {
        base.checked_add(in_zone >> 1)
    }
    .ok_or(Error::Disk("track out of range"))?;
    let short = Error::Disk("system area too short for the defect list");
    let mut defect = if pz > 0 {
        usize::from(*sys.get(8 + pz - 1).ok_or(short)?)
    } else {
        0
    };
    let end = usize::from(
        *sys.get(8 + pz)
            .ok_or(Error::Disk("system area too short"))?,
    );
    let mut amount = end
        .checked_sub(defect)
        .ok_or(Error::Disk("defect counts decrease"))?;
    while amount != 0 {
        let at = *sys
            .get(0x20 + defect)
            .ok_or(Error::Disk("defect list out of range"))?;
        if u32::from(at) + track_start > track {
            break;
        }
        track += 1;
        defect += 1;
        amount -= 1;
    }
    let block = u32::from(!matches!(lba & 3, 0 | 3));
    let size = block_size(pz as u8);
    let into = track
        .checked_sub(track_start)
        .ok_or(Error::Disk("track before its zone"))?;
    let offset = u64::from(START_OFFSET[pz])
        + u64::from(into) * u64::from(size) * 2
        + u64::from(block) * u64::from(size);
    let end = offset + u64::from(size);
    if end > PHYSICAL_SIZE as u64 {
        return Err(Error::Disk("block beyond the physical image"));
    }
    Ok((offset as usize, size as usize))
}

fn rom_zone_count(disk_type: usize) -> usize {
    VZONE_TO_PZONE[disk_type]
        .iter()
        .take_while(|&&p| usize::from(p & 7) + usize::from(p > 7) <= disk_type + 2)
        .count()
}

/// The LBAs of the ROM area of a disk type. The drive model (ares
/// `DD::seekTrack`) calls a track ROM when its zone number is at most the
/// disk type plus 2, where a zone of the second side counts as its index
/// within the side plus 1. The virtual order puts ROM zones first, so the
/// ROM area is the leading virtual zones for which that holds.
#[must_use]
pub fn rom_lba_range(disk_type: u8) -> Range<u32> {
    let t = usize::from(disk_type.min(6));
    let n = rom_zone_count(t);
    0..u32::from(VZONE_LBA[t][n - 1])
}

/// The LBAs of the RAM (writable) area of a disk type: all after the ROM.
#[must_use]
pub fn ram_lba_range(disk_type: u8) -> Range<u32> {
    rom_lba_range(disk_type).end..LBA_COUNT
}

/// Whether `lba` is in the ROM area of a disk of `disk_type`.
#[must_use]
pub fn lba_is_rom(disk_type: u8, lba: u32) -> bool {
    rom_lba_range(disk_type).contains(&lba)
}

struct D64Layout {
    disk_type: usize,
    rom_end: u32,
    ram_start: u32,
    ram_end: u32,
}

impl D64Layout {
    fn read(b: &[u8]) -> Result<D64Layout> {
        let disk_type = usize::from(b[5]);
        if disk_type > 6 {
            return Err(Error::Disk("disk type above 6"));
        }
        let be = |i: usize| (u32::from(b[i]) << 8) + u32::from(b[i + 1]);
        let rom_end = be(0xE0) + USER_LBA;
        let mut ram_start = be(0xE2);
        let mut ram_end = be(0xE4);
        if (ram_start == 0xFFFF) != (ram_end == 0xFFFF) {
            return Err(Error::Disk("only one of the RAM bounds is unset"));
        }
        if ram_start != 0xFFFF {
            ram_start += USER_LBA;
            ram_end += USER_LBA;
        }
        Ok(D64Layout {
            disk_type,
            rom_end,
            ram_start,
            ram_end,
        })
    }

    fn includes(&self, lba: u32) -> bool {
        lba >= USER_LBA && !(lba > self.rom_end && lba < self.ram_start) && lba <= self.ram_end
    }

    fn data_size(&self) -> usize {
        (0..LBA_COUNT)
            .filter(|&l| self.includes(l))
            .map(|l| lba_size(self.disk_type as u8, l) as usize)
            .sum()
    }
}

fn repeats(block: &[u8], size: usize) -> bool {
    (0..size).all(|i| (0..0x55).all(|j| block[i] == block[j * size + i]))
}

fn valid_system(block: &[u8], dev: bool) -> bool {
    let magic_ok = if dev {
        block[..4] == [0, 0, 0, 0]
    } else {
        [
            (0, [0xE8, 0x22]),
            (1, [0x48, 0x63]),
            (2, [0xD3, 0xEE]),
            (3, [0x16, 0x56]),
        ]
        .iter()
        .all(|&(i, ok)| ok.contains(&block[i]))
    };
    magic_ok
        && block[4] == 0x10
        && (0x10..0x17).contains(&block[5])
        && block[0x18..0x1C] == [0xFF; 4]
        && block[0x1C] == 0x80
        && repeats(block, if dev { 0xC0 } else { SYSTEM_SIZE })
}

fn block_at(bytes: &[u8], n: usize) -> &[u8] {
    &bytes[n * BLOCK0..(n + 1) * BLOCK0]
}

fn error_table(bytes: &[u8], fmt: DiskFormat) -> Result<Vec<u8>> {
    let mut out = vec![0u8; ERROR_TABLE_SIZE];
    match fmt {
        DiskFormat::D64 => {
            for sb in SYSTEM_BLOCKS {
                out[sb] = 1;
            }
            let skip =
                |n: usize| matches!(n, 5..=7 | 0x1C..=0x1F | 0xE0..=0xE5 | 0x100..=0x11F | 0x1E8);
            if (0..D64_HEADER).any(|n| !skip(n) && bytes[n] != 0) {
                return Err(Error::Disk("unused bytes of the D64 header are not zero"));
            }
            if bytes[5] >= 7
                || bytes[6] >= 2
                || bytes[0x1C] != 0x80
                || bytes[0x1D] >= 0x80
                || bytes[0xE0] > 0x10
                || (bytes[0xE2] > 0x10 && bytes[0xE2] < 0xFF)
                || (bytes[0xE4] > 0x10 && bytes[0xE4] < 0xFF)
            {
                return Err(Error::Disk("D64 header fields out of range"));
            }
        }
        DiskFormat::Ndd | DiskFormat::Physical => {
            let ndd = fmt == DiskFormat::Ndd;
            for sb in SYSTEM_BLOCKS {
                out[sb] = 1;
                if valid_system(block_at(bytes, sb), false) {
                    out[sb] = 0;
                    out[12] = 1;
                }
            }
            if out[12] == 0 {
                for sb in SYSTEM_BLOCKS {
                    let at = if ndd { (sb + 2) ^ 1 } else { sb + 2 };
                    out[sb + 2] = 1;
                    if valid_system(block_at(bytes, at), true) {
                        out[sb + 2] = 0;
                    }
                }
            }
            for id in DISK_ID_BLOCKS {
                out[id] = u8::from(!repeats(block_at(bytes, id), SYSTEM_SIZE));
            }
        }
    }
    Ok(out)
}

/// A parsed disk: the physical image and what was learned from the system
/// area and the disk id blocks.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Disk {
    /// The physical image, [`PHYSICAL_SIZE`] bytes.
    pub physical: Vec<u8>,
    /// ares' error table: one byte per block, nonzero for a bad block;
    /// entry 12 is 1 when a retail system area was found (zero marks a
    /// development disk), entries 0, 1, 8, 9 the retail system blocks,
    /// 2, 3, 10, 11 the development ones, 14 and 15 the disk id blocks.
    /// Indexes are LBAs for an NDD input and physical blocks otherwise.
    pub error_table: Vec<u8>,
    /// The disk type, 0 to 6.
    pub disk_type: u8,
    /// Whether this is a development disk (no retail system area).
    pub dev: bool,
    /// The region.
    pub region: Region,
    /// The four disk id bytes, zero when both id blocks are bad.
    pub id: [u8; 4],
    /// The system area, [`SYSTEM_SIZE`] bytes (zero padded for a
    /// development disk, whose record is 0xC0 bytes).
    pub system: Vec<u8>,
    map: Vec<(u32, u32)>,
}

impl Disk {
    /// Parses an NDD, physical or D64 image as ares loads it, minus the
    /// manufacture stamp. The system area used is the first valid one of
    /// the blocks 0, 1, 8, 9 (the development copies for a development
    /// disk); a physical image with none is refused, where ares copies it
    /// blindly. Every LBA must map inside the physical image.
    pub fn parse(bytes: &[u8]) -> Result<Disk> {
        let fmt = DiskFormat::detect(bytes)?;
        let error_table = error_table(bytes, fmt)?;
        let dev = error_table[12] == 0;
        let mut physical = vec![0u8; PHYSICAL_SIZE];
        let mut region = Region::Japan;
        let mut system = vec![0u8; SYSTEM_SIZE];
        let rec = if dev { 0xC0 } else { SYSTEM_SIZE };
        let good = SYSTEM_BLOCKS
            .iter()
            .copied()
            .find(|&sb| error_table[sb + if dev { 2 } else { 0 }] == 0);
        let disk_type;
        match fmt {
            DiskFormat::Physical => {
                physical.copy_from_slice(bytes);
                let sb = good.ok_or(Error::Disk("no valid system area"))?;
                let at = sb + if dev { 2 } else { 0 };
                system[..rec].copy_from_slice(&block_at(bytes, at)[..rec]);
                disk_type = system[5] & 0xF;
            }
            DiskFormat::Ndd => {
                let sb = good.ok_or(Error::Disk("no valid system area"))?;
                let at = if dev { (sb + 2) ^ 1 } else { sb };
                system[..rec].copy_from_slice(&block_at(bytes, at)[..rec]);
                disk_type = system[5] & 0xF;
                let mut pos = 0;
                for lba in 0..LBA_COUNT {
                    let (off, size) = lba_to_physical(disk_type, &system, lba)?;
                    physical[off..off + size].copy_from_slice(&bytes[pos..pos + size]);
                    pos += size;
                }
            }
            DiskFormat::D64 => {
                let layout = D64Layout::read(bytes)?;
                disk_type = layout.disk_type as u8;
                let header = &bytes[..SYSTEM_SIZE];
                for sb in SYSTEM_BLOCKS {
                    let off = (sb + 2) * BLOCK0;
                    physical[off..off + 0xC0].copy_from_slice(&header[..0xC0]);
                    physical[off + 4] = 0x10;
                    physical[off + 5] += 0x10;
                    for m in 1..85 {
                        physical.copy_within(off..off + 0xC0, off + m * 0xC0);
                    }
                }
                for id in DISK_ID_BLOCKS {
                    let off = id * BLOCK0;
                    for m in 0..85 {
                        physical[off + m * 0xE8..off + (m + 1) * 0xE8]
                            .copy_from_slice(&bytes[0x100..0x100 + 0xE8]);
                    }
                }
                system[..0xC0].copy_from_slice(&physical[2 * BLOCK0..2 * BLOCK0 + 0xC0]);
                let mut pos = D64_HEADER;
                for lba in (0..LBA_COUNT).filter(|&l| layout.includes(l)) {
                    let (off, size) = lba_to_physical(disk_type, &system, lba)?;
                    physical[off..off + size].copy_from_slice(&bytes[pos..pos + size]);
                    pos += size;
                }
            }
        }
        if disk_type > 6 {
            return Err(Error::Disk("disk type above 6"));
        }
        if dev {
            region = Region::Dev;
        } else if let Some(sb) = good {
            let first = if fmt == DiskFormat::Ndd {
                bytes[sb * BLOCK0]
            } else {
                system[0]
            };
            region = if first == 0xE8 {
                Region::Japan
            } else {
                Region::Usa
            };
        }
        let mut id = [0u8; 4];
        if let Some(n) = DISK_ID_BLOCKS
            .iter()
            .copied()
            .find(|&n| error_table[n] == 0)
        {
            let at = if fmt == DiskFormat::D64 {
                0x100
            } else {
                n * BLOCK0
            };
            id.copy_from_slice(&bytes[at..at + 4]);
        }
        let mut map = Vec::with_capacity(LBA_COUNT as usize);
        for lba in 0..LBA_COUNT {
            let (off, size) = lba_to_physical(disk_type, &system, lba)?;
            map.push((off as u32, size as u32));
        }
        Ok(Disk {
            physical,
            error_table,
            disk_type,
            dev,
            region,
            id,
            system,
            map,
        })
    }

    /// The data of `lba`, empty when `lba` is out of range.
    #[must_use]
    pub fn read_lba(&self, lba: u32) -> &[u8] {
        match self.map.get(lba as usize) {
            Some(&(off, size)) => &self.physical[off as usize..(off + size) as usize],
            None => &[],
        }
    }

    /// Every LBA's data in order.
    pub fn lba_blocks(&self) -> impl Iterator<Item = &[u8]> {
        (0..LBA_COUNT).map(|l| self.read_lba(l))
    }

    /// The whole disk in LBA order, [`NDD_SIZE`] bytes: the NDD dump. The
    /// bytes of a D64 image's unused LBAs are zero.
    #[must_use]
    pub fn to_ndd(&self) -> Vec<u8> {
        let mut out = Vec::with_capacity(NDD_SIZE);
        for b in self.lba_blocks() {
            out.extend_from_slice(b);
        }
        out
    }

    /// The whole disk in LBA order; what code discovery reads.
    #[must_use]
    pub fn lba_order(&self) -> Vec<u8> {
        self.to_ndd()
    }

    /// The ROM area LBAs of this disk.
    #[must_use]
    pub fn rom_lba_range(&self) -> Range<u32> {
        rom_lba_range(self.disk_type)
    }

    /// The RAM area LBAs of this disk.
    #[must_use]
    pub fn ram_lba_range(&self) -> Range<u32> {
        ram_lba_range(self.disk_type)
    }

    /// The IPL load address and block count from the system area.
    #[must_use]
    pub fn load_info(&self) -> LoadInfo {
        let s = &self.system;
        LoadInfo {
            load_addr: u32::from_be_bytes([s[0x1C], s[0x1D], s[0x1E], s[0x1F]]),
            load_blocks: u16::from_be_bytes([s[6], s[7]]),
        }
    }
}
