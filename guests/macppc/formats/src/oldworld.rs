//! Old World PowerPC Macintosh ROM images (the 4 MB ROM chip of the Macs
//! before the iMac), identified only: relift never ships, patches or runs
//! one, and a user supplies their own dump.
//!
//! The image starts with the 68k ROM header: the checksum word at 0, the
//! machine number and ROM version at 8 and 9 (`$077D` on every PowerPC
//! ROM), four byte-lane checksums at `$30` and the 68k ROM's size at `$40`.
//! The 32-bit checksum is the sum of the big-endian 16-bit words from 4 to
//! the end of the 68k ROM; the lanes sum every fourth byte with bytes 0-3
//! and `$30`-`$3F` left out. The PowerPC part has a ConfigInfo structure on
//! a `$100` boundary whose first 40 bytes are eight byte-lane sums and a
//! 64-bit sum of the whole image with those 40 bytes read as zero.

use crate::be;
use crate::error::{Error, Result};

/// The machine number and ROM version word of PowerPC ROMs.
pub const PPC_ROM_VERSION: u16 = 0x077D;
/// The size of an Old World PowerPC ROM.
pub const ROM_SIZE: usize = 0x40_0000;
/// The bytes of the 68k header that are read.
pub const HEADER_LEN: usize = 0x50;
/// The bytes of ConfigInfo that hold its checksums.
pub const CONFIGINFO_SUMS_LEN: usize = 40;

/// The PowerPC part's ConfigInfo: where the ROM's pieces are, relative to
/// the structure itself.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ConfigInfo {
    /// Its offset in the image.
    pub offset: usize,
    /// `ROMImageBaseOffset`: the image start relative to ConfigInfo.
    pub rom_image_base_offset: i32,
    /// `ROMImageSize`.
    pub rom_image_size: u32,
    /// `ROMImageVersion`.
    pub rom_image_version: u32,
    /// `Mac68KROMOffset` and `Mac68KROMSize`.
    pub mac68k_rom: (i32, u32),
    /// `ExceptionTableOffset` and size.
    pub exception_table: (i32, u32),
    /// `HWInitCodeOffset` and size.
    pub hw_init_code: (i32, u32),
    /// `KernelCodeOffset` and size: the nanokernel.
    pub kernel_code: (i32, u32),
    /// `EmulatorCodeOffset` and size: the 68k emulator, which relift
    /// replaces by lifting 68k code ahead of time.
    pub emulator_code: (i32, u32),
    /// `OpcodeTableOffset` and size.
    pub opcode_table: (i32, u32),
    /// `BootstrapVersion`: 16 bytes of text.
    pub bootstrap_version: String,
}

/// What an Old World ROM image says about itself.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct OldWorldRom {
    /// The image size.
    pub size: usize,
    /// Whether it is 4 MB.
    pub size_ok: bool,
    /// The stored 32-bit checksum at 0.
    pub checksum: u32,
    /// The checksum computed over the 68k ROM.
    pub computed_checksum: u32,
    /// The stored byte-lane checksums at `$30`.
    pub lane_checksums: [u32; 4],
    /// The lanes computed over the 68k ROM.
    pub computed_lanes: [u32; 4],
    /// The reset PC at 4.
    pub reset_pc: u32,
    /// The machine number and ROM version word at 8.
    pub version: u16,
    /// `ROMRelease` at `$12`.
    pub release: u16,
    /// The 68k ROM size at `$40`.
    pub mac68k_size: u32,
    /// The end of the range the 68k checksums cover.
    pub checksum_end: usize,
    /// The ConfigInfo structures whose checksums match, in order.
    pub configinfo: Vec<ConfigInfo>,
}

impl OldWorldRom {
    /// Whether `b` looks like an Old World PowerPC ROM image.
    pub fn detect(b: &[u8]) -> bool {
        b.len() >= HEADER_LEN && be::u16(b, 8, "").ok() == Some(PPC_ROM_VERSION)
    }

    /// Whether the stored 68k checksum and lanes match the computed ones.
    pub fn checksum_ok(&self) -> bool {
        self.checksum == self.computed_checksum && self.lane_checksums == self.computed_lanes
    }

