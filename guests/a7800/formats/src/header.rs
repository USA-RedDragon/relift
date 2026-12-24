//! The 128-byte `.a78` header, versions 1 to 4.

/// The length of the header.
pub const HEADER_LEN: usize = 128;
/// The signature at offset 1.
pub const SIGNATURE: &[u8; 9] = b"ATARI7800";

/// The mapper a header or the size asks for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Mapper {
    /// The ROM sits at the top of the 64 KiB space, no banking.
    Linear,
    /// 16 KiB banks switched at `$8000`, the last bank fixed at `$C000`.
    SuperGame,
    /// The Activision board.
    Activision,
    /// The Absolute board.
    Absolute,
    /// The Souper board.
    Souper,
}

impl Mapper {
    /// Every mapper.
    pub const ALL: [Mapper; 5] = [
        Mapper::Linear,
        Mapper::SuperGame,
        Mapper::Activision,
        Mapper::Absolute,
        Mapper::Souper,
    ];

    /// The short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Mapper::Linear => "linear",
            Mapper::SuperGame => "supergame",
            Mapper::Activision => "activision",
            Mapper::Absolute => "absolute",
            Mapper::Souper => "souper",
        }
    }

    /// The mapper called `name`.
    #[must_use]
    pub fn from_name(name: &str) -> Option<Mapper> {
        let n = name.to_ascii_lowercase();
        Mapper::ALL.into_iter().find(|m| m.name() == n)
    }
}

/// The cartridge hardware flags.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Flags {
    /// POKEY at `$4000`.
    pub pokey_4000: bool,
    /// RAM at `$4000` in the SuperGame layout (the bank 6 mirror).
    pub bank6_4000: bool,
    /// RAM at `$6000` of the SuperGame board.
    pub ram_6000: bool,
    /// ROM at `$4000`.
    pub rom_4000: bool,
    /// Banked RAM.
    pub banked_ram: bool,
    /// POKEY at `$0450`.
    pub pokey_450: bool,
    /// RAM mirrored at `$2000`.
    pub mirror_ram: bool,
    /// POKEY at `$0800`.
    pub pokey_800: bool,
    /// YM2151 at `$0460`.
    pub ym2151: bool,
}

/// A controller type byte.
pub type Controller = u8;

/// A parsed `.a78` header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// The header version, 1 to 4.
    pub version: u8,
    /// The title, trimmed of trailing zero bytes.
    pub title: String,
    /// The ROM size in bytes the header declares.
    pub rom_size: u32,
    /// The mapper.
    pub mapper: Mapper,
    /// The hardware flags.
    pub flags: Flags,
    /// The two controller types.
    pub controllers: [Controller; 2],
    /// Whether the cartridge asks for PAL timing.
    pub pal: bool,
    /// The save device byte.
    pub save_device: u8,
    /// The expansion byte.
    pub expansion: u8,
}

fn be16(b: &[u8], at: usize) -> u16 {
    u16::from_be_bytes([b[at], b[at + 1]])
}

impl Header {
    /// Whether `image` starts with a header.
    #[must_use]
    pub fn present(image: &[u8]) -> bool {
        image.len() >= HEADER_LEN && &image[1..10] == SIGNATURE
    }

    /// Parse the header of `image`, if it has one.
    #[must_use]
    pub fn parse(image: &[u8]) -> Option<Header> {
        if !Header::present(image) {
            return None;
        }
        let version = image[0];
        let title_end = image[17..49].iter().position(|&b| b == 0).unwrap_or(32);
        let title = String::from_utf8_lossy(&image[17..17 + title_end]).into_owned();
        let rom_size = u32::from_be_bytes([image[49], image[50], image[51], image[52]]);
        let t = be16(image, 53);
        let lo = (t >> 8) as u8;
        let hi = t as u8;
        let bit = |b: u8, n: u8| b & (1 << n) != 0;
        let flags = Flags {
            pokey_4000: bit(lo, 0),
            ram_6000: bit(lo, 2),
            rom_4000: bit(lo, 3),
            bank6_4000: bit(lo, 4),
            banked_ram: bit(lo, 5),
            pokey_450: bit(lo, 6),
            mirror_ram: bit(lo, 7),
            pokey_800: bit(hi, 2),
            ym2151: bit(hi, 3),
        };
        let mut mapper = if bit(lo, 1) {
            Mapper::SuperGame
        } else if bit(hi, 0) {
            Mapper::Absolute
        } else if bit(hi, 1) {
            Mapper::Activision
        } else if bit(hi, 4) {
            Mapper::Souper
        } else {
            Mapper::Linear
        };
        if version >= 4 {
            mapper = match image[64] {
                1 => Mapper::SuperGame,
                2 => Mapper::Activision,
                3 => Mapper::Absolute,
                4 => Mapper::Souper,
                _ => mapper,
            };
        }
        Some(Header {
            version,
            title,
            rom_size,
            mapper,
            flags,
            controllers: [image[55], image[56]],
            pal: image[57] & 1 != 0,
            save_device: image[58],
            expansion: image[63],
        })
    }
}

/// Build a header for tests and tools.
#[must_use]
pub fn build(version: u8, title: &str, rom_size: u32, cart_type: u16) -> Vec<u8> {
    let mut h = vec![0u8; HEADER_LEN];
    h[0] = version;
    h[1..10].copy_from_slice(SIGNATURE);
    let t = title.as_bytes();
    let n = t.len().min(32);
    h[17..17 + n].copy_from_slice(&t[..n]);
    h[49..53].copy_from_slice(&rom_size.to_be_bytes());
    h[53..55].copy_from_slice(&cart_type.to_be_bytes());
    h
}
