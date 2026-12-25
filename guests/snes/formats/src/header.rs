//! The internal cartridge header, the copier header and the checksum.

use crate::error::{Error, Result};
use crate::map::{Map, mirror};

/// The length of a copier header.
pub const COPIER_LEN: usize = 512;
/// The offset of the header within its 64 KiB or 32 KiB bank.
const IN_BANK: usize = 0x7FC0;
/// The length of the header block, `$xFC0-$xFFF`.
const HEADER_LEN: usize = 0x40;
/// The length of the extended header before it, `$xFB0-$xFBF`.
const EXT_LEN: usize = 0x10;
/// The largest image the boards address: 8 MiB of ExHiROM.
pub const MAX_LEN: usize = 0x80_0000;

/// Where the header sits and how the board maps the ROM.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Layout {
    /// 32 KiB banks, header at ROM `$7FC0`.
    LoRom,
    /// 64 KiB banks, header at ROM `$FFC0`.
    HiRom,
    /// 64 KiB banks above 4 MiB, header at ROM `$40FFC0`.
    ExHiRom,
}

impl Layout {
    /// The ROM offset of the header block.
    #[must_use]
    pub fn header_offset(self) -> usize {
        match self {
            Layout::LoRom => IN_BANK,
            Layout::HiRom => IN_BANK + 0x8000,
            Layout::ExHiRom => 0x40_0000 + IN_BANK + 0x8000,
        }
    }

    /// The short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Layout::LoRom => "lorom",
            Layout::HiRom => "hirom",
            Layout::ExHiRom => "exhirom",
        }
    }

    fn mode_matches(self, mode: u8) -> bool {
        match self {
            Layout::LoRom => matches!(mode & 0xEF, 0x20 | 0x22 | 0x23),
            Layout::HiRom => matches!(mode & 0xEF, 0x21 | 0x2A),
            Layout::ExHiRom => mode & 0xEF == 0x25,
        }
    }
}

/// The region byte, with its video standard.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Region(pub u8);

impl Region {
    /// The country the code names.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self.0 {
            0x00 => "japan",
            0x01 => "usa",
            0x02 => "europe",
            0x03 => "sweden",
            0x04 => "finland",
            0x05 => "denmark",
            0x06 => "france",
            0x07 => "netherlands",
            0x08 => "spain",
            0x09 => "germany",
            0x0A => "italy",
            0x0B => "china",
            0x0C => "indonesia",
            0x0D => "korea",
            0x0E => "international",
            0x0F => "canada",
            0x10 => "brazil",
            0x11 => "australia",
            _ => "unknown",
        }
    }

    /// Whether the console of that region runs at 50 Hz (PAL timing).
    #[must_use]
    pub fn pal(self) -> bool {
        matches!(self.0, 0x02..=0x0C | 0x11)
    }
}

/// The enhancement chip on the board, from the chipset byte and, for
/// custom chips, the extended header.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Chip {
    /// No enhancement chip.
    None,
    /// A NEC uPD77C25 DSP-n (DSP-1 to DSP-4; which one is not in the header).
    Dsp,
    /// Super FX (GSU-1 or GSU-2).
    SuperFx,
    /// OBC1.
    Obc1,
    /// SA-1.
    Sa1,
    /// S-DD1.
    Sdd1,
    /// S-RTC.
    Srtc,
    /// Super Game Boy or Satellaview: chipset `$Ex`.
    Other,
    /// SPC7110 (custom subtype 0).
    Spc7110,
    /// Seta ST010 or ST011 (custom subtype 1).
    St01x,
    /// Seta ST018 (custom subtype 2).
    St018,
    /// Capcom CX4 (custom subtype `$10`).
    Cx4,
    /// A chipset value this reader does not know.
    Unknown(u8),
}

