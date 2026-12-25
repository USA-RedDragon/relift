//! The 16-byte iNES 1.0 and NES 2.0 header.

use crate::error::{Error, Result};
use crate::slice::Slice;

/// The length of the header.
pub const HEADER_LEN: usize = 16;
/// The length of the trainer.
pub const TRAINER_LEN: usize = 512;
/// The magic at offset 0.
pub const MAGIC: &[u8; 4] = b"NES\x1A";

const PRG_UNIT: u64 = 16384;
const CHR_UNIT: u64 = 8192;
const RAM_UNIT: usize = 8192;

/// Which header layout the file uses.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Variant {
    /// iNES 1.0 with garbage in bytes 7 to 15: only the low mapper nibble
    /// and the flags of byte 6 are trusted.
    Archaic,
    /// iNES 1.0.
    Ines1,
    /// NES 2.0.
    Nes2,
}

impl Variant {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Variant::Archaic => "archaic ines",
            Variant::Ines1 => "ines",
            Variant::Nes2 => "nes2",
        }
    }
}

/// How the cartridge wires the nametables.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Mirroring {
    /// Horizontal mirroring (the nametables are stacked vertically).
    Horizontal,
    /// Vertical mirroring (the nametables sit side by side).
    Vertical,
    /// The cartridge supplies 4 KiB of nametable RAM.
    FourScreen,
}

impl Mirroring {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Mirroring::Horizontal => "horizontal",
            Mirroring::Vertical => "vertical",
            Mirroring::FourScreen => "four-screen",
        }
    }
}

/// The console the image targets.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Console {
    /// A NES or Famicom.
    Nes,
    /// A Vs. System arcade board.
    VsSystem,
    /// A PlayChoice-10.
    PlayChoice10,
    /// A console named by the extended console type of NES 2.0.
    Extended,
}

impl Console {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Console::Nes => "nes/famicom",
            Console::VsSystem => "vs-system",
            Console::PlayChoice10 => "playchoice-10",
            Console::Extended => "extended",
        }
    }
}

/// The CPU and PPU timing.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Timing {
    /// NTSC (RP2C02).
    Ntsc,
    /// PAL (RP2C07).
    Pal,
    /// The game works with either.
    Multiple,
    /// Dendy (UMC 6527P).
    Dendy,
}

impl Timing {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Timing::Ntsc => "ntsc",
            Timing::Pal => "pal",
            Timing::Multiple => "multiple",
            Timing::Dendy => "dendy",
        }
    }
}

/// A parsed iNES or NES 2.0 header with the slices of the file it describes.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Ines {
    /// The header layout.
    pub variant: Variant,
    /// The mapper number (12 bits in NES 2.0, 8 in iNES, 4 in archaic images).
    pub mapper: u16,
    /// The submapper (NES 2.0 only, else 0).
    pub submapper: u8,
    /// PRG ROM size in bytes.
    pub prg_rom: u64,
    /// CHR ROM size in bytes.
    pub chr_rom: u64,
    /// Volatile PRG RAM in bytes.
    pub prg_ram: usize,
    /// Battery-backed PRG RAM in bytes.
    pub prg_nvram: usize,
    /// Volatile CHR RAM in bytes.
    pub chr_ram: usize,
    /// Battery-backed CHR RAM in bytes.
    pub chr_nvram: usize,
    /// The PRG RAM size is the iNES default of 8 KiB, not stated by the file.
    pub prg_ram_inferred: bool,
    /// The cartridge has a battery.
    pub battery: bool,
    /// The nametable wiring.
    pub mirroring: Mirroring,
    /// The target console.
    pub console: Console,
    /// The Vs. System PPU type (NES 2.0 with a Vs. console).
    pub vs_ppu: Option<u8>,
    /// The Vs. System hardware type (NES 2.0 with a Vs. console).
    pub vs_hardware: Option<u8>,
    /// The extended console type (NES 2.0 with an extended console).
    pub extended_console: Option<u8>,
    /// The CPU and PPU timing.
    pub timing: Timing,
    /// The number of miscellaneous ROM areas after CHR (NES 2.0).
    pub misc_roms: u8,
    /// The default expansion device (NES 2.0).
    pub expansion_device: Option<u8>,
    /// The trainer, when present.
    pub trainer: Option<Slice>,
    /// PRG ROM in the file.
    pub prg: Slice,
    /// CHR ROM in the file.
    pub chr: Slice,
    /// Every byte after CHR: the miscellaneous ROMs, or trailing data.
    pub trailing: Slice,
}

