//! The cartridge footer (the last 16 bytes of the image) and where the image
//! sits on the cartridge bus.
//!
//! The image ends at the top of the cartridge address space: its last byte
//! is the last byte of bank 0xFF of the linear ROM window, and the far jump
//! at the start of the footer is what the CPU runs from its reset address
//! `FFFF:0000` once the boot ROM hands over.

use crate::error::{Error, Result};

/// Length of the footer.
pub const LEN: usize = 16;
/// Size of one ROM bank.
pub const BANK: usize = 0x1_0000;
/// The most the bank registers reach (256 banks).
pub const MAX: usize = 256 * BANK;
/// The opcode of the far jump the footer starts with.
pub const JMPF: u8 = 0xEA;

/// The mapper chip, from the footer's byte `$D`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Mapper {
    /// `0x00`: Bandai 2001 (or the KARNAK, which reads the same).
    Bandai2001,
    /// `0x01`: Bandai 2003, with the GPIO port, the RTC port and 16 MiB banks.
    Bandai2003,
    /// Any other value, attached.
    Other(u8),
}

impl Mapper {
    /// coverage: ws/formats mapper.2001 mapper.2003
    /// The mapper a footer byte names.
    #[must_use]
    pub fn from_byte(b: u8) -> Mapper {
        match b {
            0x00 => Mapper::Bandai2001,
            0x01 => Mapper::Bandai2003,
            o => Mapper::Other(o),
        }
    }

    /// A short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Mapper::Bandai2001 => "2001",
            Mapper::Bandai2003 => "2003",
            Mapper::Other(_) => "unknown",
        }
    }
}

/// The ROM size code at `$A`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct RomSize {
    /// The code byte.
    pub code: u8,
    /// The size it names in bytes; `None` for an unknown code.
    pub bytes: Option<usize>,
}

impl RomSize {
    /// coverage: ws/formats rom.00 rom.01 rom.02 rom.03 rom.04 rom.05 rom.06 rom.07 rom.08 rom.09
    /// The size a code names.
    #[must_use]
    pub fn from_code(code: u8) -> RomSize {
        let kib = match code {
            0x00 => Some(128),
            0x01 => Some(256),
            0x02 => Some(512),
            0x03 => Some(1024),
            0x04 => Some(2048),
            0x05 => Some(3072),
            0x06 => Some(4096),
            0x07 => Some(6144),
            0x08 => Some(8192),
            0x09 => Some(16384),
            _ => None,
        };
        RomSize {
            code,
            bytes: kib.map(|k| k * 1024),
        }
    }
}

/// The save memory the footer's byte `$B` names.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Save {
    /// `0x00`: none.
    None,
    /// Battery-backed SRAM of this many bytes, mapped at `0x10000`.
    Sram(usize),
    /// A serial EEPROM of this many bytes on ports `0xC4` to `0xC8`.
    Eeprom(usize),
    /// Any other value, attached.
    Other(u8),
}

impl Save {
    /// coverage: ws/formats save.00 save.01 save.02 save.03 save.04 save.05 save.10 save.20 save.50
    /// The save a code names.
    #[must_use]
    pub fn from_code(code: u8) -> Save {
        match code {
            0x00 => Save::None,
            0x01 | 0x02 => Save::Sram(32 * 1024),
            0x03 => Save::Sram(128 * 1024),
            0x04 => Save::Sram(256 * 1024),
            0x05 => Save::Sram(512 * 1024),
            0x10 => Save::Eeprom(128),
            0x20 => Save::Eeprom(2048),
            0x50 => Save::Eeprom(1024),
            o => Save::Other(o),
        }
    }

    /// The size in bytes, 0 for none or unknown.
    #[must_use]
    pub fn bytes(self) -> usize {
        match self {
            Save::Sram(n) | Save::Eeprom(n) => n,
            Save::None | Save::Other(_) => 0,
        }
    }
}

