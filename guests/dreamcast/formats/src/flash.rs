//! The 128 KiB system flash: reader for a user's image and generator of
//! relift's own default image.
//!
//! Public sources, all facts about the layout and none of them a dump:
//! KallistiOS `dc/flashrom.h` and `flashrom.c` (BSD: the five partition
//! ids and sizes, the block id and CRC offset, the system configuration
//! block, the region codes read from partition 0, the bitmap scan), and
//! Marcus Comstedt's flash page at `mc.pp.se/dc/flashmem.html` (the header
//! block, the bitmap rule, strictly sequential allocation, the CRC over
//! the first 62 bytes). The partition offsets inside the 128 KiB are the
//! ones the boot ROM's flash-info call reports: partition 4 at `0`,
//! partition 3 at `0x10000`, partition 1 at `0x18000`, partition 0 at
//! `0x1A000` and partition 2 at `0x1C000`.
//!
//! Layout of a block allocated partition (2, 3 and 4): 64-byte blocks;
//! block 0 is the header (`KATANA_FLASH____`, the partition number, the
//! version, then `0xFF`); the last `size / 32768` rounded up blocks are
//! the bitmap, one bit per block (MSB first) where `1` is free and `0`
//! allocated, and allocation is strictly sequential from block 1; every
//! other block holds a 16-bit logical block id, 60 payload bytes and a
//! CRC-16 (little endian at offset 62). The newest block with an id and a
//! good CRC is the block's contents.

use crate::error::{Error, Result};

/// The size of the flash in bytes: 128 KiB.
pub const FLASH_LEN: usize = 0x2_0000;

/// The size of one flash block in bytes.
pub const BLOCK_LEN: usize = 64;

/// The offset of the CRC inside a block.
pub const CRC_OFFSET: usize = 62;

/// The bytes of payload in a block after the 2-byte logical id.
pub const PAYLOAD_LEN: usize = 60;

/// The magic cookie at the start of a block allocated partition.
pub const MAGIC: &[u8; 16] = b"KATANA_FLASH____";

/// The logical block id of the system configuration block in partition 2.
pub const SYSCFG_BLOCK: u16 = 5;

/// A flash partition: its number, offset and size in the 128 KiB image.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PartitionSpec {
    /// The partition number, 0 to 4.
    pub id: u8,
    /// The byte offset in the flash image.
    pub offset: usize,
    /// The size in bytes.
    pub size: usize,
}

/// The five partitions: factory settings (0, read-only, 8 KiB), reserved
/// zeroes (1, 8 KiB), block allocated 16 KiB (2, holds the system
/// configuration), game settings (3, 32 KiB) and block allocated 64 KiB
/// (4).
pub const PARTITIONS: [PartitionSpec; 5] = [
    PartitionSpec {
        id: 0,
        offset: 0x1A000,
        size: 0x2000,
    },
    PartitionSpec {
        id: 1,
        offset: 0x18000,
        size: 0x2000,
    },
    PartitionSpec {
        id: 2,
        offset: 0x1C000,
        size: 0x4000,
    },
    PartitionSpec {
        id: 3,
        offset: 0x10000,
        size: 0x8000,
    },
    PartitionSpec {
        id: 4,
        offset: 0,
        size: 0x10000,
    },
];

/// The console region a flash image is set to.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Region {
    /// Japan: factory code `00000`.
    Japan,
    /// The US and Canada: factory code `00110`.
    Usa,
    /// Europe: factory code `00211`.
    Europe,
    /// A code the public sources do not list.
    Unknown,
}

impl Region {
    /// The 5-character factory code at the start of partition 0 (KallistiOS
    /// `flashrom_get_region`); `None` for [`Region::Unknown`].
    pub fn code(self) -> Option<[u8; 5]> {
        match self {
            Region::Japan => Some(*b"00000"),
            Region::Usa => Some(*b"00110"),
            Region::Europe => Some(*b"00211"),
            Region::Unknown => None,
        }
    }

    /// The region of a factory code.
    pub fn from_code(code: &[u8]) -> Region {
        match code {
            b"00000" => Region::Japan,
            b"00110" => Region::Usa,
            b"00211" => Region::Europe,
            _ => Region::Unknown,
        }
    }
}

