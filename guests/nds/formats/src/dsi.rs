//! The DSi extended cartridge header at `0x200-0x3FF` and the DSi fields in
//! `0x000-0x1FF`, present when the unit code at `0x12` has bit 1 set.

use crate::bytes::{u16_at, u32_at};
use crate::error::{Error, Result};
use crate::header::Table;

/// Length of the extended header block.
pub const DSI_HEADER_LEN: usize = 0x1000;

const ENTROPY_SAMPLE: usize = 0x4000;
const ENTROPY_MIN: usize = 0x400;
const ENTROPY_RANDOM: f64 = 7.5;

fn entropy(bytes: &[u8]) -> f64 {
    let mut count = [0u32; 256];
    for b in bytes {
        count[*b as usize] += 1;
    }
    let n = bytes.len() as f64;
    count
        .iter()
        .filter(|c| **c != 0)
        .map(|c| {
            let p = f64::from(*c) / n;
            -p * p.log2()
        })
        .sum()
}

/// Where one of the DSi binaries sits in the image and in memory.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct DsiBinary {
    /// Offset of the binary in the image; zero when absent.
    pub rom_offset: u32,
    /// The address the binary loads to.
    pub ram: u32,
    /// Size of the binary in the image.
    pub size: u32,
}

/// The title ID at `0x230`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct TitleId(pub u64);

impl TitleId {
    /// The game code spelled backwards (`0x230`), as the four bytes in
    /// memory order.
    #[must_use]
    pub fn emagcode(&self) -> [u8; 4] {
        let b = self.0.to_le_bytes();
        [b[0], b[1], b[2], b[3]]
    }

    /// The file type byte at `0x234`: 0 cartridge, 4 DSiWare, 5 system fun
    /// tools, 0x15 system base tools, 0x17 system menu.
    #[must_use]
    pub fn file_type(&self) -> u8 {
        self.0.to_le_bytes()[4]
    }

    /// The byte at `0x236`, 3 for the DSi.
    #[must_use]
    pub fn platform(&self) -> u8 {
        self.0.to_le_bytes()[6]
    }
}

/// The DSi fields of a header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DsiHeader {
    /// The unit code at `0x12`: 2 for DSi-enhanced, 3 for DSi-exclusive.
    pub unit_code: u8,
    /// The flags at `0x1C`.
    pub flags: u8,
    /// The permit jump byte at `0x1D`.
    pub permit_jump: u8,
    /// The ARM9 parameters table offset at `0x88`.
    pub arm9_param_table: u32,
    /// The ARM7 parameters table offset at `0x8C`.
    pub arm7_param_table: u32,
    /// The NTR ROM region end in units of `0x80000`, at `0x90`.
    pub ntr_region_end: u16,
    /// The TWL ROM region start in units of `0x80000`, at `0x92`.
    pub twl_region_start: u16,
    /// The global MBK1 to MBK5 settings at `0x180`.
    pub mbk_slots: [u32; 5],
    /// The local MBK6 to MBK8 settings for the ARM9 at `0x194`.
    pub mbk_arm9: [u32; 3],
    /// The local MBK6 to MBK8 settings for the ARM7 at `0x1A0`.
    pub mbk_arm7: [u32; 3],
    /// The global MBK9 setting, the three bytes at `0x1AC`.
    pub mbk9: u32,
    /// The global WRAMCNT setting at `0x1AF`.
    pub wramcnt: u8,
    /// The region flags at `0x1B0`.
    pub region: u32,
    /// The access control bits at `0x1B4`.
    pub access: u32,
    /// The ARM7 SCFG_EXT7 setting at `0x1B8`.
    pub scfg_ext7: u32,
    /// The flags at `0x1BF`.
    pub flags2: u8,
    /// The ARM9i binary.
    pub arm9i: DsiBinary,
    /// The ARM7i binary.
    pub arm7i: DsiBinary,
    /// The SD/MMC device list address at `0x1D4`.
    pub sd_device_list: u32,
    /// The digest NTR region.
    pub digest_ntr: Table,
    /// The digest TWL region.
    pub digest_twl: Table,
    /// The digest sector hash table.
    pub digest_sectors: Table,
    /// The digest block hash table.
    pub digest_blocks: Table,
    /// Bytes per digest sector, at `0x200`.
    pub digest_sector_size: u32,
    /// Sectors per digest block, at `0x204`.
    pub digest_block_sectors: u32,
    /// The icon and title size at `0x208`.
    pub icon_size: u32,
    /// The shared2 file sizes in 32 KiB units: `0x20C`, `0x20D`, `0x214` to
    /// `0x217`.
    pub shared2: [u8; 6],
    /// The EULA version at `0x20E`.
    pub eula_version: u8,
    /// The use ratings byte at `0x20F`.
    pub use_ratings: u8,
    /// The total used ROM size including the DSi area at `0x210`.
    pub total_size: u32,
    /// The ARM9i parameters table offset at `0x218`.
    pub arm9i_param_table: u32,
    /// The ARM7i parameters table offset at `0x21C`.
    pub arm7i_param_table: u32,
    /// Modcrypt area 1.
    pub modcrypt1: Table,
    /// Modcrypt area 2; zero when absent.
    pub modcrypt2: Table,
    /// The title ID.
    pub title_id: TitleId,
    /// The size of `public.sav` at `0x238`.
    pub public_sav_size: u32,
    /// The size of `private.sav` at `0x23C`.
    pub private_sav_size: u32,
    /// The parental control age ratings at `0x2F0`.
    pub ratings: [u8; 16],
}