impl Chip {
    /// The short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Chip::None => "none",
            Chip::Dsp => "dsp",
            Chip::SuperFx => "superfx",
            Chip::Obc1 => "obc1",
            Chip::Sa1 => "sa1",
            Chip::Sdd1 => "sdd1",
            Chip::Srtc => "srtc",
            Chip::Other => "other",
            Chip::Spc7110 => "spc7110",
            Chip::St01x => "st01x",
            Chip::St018 => "st018",
            Chip::Cx4 => "cx4",
            Chip::Unknown(_) => "unknown",
        }
    }

    fn from_bytes(chipset: u8, subtype: u8) -> Chip {
        if chipset & 0x0F < 3 {
            return Chip::None;
        }
        match chipset >> 4 {
            0x0 => Chip::Dsp,
            0x1 => Chip::SuperFx,
            0x2 => Chip::Obc1,
            0x3 => Chip::Sa1,
            0x4 => Chip::Sdd1,
            0x5 => Chip::Srtc,
            0xE => Chip::Other,
            0xF => match subtype {
                0x00 => Chip::Spc7110,
                0x01 => Chip::St01x,
                0x02 => Chip::St018,
                0x10 => Chip::Cx4,
                _ => Chip::Unknown(chipset),
            },
            _ => Chip::Unknown(chipset),
        }
    }
}

/// The interrupt vectors of the header block (`$FFE4-$FFFF`).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Vectors {
    /// Native mode COP.
    pub cop: u16,
    /// Native mode BRK.
    pub brk: u16,
    /// Native mode ABORT.
    pub abort: u16,
    /// Native mode NMI.
    pub nmi: u16,
    /// Native mode IRQ.
    pub irq: u16,
    /// Emulation mode COP.
    pub emu_cop: u16,
    /// Emulation mode ABORT.
    pub emu_abort: u16,
    /// Emulation mode NMI.
    pub emu_nmi: u16,
    /// RESET (always taken in emulation mode).
    pub reset: u16,
    /// Emulation mode IRQ and BRK.
    pub emu_irq: u16,
}

/// The extended header at `$xFB0-$xFBF`, present when the maker byte is
/// `$33`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Extended {
    /// The two-character maker code.
    pub maker: String,
    /// The four-character game code.
    pub game_code: String,
    /// The expansion flash size byte.
    pub flash_size: u8,
    /// The expansion RAM size byte (`log2` KiB; Super FX work RAM).
    pub expansion_ram: u8,
    /// The special version byte.
    pub special: u8,
    /// The chipset subtype byte for custom chips.
    pub subtype: u8,
}

/// The fields of the internal header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// The 21-byte title, trailing spaces removed, non-ASCII bytes as `?`.
    pub title: String,
    /// The map mode byte.
    pub map_mode: u8,
    /// Whether the map mode asks for FastROM (bit 4).
    pub fast: bool,
    /// The chipset byte.
    pub chipset: u8,
    /// The ROM size byte (`log2` KiB).
    pub rom_size: u8,
    /// The save RAM size byte (`log2` KiB, 0 for none).
    pub ram_size: u8,
    /// The region.
    pub region: Region,
    /// The maker byte (`$33`: the extended header is valid).
    pub maker: u8,
    /// The version byte.
    pub version: u8,
    /// The checksum complement.
    pub complement: u16,
    /// The checksum.
    pub checksum: u16,
    /// The vectors.
    pub vectors: Vectors,
    /// The extended header, when the maker byte says it is there.
    pub extended: Option<Extended>,
}

/// Choices that replace what the reader would decide.
#[derive(Clone, Copy, Debug, Default)]
pub struct Options {
    /// Use this layout instead of the best-scoring one.
    pub layout: Option<Layout>,
}

/// A parsed cartridge image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Cart {
    /// The file length.
    pub file_len: usize,
    /// Whether a 512-byte copier header was found and skipped.
    pub copier_header: bool,
    /// The ROM length after the copier header.
    pub rom_len: usize,
    /// Where the header was found.
    pub layout: Layout,
    /// The header.
    pub header: Header,
    /// The enhancement chip.
    pub chip: Chip,
    /// Whether the header has a battery (chipset low nibble 2, 5 or 6).
    pub battery: bool,
    /// The save RAM length in bytes.
    pub sram_len: usize,
    /// The checksum of the mirrored ROM.
    pub computed_checksum: u16,
    /// The score of each layout that fit in the image.
    pub scores: Vec<(Layout, i32)>,
    /// Whether another layout scored as well as the one picked.
    pub ambiguous: bool,
    /// Why.
    pub reasons: Vec<String>,
}