/// A decoded footer with where the image sits.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Footer {
    /// The offset of the far jump at `$1`.
    pub entry_offset: u16,
    /// The segment of the far jump at `$3`.
    pub entry_segment: u16,
    /// The maintenance byte at `$5` (bit 7: skip the custom splash).
    pub maintenance: u8,
    /// The publisher id at `$6`.
    pub publisher: u8,
    /// The color byte at `$7`; bit 0 set means the game supports Color mode.
    pub color: bool,
    /// The game id at `$8` (binary-coded decimal).
    pub game_id: u8,
    /// The version byte at `$9` (bit 7: internal EEPROM write protect off).
    pub version: u8,
    /// The ROM size code at `$A`.
    pub rom_size: RomSize,
    /// The save type at `$B`.
    pub save: Save,
    /// The raw save code at `$B`.
    pub save_code: u8,
    /// Bit 0 of `$C`: the game starts in vertical orientation.
    pub vertical: bool,
    /// Bit 2 of `$C`: the cartridge ROM bus is 16 bits wide.
    pub rom_16bit: bool,
    /// Bit 3 of `$C`: one extra wait state per ROM access.
    pub rom_wait: bool,
    /// The raw flags byte at `$C`.
    pub flags: u8,
    /// The mapper at `$D`.
    pub mapper: Mapper,
    /// The board has the S-3511A RTC: ares reads every board whose `$D` is
    /// 1 (the Bandai 2003) as having one.
    pub rtc: bool,
    /// The checksum stored at `$E`.
    pub checksum: u16,
    /// The 16-bit sum of every image byte but the stored checksum.
    pub computed: u16,
    /// The image length in bytes.
    pub len: usize,
}

impl Footer {
    /// coverage: ws/formats footer.jump
    /// coverage: ws/formats footer.maintenance footer.publisher footer.color footer.game_id footer.version footer.rom_size footer.save footer.flags footer.mapper footer.checksum
    /// coverage: ws/formats flags.vertical flags.bus16 flags.wait
    /// Parse an image.
    ///
    /// # Errors
    ///
    /// The image is shorter than a bank, longer than 16 MiB, not whole
    /// banks, or its footer has no far jump.
    pub fn parse(image: &[u8]) -> Result<Footer> {
        let n = image.len();
        if n < BANK {
            return Err(Error::TooShort(n));
        }
        if n > MAX {
            return Err(Error::TooLong(n));
        }
        if !n.is_multiple_of(BANK) {
            return Err(Error::NotBanks(n));
        }
        let f = &image[n - LEN..];
        if f[0] != JMPF {
            return Err(Error::NoJump(f[0]));
        }
        let w = |i: usize| u16::from_le_bytes([f[i], f[i + 1]]);
        Ok(Footer {
            entry_offset: w(1),
            entry_segment: w(3),
            maintenance: f[5],
            publisher: f[6],
            color: f[7] & 1 != 0,
            game_id: f[8],
            version: f[9],
            rom_size: RomSize::from_code(f[10]),
            save: Save::from_code(f[11]),
            save_code: f[11],
            vertical: f[12] & 1 != 0,
            rom_16bit: f[12] & 4 != 0,
            rom_wait: f[12] & 8 != 0,
            flags: f[12],
            mapper: Mapper::from_byte(f[13]),
            rtc: f[13] == 0x01,
            checksum: w(14),
            computed: sum(&image[..n - 2]),
            len: n,
        })
    }

    /// Whether the stored checksum matches the image.
    #[must_use]
    pub fn checksum_ok(&self) -> bool {
        self.checksum == self.computed
    }

    /// The 20-bit address the far jump lands on.
    #[must_use]
    pub fn entry(&self) -> u32 {
        ((u32::from(self.entry_segment) << 4) + u32::from(self.entry_offset)) & 0xF_FFFF
    }

    /// The number of 64 KiB banks the image fills.
    #[must_use]
    pub fn banks(&self) -> usize {
        self.len / BANK
    }

    /// coverage: ws/formats map.linear map.bank0 map.bank1
    /// The image offset that cartridge bank `bank` (0 to 255, as written to
    /// a bank register) reads. The cartridge decodes the bank number modulo
    /// the image size rounded up to a power of two, and the image sits at
    /// the top of that span, so bank 0xFF is its last bank; a bank in the
    /// padding below a size that is not a power of two reads `None`.
    #[must_use]
    pub fn bank_offset(&self, bank: u8) -> Option<usize> {
        let banks = self.banks();
        let span = banks.next_power_of_two();
        let j = usize::from(bank) % span;
        let pad = span - banks;
        (j >= pad).then(|| (j - pad) * BANK)
    }
}

/// The 16-bit wrapping sum of `bytes`, the footer's checksum rule.
#[must_use]
pub fn sum(bytes: &[u8]) -> u16 {
    bytes
        .iter()
        .fold(0u16, |s, &b| s.wrapping_add(u16::from(b)))
}