    /// Identify `b`.
    ///
    /// # Errors
    ///
    /// The image is shorter than the header or its version word is not
    /// `$077D`.
    pub fn parse(b: &[u8]) -> Result<OldWorldRom> {
        if b.is_empty() {
            return Err(Error::Empty);
        }
        be::slice(b, 0, HEADER_LEN, "ROM header")?;
        let version = be::u16(b, 8, "ROM version")?;
        if version != PPC_ROM_VERSION {
            return Err(Error::Unsupported(format!(
                "ROM version word {version:#06x}, not a PowerPC ROM ($077D)"
            )));
        }
        let mac68k_size = be::u32(b, 0x40, "RomSize")?;
        let checksum_end = match mac68k_size as usize {
            n if n > HEADER_LEN && n <= b.len() => n,
            _ => b.len(),
        };
        let mut lanes = [0u32; 4];
        for (i, &c) in b[..checksum_end].iter().enumerate() {
            if i < 4 || (0x30..0x40).contains(&i) {
                continue;
            }
            lanes[i % 4] = lanes[i % 4].wrapping_add(u32::from(c));
        }
        let computed_checksum = b[4..checksum_end]
            .chunks(2)
            .map(|w| u32::from(w[0]) << 8 | u32::from(*w.get(1).unwrap_or(&0)))
            .fold(0u32, u32::wrapping_add);
        let mut lane_checksums = [0u32; 4];
        for (i, l) in lane_checksums.iter_mut().enumerate() {
            *l = be::u32(b, 0x30 + 4 * i, "CheckSum lanes")?;
        }
        Ok(OldWorldRom {
            size: b.len(),
            size_ok: b.len() == ROM_SIZE,
            checksum: be::u32(b, 0, "CheckSum")?,
            computed_checksum,
            lane_checksums,
            computed_lanes: lanes,
            reset_pc: be::u32(b, 4, "ResetPC")?,
            version,
            release: be::u16(b, 0x12, "ROMRelease")?,
            mac68k_size,
            checksum_end,
            configinfo: find_configinfo(b)?,
        })
    }
}

/// The eight byte-lane sums and the 64-bit word sum of `b` as ConfigInfo
/// stores them, with the 40 bytes at `skip` read as zero.
pub fn configinfo_sums(b: &[u8], skip: usize) -> [u8; CONFIGINFO_SUMS_LEN] {
    let mut lanes = [0u64; 8];
    for (i, &c) in b.iter().enumerate() {
        lanes[i % 8] += u64::from(c);
    }
    sums_from_lanes(&lanes, b, skip)
}

fn sums_from_lanes(lanes: &[u64; 8], b: &[u8], skip: usize) -> [u8; CONFIGINFO_SUMS_LEN] {
    let mut z = *lanes;
    for j in skip..(skip + CONFIGINFO_SUMS_LEN).min(b.len()) {
        z[j % 8] -= u64::from(b[j]);
    }
    let mut out = [0u8; CONFIGINFO_SUMS_LEN];
    let mut sum64: u64 = 0;
    for (k, lane) in z.iter().enumerate() {
        out[k * 4..k * 4 + 4].copy_from_slice(&(*lane as u32).to_be_bytes());
        sum64 = sum64.wrapping_add(lane.wrapping_shl(8 * (7 - k as u32)));
    }
    out[32..].copy_from_slice(&sum64.to_be_bytes());
    out
}

fn find_configinfo(b: &[u8]) -> Result<Vec<ConfigInfo>> {
    let mut lanes = [0u64; 8];
    for (i, &c) in b.iter().enumerate() {
        lanes[i % 8] += u64::from(c);
    }
    let mut out = Vec::new();
    let mut at = 0;
    while at + 0x74 <= b.len() {
        if b[at..at + CONFIGINFO_SUMS_LEN] == sums_from_lanes(&lanes, b, at) {
            let i = |o: usize| be::u32(b, at + o, "ConfigInfo").map(|v| v as i32);
            let u = |o: usize| be::u32(b, at + o, "ConfigInfo");
            out.push(ConfigInfo {
                offset: at,
                rom_image_base_offset: i(40)?,
                rom_image_size: u(44)?,
                rom_image_version: u(48)?,
                mac68k_rom: (i(52)?, u(56)?),
                exception_table: (i(60)?, u(64)?),
                hw_init_code: (i(68)?, u(72)?),
                kernel_code: (i(76)?, u(80)?),
                emulator_code: (i(84)?, u(88)?),
                opcode_table: (i(92)?, u(96)?),
                bootstrap_version: be::padded(be::slice(b, at + 100, 16, "BootstrapVersion")?),
            });
        }
        at += 0x100;
    }
    Ok(out)
}