/// The language of the system menu (KallistiOS `FLASHROM_LANG_*`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Language {
    /// Japanese, 0.
    Japanese,
    /// English, 1.
    English,
    /// German, 2.
    German,
    /// French, 3.
    French,
    /// Spanish, 4.
    Spanish,
    /// Italian, 5.
    Italian,
}

impl Language {
    /// The code stored in the system configuration block.
    pub fn code(self) -> u8 {
        match self {
            Language::Japanese => 0,
            Language::English => 1,
            Language::German => 2,
            Language::French => 3,
            Language::Spanish => 4,
            Language::Italian => 5,
        }
    }

    /// The language of a stored code, if it is one of the six.
    pub fn from_code(code: u8) -> Option<Language> {
        match code {
            0 => Some(Language::Japanese),
            1 => Some(Language::English),
            2 => Some(Language::German),
            3 => Some(Language::French),
            4 => Some(Language::Spanish),
            5 => Some(Language::Italian),
            _ => None,
        }
    }
}

/// The system configuration block (partition 2, logical block 5), as
/// KallistiOS lays it out.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SysCfg {
    /// Seconds since 1950-01-01 of the last time the clock was set, as
    /// stored (little endian).
    pub clock_set: u32,
    /// The language code as stored; see [`Language::from_code`].
    pub language: u8,
    /// Stereo output; the stored mono byte is `1` for mono.
    pub stereo: bool,
    /// The disc starts by itself; the stored byte is `1` when it does not.
    pub autostart: bool,
}

/// What a generated default flash is built from. Every field is the
/// user's choice in the project's settings; nothing else varies.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Settings {
    /// The region, from the user's choice. [`Region::Unknown`] is refused.
    pub region: Region,
    /// The menu language, from the user's choice.
    pub language: Language,
    /// Stereo output.
    pub stereo: bool,
    /// Start the disc without the menu.
    pub autostart: bool,
}

impl Settings {
    /// The settings a project starts with for `region`: relift's own rule,
    /// Japanese for Japan and English elsewhere, stereo, autostart on.
    pub fn for_region(region: Region) -> Settings {
        Settings {
            region,
            language: if region == Region::Japan {
                Language::Japanese
            } else {
                Language::English
            },
            stereo: true,
            autostart: true,
        }
    }
}

/// What the reader found in one block allocated partition.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PartitionInfo {
    /// The partition number.
    pub id: u8,
    /// The version byte of the header block.
    pub version: u8,
    /// The number of allocated blocks, counted from block 1.
    pub allocated: usize,
    /// The number of allocated blocks with a good CRC.
    pub valid: usize,
}

/// A flash image that passed the structure check.
#[derive(Clone, Debug)]
pub struct Flash<'a> {
    image: &'a [u8],
    /// The 5 characters at the start of partition 0.
    pub region_code: [u8; 5],
    /// The region the code names, if it is a listed one.
    pub region: Region,
    /// Partitions 2, 3 and 4 as found.
    pub partitions: Vec<PartitionInfo>,
    /// The system configuration block, when the image has a valid one.
    pub syscfg: Option<SysCfg>,
}

/// The CRC of a block: CRC-16 with polynomial 0x1021, MSB first, start
/// value `0xFFFF`, final XOR `0xFFFF`, over the first 62 bytes (KallistiOS
/// `flashrom_calc_crc`).
pub fn crc16(data: &[u8]) -> u16 {
    let mut crc = 0xFFFFu16;
    for byte in data {
        crc ^= u16::from(*byte) << 8;
        for _ in 0..8 {
            crc = if crc & 0x8000 != 0 {
                (crc << 1) ^ 0x1021
            } else {
                crc << 1
            };
        }
    }
    crc ^ 0xFFFF
}

/// Build one block: the logical id, up to 60 payload bytes (the rest is
/// `0xFF`) and the CRC.
///
/// # Errors
///
/// The payload is longer than [`PAYLOAD_LEN`].
pub fn block(id: u16, payload: &[u8]) -> Result<[u8; BLOCK_LEN]> {
    if payload.len() > PAYLOAD_LEN {
        return Err(Error::FlashBlock(payload.len()));
    }
    let mut b = [0xFFu8; BLOCK_LEN];
    b[..2].copy_from_slice(&id.to_le_bytes());
    b[2..2 + payload.len()].copy_from_slice(payload);
    let crc = crc16(&b[..CRC_OFFSET]);
    b[CRC_OFFSET..].copy_from_slice(&crc.to_le_bytes());
    Ok(b)
}