fn le16(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}

fn read_header(rom: &[u8], at: usize) -> Header {
    let h = &rom[at..at + HEADER_LEN];
    let title: String = h[..21]
        .iter()
        .map(|&c| {
            if (0x20..0x7F).contains(&c) {
                c as char
            } else {
                '?'
            }
        })
        .collect::<String>()
        .trim_end()
        .to_string();
    let vectors = Vectors {
        cop: le16(h, 0x24),
        brk: le16(h, 0x26),
        abort: le16(h, 0x28),
        nmi: le16(h, 0x2A),
        irq: le16(h, 0x2E),
        emu_cop: le16(h, 0x34),
        emu_abort: le16(h, 0x38),
        emu_nmi: le16(h, 0x3A),
        reset: le16(h, 0x3C),
        emu_irq: le16(h, 0x3E),
    };
    let extended = (h[0x1A] == 0x33 && at >= EXT_LEN).then(|| {
        let e = &rom[at - EXT_LEN..at];
        let text = |b: &[u8]| -> String {
            b.iter()
                .map(|&c| {
                    if (0x20..0x7F).contains(&c) {
                        c as char
                    } else {
                        '?'
                    }
                })
                .collect()
        };
        Extended {
            maker: text(&e[0..2]),
            game_code: text(&e[2..6]),
            flash_size: e[0x0C],
            expansion_ram: e[0x0D],
            special: e[0x0E],
            subtype: e[0x0F],
        }
    });
    Header {
        title,
        map_mode: h[0x15],
        fast: h[0x15] & 0x10 != 0,
        chipset: h[0x16],
        rom_size: h[0x17],
        ram_size: h[0x18],
        region: Region(h[0x19]),
        maker: h[0x1A],
        version: h[0x1B],
        complement: le16(h, 0x1C),
        checksum: le16(h, 0x1E),
        vectors,
        extended,
    }
}

fn score(rom: &[u8], layout: Layout, sum: u16) -> Option<i32> {
    let at = layout.header_offset();
    if rom.len() < at + HEADER_LEN {
        return None;
    }
    let h = read_header(rom, at);
    let mut s = 0;
    if h.checksum.wrapping_add(h.complement) == 0xFFFF {
        s += 4;
        if h.checksum == sum {
            s += 8;
        }
    }
    if layout.mode_matches(h.map_mode) {
        s += 4;
    }
    if (0x07..=0x0D).contains(&h.rom_size) {
        s += 1;
    }
    if h.ram_size <= 0x08 {
        s += 1;
    }
    if h.region.0 <= 0x14 {
        s += 1;
    }
    if h.chipset & 0x0F <= 0x06 {
        s += 1;
    }
    let reset = h.vectors.reset;
    if reset < 0x8000 {
        s -= 8;
    } else {
        let bank_base = match layout {
            Layout::LoRom => 0,
            Layout::HiRom => 0,
            Layout::ExHiRom => 0x40_0000,
        };
        let off = match layout {
            Layout::LoRom => usize::from(reset) - 0x8000,
            _ => bank_base + usize::from(reset),
        };
        if let Some(&op) = rom.get(off) {
            match op {
                0x78 | 0x18 | 0x38 | 0x9C | 0x4C | 0x5C | 0xC2 | 0xE2 | 0xAD | 0xAE | 0xAC
                | 0xAF | 0xA9 | 0xA2 | 0xA0 | 0x20 | 0x22 => s += 4,
                0x00 | 0xFF | 0xCC | 0x02 | 0xDB | 0x42 => s -= 4,
                _ => {}
            }
        }
    }
    if h.title.chars().all(|c| c != '?') {
        s += 1;
    }
    Some(s)
}