fn exponent_size(lsb: u8, nibble: u8, unit: u64) -> u64 {
    if nibble == 0xF {
        let exp = u32::from(lsb >> 2);
        let mult = u64::from(lsb & 3) * 2 + 1;
        1u64.checked_shl(exp)
            .and_then(|p| p.checked_mul(mult))
            .unwrap_or(u64::MAX)
    } else {
        ((u64::from(nibble) << 8) | u64::from(lsb)) * unit
    }
}

fn shift_size(shift: u8) -> usize {
    if shift == 0 { 0 } else { 64usize << shift }
}

fn timing_of(bits: u8) -> Timing {
    match bits & 3 {
        0 => Timing::Ntsc,
        1 => Timing::Pal,
        2 => Timing::Multiple,
        _ => Timing::Dendy,
    }
}

impl Ines {
    /// Whether `image` starts with the iNES magic.
    #[must_use]
    pub fn present(image: &[u8]) -> bool {
        image.len() >= MAGIC.len() && &image[..MAGIC.len()] == MAGIC
    }

    /// Parse the header of `image` and locate its ROM areas.
    ///
    /// A header whose byte 7 says NES 2.0 is read as NES 2.0 when the sizes it
    /// declares fit the file, and as iNES 1.0 otherwise.
    ///
    /// # Errors
    ///
    /// The image is shorter than the header, has no magic, or declares more
    /// trainer, PRG or CHR bytes than it holds.
    pub fn parse(image: &[u8]) -> Result<Ines> {
        if image.is_empty() {
            return Err(Error::Empty);
        }
        if image.len() < HEADER_LEN {
            return Err(Error::TooShort {
                what: "an iNES header",
                len: image.len(),
            });
        }
        if !Ines::present(image) {
            return Err(Error::BadMagic("an iNES file"));
        }
        let b = |i: usize| image[i];
        let trainer = b(6) & 4 != 0;
        let present = (image.len() - HEADER_LEN) as u64;
        let trainer_len = if trainer { TRAINER_LEN as u64 } else { 0 };
        if present < trainer_len {
            return Err(Error::Truncated {
                declared: trainer_len,
                present,
            });
        }
        let rom_room = present - trainer_len;
        let nes2_sizes = (
            exponent_size(b(4), b(9) & 0xF, PRG_UNIT),
            exponent_size(b(5), b(9) >> 4, CHR_UNIT),
        );
        let ines1_sizes = (u64::from(b(4)) * PRG_UNIT, u64::from(b(5)) * CHR_UNIT);
        let fits = |s: (u64, u64)| s.0.saturating_add(s.1) <= rom_room;
        let nes2_flagged = b(7) & 0x0C == 0x08;
        let (variant, sizes) = if nes2_flagged && (fits(nes2_sizes) || !fits(ines1_sizes)) {
            (Variant::Nes2, nes2_sizes)
        } else if image[12..16].iter().any(|&x| x != 0) {
            (Variant::Archaic, ines1_sizes)
        } else {
            (Variant::Ines1, ines1_sizes)
        };
        let (prg_rom, chr_rom) = sizes;
        let declared = prg_rom.saturating_add(chr_rom);
        if declared > rom_room {
            return Err(Error::Truncated {
                declared: declared.saturating_add(trainer_len),
                present,
            });
        }
        let mut cart = Ines::from_flags(image, variant, prg_rom, chr_rom);
        let trainer_at = HEADER_LEN;
        let prg_at = trainer_at + trainer_len as usize;
        let chr_at = prg_at + prg_rom as usize;
        let end = chr_at + chr_rom as usize;
        cart.trainer = trainer.then_some(Slice {
            offset: trainer_at,
            len: TRAINER_LEN,
        });
        cart.prg = Slice {
            offset: prg_at,
            len: prg_rom as usize,
        };
        cart.chr = Slice {
            offset: chr_at,
            len: chr_rom as usize,
        };
        cart.trailing = Slice {
            offset: end,
            len: image.len() - end,
        };
        Ok(cart)
    }