fn spec(id: u8) -> Option<&'static PartitionSpec> {
    PARTITIONS.iter().find(|p| p.id == id)
}

fn bitmap_len(size: usize) -> usize {
    size.div_ceil(32768) * BLOCK_LEN
}

/// Build the bytes of a block allocated partition `id` (2, 3 or 4) with
/// `blocks` allocated in order from block 1; the rest is erased (`0xFF`).
///
/// # Errors
///
/// `id` is not a block allocated partition, or the blocks do not fit.
pub fn partition(id: u8, version: u8, blocks: &[[u8; BLOCK_LEN]]) -> Result<Vec<u8>> {
    let size = match spec(id) {
        Some(p) if id >= 2 => p.size,
        _ => return Err(Error::FlashPartition(id, "not a block allocated partition")),
    };
    let bitmap = bitmap_len(size);
    let user = size / BLOCK_LEN - 1 - bitmap / BLOCK_LEN;
    if blocks.len() > user {
        return Err(Error::FlashPartition(
            id,
            "more blocks than the partition holds",
        ));
    }
    let mut out = vec![0xFFu8; size];
    out[..16].copy_from_slice(MAGIC);
    out[16] = id;
    out[17] = version;
    for (n, b) in blocks.iter().enumerate() {
        let at = (n + 1) * BLOCK_LEN;
        out[at..at + BLOCK_LEN].copy_from_slice(b);
    }
    let map = &mut out[size - bitmap..];
    for n in 0..blocks.len() {
        map[n / 8] &= !(0x80 >> (n % 8));
    }
    Ok(out)
}

/// Assemble a flash image from the bytes of each partition; partitions not
/// named stay erased.
///
/// # Errors
///
/// A partition id is not 0 to 4, or its bytes are not the partition's size.
pub fn assemble(parts: &[(u8, Vec<u8>)]) -> Result<Vec<u8>> {
    let mut flash = vec![0xFFu8; FLASH_LEN];
    for (id, bytes) in parts {
        let p = spec(*id).ok_or(Error::FlashPartition(*id, "no such partition"))?;
        if bytes.len() != p.size {
            return Err(Error::FlashPartition(*id, "wrong partition size"));
        }
        flash[p.offset..p.offset + p.size].copy_from_slice(bytes);
    }
    Ok(flash)
}

/// The payload of the system configuration block for `s` (KallistiOS
/// `syscfg_t`): clock-set time, unknown byte, language, mono, autostart.
fn syscfg_payload(s: &Settings) -> [u8; 12] {
    let mut p = [0xFFu8; 12];
    p[..4].copy_from_slice(&0u32.to_le_bytes());
    p[5] = s.language.code();
    p[6] = u8::from(!s.stereo);
    p[7] = u8::from(!s.autostart);
    p
}

/// Generate relift's own default flash image for `settings`. Nothing in it
/// comes from a dump or from another emulator; each field has a rule:
///
/// - Partition 0 (factory): the first five bytes are the region code the
///   user chose, from the public code table in [`Region::code`]; the rest
///   is left erased (`0xFF`), because no public source gives any other
///   field and nothing relift runs reads one. A console serial or other
///   factory identity is never made up. If a lifted boot ROM turns out to
///   read more, the stop report names the offset.
/// - Partition 1: all zeroes, as the public flash description says.
/// - Partitions 2, 3 and 4: header block with the magic, the partition
///   number and version 0 (the version KallistiOS's reader accepts), the
///   reserved bytes `0xFF`; every block not written below erased with its
///   bitmap bit free. Partitions 3 and 4 hold no blocks.
/// - Partition 2 holds the system configuration (block id 5) in
///   physical blocks 1 and 2, the same block twice: the sequential rule
///   makes block 1 the first to allocate, and KallistiOS's reader starts
///   its scan at block 2. Its date is 0 (no time set; the host clock is separate), its
///   language, mono and autostart bytes come from the user's settings
///   (mono byte `1` means mono, autostart byte `1` means off) and its
///   unknown bytes stay erased.
///
/// # Errors
///
/// `settings.region` is [`Region::Unknown`].
pub fn generate(settings: &Settings) -> Result<Vec<u8>> {
    let code = settings
        .region
        .code()
        .ok_or(Error::FlashPartition(0, "region has no factory code"))?;
    let mut p0 = vec![0xFFu8; spec(0).map_or(0, |p| p.size)];
    p0[..5].copy_from_slice(&code);
    let p1 = vec![0u8; spec(1).map_or(0, |p| p.size)];
    let cfg = block(SYSCFG_BLOCK, &syscfg_payload(settings))?;
    assemble(&[
        (0, p0),
        (1, p1),
        (2, partition(2, 0, &[cfg, cfg])?),
        (3, partition(3, 0, &[])?),
        (4, partition(4, 0, &[])?),
    ])
}