/// The checksum of `rom` as the console's boards see it: the image
/// mirrored up to a power of two (see [`mirror`]), summed byte by byte.
#[must_use]
pub fn checksum(rom: &[u8]) -> u16 {
    if rom.is_empty() {
        return 0;
    }
    let size = rom.len().next_power_of_two();
    let mut sum = 0u32;
    for a in 0..size {
        sum = sum.wrapping_add(u32::from(rom[mirror(a, rom.len())]));
    }
    sum as u16
}

impl Cart {
    /// Parse an image.
    ///
    /// # Errors
    ///
    /// The image is empty, too small to hold a header, or too large.
    pub fn parse(image: &[u8], options: Options) -> Result<Cart> {
        if image.is_empty() {
            return Err(Error::Empty);
        }
        let mut reasons = Vec::new();
        let copier = image.len() % 1024 == COPIER_LEN;
        let rom = if copier {
            reasons.push("512-byte copier header skipped".into());
            &image[COPIER_LEN..]
        } else {
            image
        };
        if rom.len() < IN_BANK + HEADER_LEN {
            return Err(Error::Truncated("header: the ROM is under 32 KiB"));
        }
        if rom.len() > MAX_LEN {
            return Err(Error::Unsupported(format!(
                "{} bytes is larger than any board maps",
                rom.len()
            )));
        }
        let sum = checksum(rom);
        let scores: Vec<(Layout, i32)> = [Layout::LoRom, Layout::HiRom, Layout::ExHiRom]
            .into_iter()
            .filter_map(|l| score(rom, l, sum).map(|s| (l, s)))
            .collect();
        let best = scores.iter().map(|&(_, s)| s).max().unwrap_or(i32::MIN);
        let mut ambiguous = false;
        let layout = match options.layout {
            Some(l) => {
                if rom.len() < l.header_offset() + HEADER_LEN {
                    return Err(Error::Truncated("header: no room at the given layout"));
                }
                reasons.push(format!("layout {} given explicitly", l.name()));
                l
            }
            None => {
                let top: Vec<Layout> = scores
                    .iter()
                    .filter(|&&(_, s)| s == best)
                    .map(|&(l, _)| l)
                    .collect();
                if top.len() > 1 {
                    ambiguous = true;
                    reasons.push(format!(
                        "{} layouts tie at score {best}",
                        top.iter().map(|l| l.name()).collect::<Vec<_>>().join(", ")
                    ));
                }
                let l = *top.last().unwrap_or(&Layout::LoRom);
                reasons.push(format!(
                    "header at ${:06X} scored {best}",
                    l.header_offset()
                ));
                l
            }
        };
        let header = read_header(rom, layout.header_offset());
        let subtype = header.extended.as_ref().map_or(0, |e| e.subtype);
        let chip = Chip::from_bytes(header.chipset, subtype);
        let battery = matches!(header.chipset & 0x0F, 0x02 | 0x05 | 0x06);
        let ram_kib = match (chip, header.ram_size) {
            (Chip::SuperFx, _) => header.extended.as_ref().map_or(0, |e| e.expansion_ram),
            (_, r) => r,
        };
        let sram_len = if ram_kib == 0 || ram_kib > 0x0A {
            0
        } else {
            1024usize << ram_kib
        };
        if header.checksum == sum {
            reasons.push("the header checksum matches the ROM".into());
        } else {
            reasons.push(format!(
                "the header checksum ${:04X} differs from the ROM's ${sum:04X}",
                header.checksum
            ));
        }
        Ok(Cart {
            file_len: image.len(),
            copier_header: copier,
            rom_len: rom.len(),
            layout,
            header,
            chip,
            battery,
            sram_len,
            computed_checksum: sum,
            scores,
            ambiguous,
            reasons,
        })
    }

    /// The ROM with the copier header removed.
    #[must_use]
    pub fn rom<'a>(&self, image: &'a [u8]) -> &'a [u8] {
        if self.copier_header {
            &image[COPIER_LEN..]
        } else {
            image
        }
    }

    /// The board's CPU address map.
    #[must_use]
    pub fn map(&self) -> Map {
        Map::for_cart(self.layout, self.chip, self.rom_len, self.sram_len)
    }
}