    fn from_flags(image: &[u8], variant: Variant, prg_rom: u64, chr_rom: u64) -> Ines {
        let b = |i: usize| image[i];
        let battery = b(6) & 2 != 0;
        let mirroring = if b(6) & 8 != 0 {
            Mirroring::FourScreen
        } else if b(6) & 1 != 0 {
            Mirroring::Vertical
        } else {
            Mirroring::Horizontal
        };
        let low = u16::from(b(6) >> 4);
        let mut cart = Ines {
            variant,
            mapper: low,
            submapper: 0,
            prg_rom,
            chr_rom,
            prg_ram: 0,
            prg_nvram: 0,
            chr_ram: 0,
            chr_nvram: 0,
            prg_ram_inferred: false,
            battery,
            mirroring,
            console: Console::Nes,
            vs_ppu: None,
            vs_hardware: None,
            extended_console: None,
            timing: Timing::Ntsc,
            misc_roms: 0,
            expansion_device: None,
            trainer: None,
            prg: Slice::default(),
            chr: Slice::default(),
            trailing: Slice::default(),
        };
        let console = match b(7) & 3 {
            0 => Console::Nes,
            1 => Console::VsSystem,
            2 => Console::PlayChoice10,
            _ => Console::Extended,
        };
        match variant {
            Variant::Archaic => {
                cart.set_ines1_ram(battery, None);
            }
            Variant::Ines1 => {
                cart.mapper |= u16::from(b(7) >> 4) << 4;
                cart.console = console;
                if b(9) & 1 != 0 {
                    cart.timing = Timing::Pal;
                }
                cart.set_ines1_ram(battery, Some(b(8)));
            }
            Variant::Nes2 => {
                cart.mapper |= (u16::from(b(7) >> 4) << 4) | (u16::from(b(8) & 0xF) << 8);
                cart.submapper = b(8) >> 4;
                cart.console = console;
                match console {
                    Console::VsSystem => {
                        cart.vs_ppu = Some(b(13) & 0xF);
                        cart.vs_hardware = Some(b(13) >> 4);
                    }
                    Console::Extended => cart.extended_console = Some(b(13) & 0xF),
                    _ => {}
                }
                cart.timing = timing_of(b(12));
                cart.prg_ram = shift_size(b(10) & 0xF);
                cart.prg_nvram = shift_size(b(10) >> 4);
                cart.chr_ram = shift_size(b(11) & 0xF);
                cart.chr_nvram = shift_size(b(11) >> 4);
                cart.misc_roms = b(14) & 3;
                cart.expansion_device = Some(b(15) & 0x3F);
            }
        }
        cart
    }

    fn set_ines1_ram(&mut self, battery: bool, units: Option<u8>) {
        let units = units.unwrap_or(0);
        let size = if units == 0 {
            self.prg_ram_inferred = true;
            RAM_UNIT
        } else {
            usize::from(units) * RAM_UNIT
        };
        if battery {
            self.prg_nvram = size;
        } else {
            self.prg_ram = size;
        }
        if self.chr_rom == 0 {
            self.chr_ram = RAM_UNIT;
        }
    }

    /// Whether the header is NES 2.0.
    #[must_use]
    pub fn is_nes2(&self) -> bool {
        self.variant == Variant::Nes2
    }
}