impl<'a> Flash<'a> {
    /// Check and read a flash image.
    ///
    /// # Errors
    ///
    /// The image is not [`FLASH_LEN`] bytes, or one of the partitions 2, 3
    /// and 4 lacks the magic, carries another partition number or an
    /// unknown version (0 and 1 are accepted).
    pub fn parse(image: &'a [u8]) -> Result<Flash<'a>> {
        if image.len() != FLASH_LEN {
            return Err(Error::FlashSize(image.len()));
        }
        let p0 = &PARTITIONS[0];
        let mut region_code = [0u8; 5];
        region_code.copy_from_slice(&image[p0.offset..p0.offset + 5]);
        let mut flash = Flash {
            image,
            region_code,
            region: Region::from_code(&region_code),
            partitions: Vec::new(),
            syscfg: None,
        };
        for p in PARTITIONS.iter().filter(|p| p.id >= 2) {
            let bytes = &image[p.offset..p.offset + p.size];
            if &bytes[..16] != MAGIC {
                return Err(Error::FlashPartition(p.id, "no magic cookie"));
            }
            if bytes[16] != p.id {
                return Err(Error::FlashPartition(p.id, "wrong partition number"));
            }
            if bytes[17] > 1 {
                return Err(Error::FlashPartition(p.id, "unknown version"));
            }
            let allocated = allocated(bytes, p.size);
            let valid = (1..=allocated)
                .filter(|n| block_ok(&bytes[n * BLOCK_LEN..(n + 1) * BLOCK_LEN]))
                .count();
            flash.partitions.push(PartitionInfo {
                id: p.id,
                version: bytes[17],
                allocated,
                valid,
            });
        }
        flash.syscfg = flash.block(2, SYSCFG_BLOCK).map(|b| SysCfg {
            clock_set: u32::from_le_bytes([b[2], b[3], b[4], b[5]]),
            language: b[7],
            stereo: b[8] != 1,
            autostart: b[9] != 1,
        });
        Ok(flash)
    }

    /// The newest allocated block of partition `part` (2 to 4) with the
    /// logical id `id` and a good CRC.
    pub fn block(&self, part: u8, id: u16) -> Option<&'a [u8]> {
        let p = spec(part).filter(|p| p.id >= 2)?;
        let bytes = &self.image[p.offset..p.offset + p.size];
        (1..=allocated(bytes, p.size)).rev().find_map(|n| {
            let b = &bytes[n * BLOCK_LEN..(n + 1) * BLOCK_LEN];
            (u16::from_le_bytes([b[0], b[1]]) == id && block_ok(b)).then_some(b)
        })
    }
}

fn allocated(partition: &[u8], size: usize) -> usize {
    let bitmap = bitmap_len(size);
    let user = size / BLOCK_LEN - 1 - bitmap / BLOCK_LEN;
    let map = &partition[size - bitmap..];
    (0..user)
        .position(|n| map[n / 8] & (0x80 >> (n % 8)) != 0)
        .unwrap_or(user)
}

fn block_ok(b: &[u8]) -> bool {
    crc16(&b[..CRC_OFFSET]).to_le_bytes() == [b[CRC_OFFSET], b[CRC_OFFSET + 1]]
}