impl DsiHeader {
    /// Whether the title has a TWL-exclusive region (`0x1C` bit 0).
    #[must_use]
    pub fn twl_exclusive(&self) -> bool {
        self.flags & 1 != 0
    }

    /// Whether the ARM9i and ARM7i binaries are modcrypted (`0x1C` bit 1).
    #[must_use]
    pub fn modcrypted(&self) -> bool {
        self.flags & 2 != 0
    }

    /// Whether modcrypt uses the debug key (`0x1C` bit 2).
    #[must_use]
    pub fn modcrypt_debug_key(&self) -> bool {
        self.flags & 4 != 0
    }

    /// Whether the touchscreen controller starts in DSi mode (`0x1BF` bit 0).
    #[must_use]
    pub fn tsc_dsi_mode(&self) -> bool {
        self.flags2 & 1 != 0
    }

    /// Whether the title requires the EULA (`0x1BF` bit 1).
    #[must_use]
    pub fn requires_eula(&self) -> bool {
        self.flags2 & 2 != 0
    }

    /// Whether the title uses a custom `banner.sav` icon (`0x1BF` bit 2).
    #[must_use]
    pub fn custom_icon(&self) -> bool {
        self.flags2 & 4 != 0
    }

    /// Whether the title runs only in DSi mode (unit code 3).
    #[must_use]
    pub fn dsi_exclusive(&self) -> bool {
        self.unit_code & 3 == 3
    }

    /// Whether the modcrypt areas of `rom` hold encrypted bytes: the header
    /// sets the modcrypt flag and an area of at least 1 KiB has the byte
    /// entropy of random data, which code, tables and zero fill never do.
    /// relift reads decrypted images only; a caller refuses an image for
    /// which this is true.
    ///
    /// coverage: nds/dsi cartridge.modcrypt.decrypt
    #[must_use]
    pub fn looks_encrypted(&self, rom: &[u8]) -> bool {
        self.modcrypted()
            && [self.modcrypt1, self.modcrypt2].iter().any(|t| {
                let start = t.offset as usize;
                let len = (t.size as usize).min(ENTROPY_SAMPLE);
                rom.get(start..start.saturating_add(len))
                    .is_some_and(|area| {
                        area.len() >= ENTROPY_MIN && entropy(area) >= ENTROPY_RANDOM
                    })
            })
    }

