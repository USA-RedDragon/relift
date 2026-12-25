//! CRT cartridge images: a big-endian header (`C64 CARTRIDGE` signature,
//! header length, version, hardware type, the EXROM and GAME lines, subtype,
//! name) and CHIP packets (kind, bank, load address, size, bytes). The
//! hardware type names the banking logic; the runtime implements each type
//! it supports and stops on the others. Types the format names after a
//! single program are named here by their number.

use crate::error::{Error, Result};
use crate::petscii;

/// The C64 signature.
pub const MAGIC: &[u8; 16] = b"C64 CARTRIDGE   ";

/// The signatures of the other machines' cartridges, which this guest does
/// not run.
pub const OTHER: [(&[u8; 16], &str); 4] = [
    (b"C128 CARTRIDGE  ", "C128"),
    (b"CBM2 CARTRIDGE  ", "CBM-II"),
    (b"VIC20 CARTRIDGE ", "VIC-20"),
    (b"PLUS4 CARTRIDGE ", "C16/Plus4"),
];

/// The cartridge hardware types of the format, by number.
pub const HARDWARE: [&str; 88] = [
    "generic",
    "Action Replay",
    "KCS Power Cartridge",
    "Final Cartridge III",
    "Simons' BASIC",
    "Ocean type 1",
    "Expert Cartridge",
    "compilation banks (type 7)",
    "compilation banks (type 8)",
    "Atomic Power",
    "Epyx Fastload",
    "Westermann Learning",
    "Rex Utility",
    "Final Cartridge I",
    "Magic Formel",
    "C64 Game System, System 3",
    "Warp Speed",
    "Dinamic",
    "SEGA (type 18)",
    "Magic Desk, Domark, HES Australia",
    "Super Snapshot V5",
    "Comal-80",
    "Structured BASIC",
    "Ross",
    "Dela EP64",
    "Dela EP7x8",
    "Dela EP256",
    "Rex EP256",
    "Mikro Assembler",
    "Final Cartridge Plus",
    "Action Replay 4",
    "Stardos",
    "EasyFlash",
    "EasyFlash Xbank",
    "Capture",
    "Action Replay 3",
    "Retro Replay",
    "MMC64",
    "MMC Replay",
    "IDE64",
    "Super Snapshot V4",
    "IEEE-488",
    "Game Killer",
    "Prophet64",
    "EXOS",
    "Freeze Frame",
    "Freeze Machine",
    "Snapshot64",
    "Super Explode V5.0",
    "Magic Voice",
    "Action Replay 2",
    "MACH 5",
    "Diashow-Maker",
    "Pagefox",
    "Kingsoft",
    "Silverrock 128K Cartridge",
    "Formel 64",
    "RGCD",
    "RR-Net MK3",
    "EasyCalc",
    "GMod2",
    "MAX Basic",
    "GMod3",
    "ZIPP-CODE 48",
    "Blackbox V8",
    "Blackbox V3",
    "Blackbox V4",
    "REX RAM-Floppy",
    "BIS-Plus",
    "SD-BOX",
    "MultiMAX",
    "Blackbox V9",
    "Lt. Kernal Host Adaptor",
    "RAMLink",
    "type 74",
    "IEEE Flash! 64",
    "Turtle Graphics II",
    "Freeze Frame MK2",
    "Partner 64",
    "Hyper-BASIC",
    "Universal Cartridge 1",
    "Universal Cartridge 1.5",
    "Universal Cartridge 2",
    "BMP Data Turbo 2000",
    "Profi-DOS",
    "Magic Desk 16",
    "Megabyter",
    "Magic Desk Plus",
];

/// A cartridge hardware type.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Hardware(pub u16);

impl Hardware {
    /// The type's name, or `None` for a number the format does not define.
    #[must_use]
    pub fn name(self) -> Option<&'static str> {
        HARDWARE.get(usize::from(self.0)).copied()
    }
}

/// The memory configuration the EXROM and GAME lines select.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Mode {
    /// EXROM low, GAME high: 8 KiB ROML at `$8000`.
    Game8k,
    /// Both low: ROML at `$8000`, ROMH at `$A000`.
    Game16k,
    /// EXROM high, GAME low: ROML at `$8000`, ROMH at `$E000`, most RAM gone.
    Ultimax,
    /// Both high: the cartridge is invisible.
    Off,
}

impl Mode {
    /// The mode of the line levels (`true` is high, inactive).
    #[must_use]
    pub fn from_lines(exrom: bool, game: bool) -> Mode {
        match (exrom, game) {
            (false, true) => Mode::Game8k,
            (false, false) => Mode::Game16k,
            (true, false) => Mode::Ultimax,
            (true, true) => Mode::Off,
        }
    }