    /// Decode the DSi fields of `rom`. `Ok(None)` when the unit code at
    /// `0x12` has bit 1 clear, so the image is a plain NDS image.
    ///
    /// # Errors
    ///
    /// The image ends before the unit code, or the unit code marks a DSi
    /// image that ends before `0x1000`.
    ///
    /// coverage: nds/dsi cartridge.hdr.extended cartridge.hdr.unitcode cartridge.hdr.flags cartridge.hdr.permitjump cartridge.hdr.paramtable cartridge.hdr.ntrregion cartridge.hdr.mbk15 cartridge.hdr.mbk68.arm9 cartridge.hdr.mbk68.arm7 cartridge.hdr.mbk9 cartridge.hdr.wramcnt cartridge.hdr.region cartridge.hdr.access cartridge.hdr.scfg cartridge.hdr.flags2 cartridge.hdr.arm9i cartridge.hdr.arm7i cartridge.hdr.sdlist cartridge.hdr.digest cartridge.hdr.iconsize cartridge.hdr.shared2 cartridge.hdr.eula cartridge.hdr.totalsize cartridge.hdr.arm9iparam cartridge.hdr.modcrypt cartridge.hdr.titleid cartridge.hdr.savesize cartridge.hdr.ratings
    pub fn parse(rom: &[u8]) -> Result<Option<DsiHeader>> {
        let Some(unit_code) = rom.get(0x12).copied() else {
            return Err(Error::TooShort(rom.len()));
        };
        if unit_code & 2 == 0 {
            return Ok(None);
        }
        if rom.len() < DSI_HEADER_LEN {
            return Err(Error::Range {
                what: "DSi header",
                offset: 0,
                len: DSI_HEADER_LEN as u64,
                file_len: rom.len(),
            });
        }
        let mbk9 = u32::from_le_bytes([rom[0x1AC], rom[0x1AD], rom[0x1AE], 0]);
        let mut ratings = [0u8; 16];
        ratings.copy_from_slice(&rom[0x2F0..0x300]);
        Ok(Some(DsiHeader {
            unit_code,
            flags: rom[0x1C],
            permit_jump: rom[0x1D],
            arm9_param_table: word(rom, 0x88),
            arm7_param_table: word(rom, 0x8C),
            ntr_region_end: u16_at(rom, 0x90).unwrap_or(0),
            twl_region_start: u16_at(rom, 0x92).unwrap_or(0),
            mbk_slots: words(rom, 0x180),
            mbk_arm9: words(rom, 0x194),
            mbk_arm7: words(rom, 0x1A0),
            mbk9,
            wramcnt: rom[0x1AF],
            region: word(rom, 0x1B0),
            access: word(rom, 0x1B4),
            scfg_ext7: word(rom, 0x1B8),
            flags2: rom[0x1BF],
            arm9i: binary(rom, 0x1C0, 0x1C8, 0x1CC),
            arm7i: binary(rom, 0x1D0, 0x1D8, 0x1DC),
            sd_device_list: word(rom, 0x1D4),
            digest_ntr: table(rom, 0x1E0),
            digest_twl: table(rom, 0x1E8),
            digest_sectors: table(rom, 0x1F0),
            digest_blocks: table(rom, 0x1F8),
            digest_sector_size: word(rom, 0x200),
            digest_block_sectors: word(rom, 0x204),
            icon_size: word(rom, 0x208),
            shared2: [
                rom[0x20C], rom[0x20D], rom[0x214], rom[0x215], rom[0x216], rom[0x217],
            ],
            eula_version: rom[0x20E],
            use_ratings: rom[0x20F],
            total_size: word(rom, 0x210),
            arm9i_param_table: word(rom, 0x218),
            arm7i_param_table: word(rom, 0x21C),
            modcrypt1: table(rom, 0x220),
            modcrypt2: table(rom, 0x228),
            title_id: TitleId(u64::from(word(rom, 0x230)) | (u64::from(word(rom, 0x234)) << 32)),
            public_sav_size: word(rom, 0x238),
            private_sav_size: word(rom, 0x23C),
            ratings,
        }))
    }
}

fn word(rom: &[u8], at: usize) -> u32 {
    u32_at(rom, at).unwrap_or(0)
}

fn words<const N: usize>(rom: &[u8], at: usize) -> [u32; N] {
    let mut out = [0u32; N];
    for (i, w) in out.iter_mut().enumerate() {
        *w = word(rom, at + 4 * i);
    }
    out
}

fn table(rom: &[u8], at: usize) -> Table {
    Table {
        offset: word(rom, at),
        size: word(rom, at + 4),
    }
}

fn binary(rom: &[u8], offset: usize, ram: usize, size: usize) -> DsiBinary {
    DsiBinary {
        rom_offset: word(rom, offset),
        ram: word(rom, ram),
        size: word(rom, size),
    }
}