    /// The mode's name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Mode::Game8k => "8k",
            Mode::Game16k => "16k",
            Mode::Ultimax => "ultimax",
            Mode::Off => "off",
        }
    }
}

/// The kind of memory a CHIP packet holds.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ChipKind {
    /// ROM.
    Rom,
    /// RAM, maybe with initial contents.
    Ram,
    /// Flash ROM.
    Flash,
    /// EEPROM.
    Eeprom,
    /// A value the format does not define.
    Other(u16),
}

impl ChipKind {
    fn from_u16(v: u16) -> ChipKind {
        match v {
            0 => ChipKind::Rom,
            1 => ChipKind::Ram,
            2 => ChipKind::Flash,
            3 => ChipKind::Eeprom,
            n => ChipKind::Other(n),
        }
    }

    /// The kind's name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            ChipKind::Rom => "rom",
            ChipKind::Ram => "ram",
            ChipKind::Flash => "flash",
            ChipKind::Eeprom => "eeprom",
            ChipKind::Other(_) => "unknown",
        }
    }
}

/// One CHIP packet.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Chip {
    /// The memory kind.
    pub kind: ChipKind,
    /// The logical bank.
    pub bank: u16,
    /// The load address within the bank's window.
    pub load: u16,
    /// The bytes.
    pub data: Vec<u8>,
}

/// A CRT image.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Cartridge {
    /// The format version, major and minor.
    pub version: (u8, u8),
    /// The hardware type.
    pub hardware: Hardware,
    /// The EXROM line level at power on (`true` is high).
    pub exrom: bool,
    /// The GAME line level at power on (`true` is high).
    pub game: bool,
    /// The hardware subtype or revision.
    pub subtype: u8,
    /// The name, without padding.
    pub name: Vec<u8>,
    /// The CHIP packets, in file order.
    pub chips: Vec<Chip>,
    /// The header length stated a value under `$40`, which the reader
    /// replaced with `$40`.
    pub short_header: bool,
}

impl Cartridge {
    /// Read a C64 CRT.
    ///
    /// # Errors
    ///
    /// The header is short, the signature is not the C64's, or a packet is
    /// cut or unsigned.
    pub fn parse(bytes: &[u8]) -> Result<Cartridge> {
        Error::need("CRT", 0x40, bytes.len())?;
        if &bytes[..16] != MAGIC {
            if let Some((_, m)) = OTHER.iter().find(|(s, _)| &bytes[..16] == *s) {
                return Err(Error::malformed(
                    "CRT",
                    format!("a {m} cartridge, not a C64 one"),
                ));
            }
            return Err(Error::Signature("CRT"));
        }
        let be16 = |at: usize| u16::from_be_bytes([bytes[at], bytes[at + 1]]);
        let be32 = |at: usize| {
            u32::from_be_bytes([bytes[at], bytes[at + 1], bytes[at + 2], bytes[at + 3]])
        };
        let stated = be32(0x10) as usize;
        let header = stated.max(0x40);
        let mut at = header;
        let mut chips = Vec::new();
        while at + 0x10 <= bytes.len() {
            if &bytes[at..at + 4] != b"CHIP" {
                return Err(Error::malformed(
                    "CRT",
                    format!("no CHIP signature at {at:#x}"),
                ));
            }
            let total = be32(at + 4) as usize;
            let size = usize::from(be16(at + 0x0E));
            let end = at + 0x10 + size;
            if end > bytes.len() {
                return Err(Error::malformed(
                    "CRT",
                    format!("CHIP at {at:#x} holds {size} bytes, past the end"),
                ));
            }
            chips.push(Chip {
                kind: ChipKind::from_u16(be16(at + 8)),
                bank: be16(at + 0x0A),
                load: be16(at + 0x0C),
                data: bytes[at + 0x10..end].to_vec(),
            });
            at += total.max(0x10 + size);
        }
        Ok(Cartridge {
            version: (bytes[0x14], bytes[0x15]),
            hardware: Hardware(be16(0x16)),
            exrom: bytes[0x18] != 0,
            game: bytes[0x19] != 0,
            subtype: bytes[0x1A],
            name: petscii::trim(&bytes[0x20..0x40], false),
            chips,
            short_header: stated < 0x40,
        })
    }

    /// The power-on memory mode the header's lines select.
    #[must_use]
    pub fn mode(&self) -> Mode {
        Mode::from_lines(self.exrom, self.game)
    }

    /// The bank numbers present, sorted.
    #[must_use]
    pub fn banks(&self) -> Vec<u16> {
        let mut b: Vec<u16> = self.chips.iter().map(|c| c.bank).collect();
        b.sort_unstable();
        b.dedup();
        b
    }

    /// The total bytes of all packets.
    #[must_use]
    pub fn rom_len(&self) -> usize {
        self.chips.iter().map(|c| c.data.len()).sum()
    }
}
