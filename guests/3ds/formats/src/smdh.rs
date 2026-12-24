//! SMDH: titles in 12 languages, application settings and two icons.

use crate::bytes::{array_at, slice, u16_at, u32_at, u64_at, utf16};
use crate::error::{Error, Result};
use crate::ids::{Language, Regions};

/// Bytes of a whole SMDH.
pub const SIZE: usize = 0x36C0;
const TITLES_AT: u64 = 8;
const TITLE_SIZE: u64 = 0x200;
const SETTINGS_AT: u64 = 0x2008;
const SMALL_AT: u64 = 0x2040;
const LARGE_AT: u64 = 0x24C0;

/// The strings for one language.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Title {
    /// Short description.
    pub short: String,
    /// Long description.
    pub long: String,
    /// Publisher.
    pub publisher: String,
}

/// The application settings block.
#[derive(Clone, Debug, PartialEq)]
pub struct Settings {
    /// Age ratings per region, 16 bytes.
    pub ratings: [u8; 16],
    /// Region lockout.
    pub regions: Regions,
    /// Match maker ID.
    pub match_maker_id: u32,
    /// Match maker bit ID.
    pub match_maker_bit_id: u64,
    /// Flags.
    pub flags: u32,
    /// EULA version as `(major, minor)`.
    pub eula_version: (u8, u8),
    /// Optimal animation default frame.
    pub animation_frame: f32,
    /// StreetPass ID.
    pub cec_id: u32,
}

impl Settings {
    /// Visible on the home menu.
    pub fn visible(&self) -> bool {
        self.flags & 1 != 0
    }
    /// Auto-boot the application.
    pub fn auto_boot(&self) -> bool {
        self.flags & 2 != 0
    }
    /// Uses 3D.
    pub fn uses_3d(&self) -> bool {
        self.flags & 4 != 0
    }
    /// Requires accepting the EULA.
    pub fn requires_eula(&self) -> bool {
        self.flags & 8 != 0
    }
    /// Auto-saves on exit.
    pub fn autosave(&self) -> bool {
        self.flags & 0x10 != 0
    }
    /// Uses an extended banner.
    pub fn extended_banner(&self) -> bool {
        self.flags & 0x20 != 0
    }
    /// Region rating required.
    pub fn rating_required(&self) -> bool {
        self.flags & 0x40 != 0
    }
    /// Uses save data.
    pub fn uses_save_data(&self) -> bool {
        self.flags & 0x80 != 0
    }
}

/// A decoded icon.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Icon {
    /// Width in pixels.
    pub width: usize,
    /// Height in pixels.
    pub height: usize,
    /// Row-major RGBA8, 4 bytes a pixel.
    pub rgba: Vec<u8>,
}

/// A parsed SMDH.
#[derive(Clone, Debug, PartialEq)]
pub struct Smdh {
    /// Version.
    pub version: u16,
    /// The 16 title slots; the 12 languages come first.
    pub titles: Vec<Title>,
    /// Settings.
    pub settings: Settings,
    /// The 24x24 icon.
    pub small: Icon,
    /// The 48x48 icon.
    pub large: Icon,
}

impl Smdh {
    /// Parse an SMDH.
    ///
    /// # Errors
    ///
    /// A wrong magic or fewer than [`SIZE`] bytes.
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        if bytes.len() < SIZE {
            return Err(Error::TooShort {
                what: "SMDH",
                len: bytes.len(),
            });
        }
        if slice(bytes, "SMDH magic", 0, 4)? != b"SMDH" {
            return Err(Error::BadMagic("SMDH"));
        }
        let mut titles = Vec::new();
        for i in 0..16u64 {
            let at = TITLES_AT + TITLE_SIZE * i;
            titles.push(Title {
                short: utf16(slice(bytes, "SMDH title", at, 0x80)?),
                long: utf16(slice(bytes, "SMDH title", at + 0x80, 0x100)?),
                publisher: utf16(slice(bytes, "SMDH title", at + 0x180, 0x80)?),
            });
        }
        let s = SETTINGS_AT;
        let settings = Settings {
            ratings: array_at(bytes, "SMDH settings", s)?,
            regions: Regions(u32_at(bytes, "SMDH settings", s + 0x10)?),
            match_maker_id: u32_at(bytes, "SMDH settings", s + 0x14)?,
            match_maker_bit_id: u64_at(bytes, "SMDH settings", s + 0x18)?,
            flags: u32_at(bytes, "SMDH settings", s + 0x20)?,
            eula_version: {
                let v = u16_at(bytes, "SMDH settings", s + 0x24)?;
                ((v >> 8) as u8, v as u8)
            },
            animation_frame: f32::from_bits(u32_at(bytes, "SMDH settings", s + 0x28)?),
            cec_id: u32_at(bytes, "SMDH settings", s + 0x2C)?,
        };
        Ok(Smdh {
            version: u16_at(bytes, "SMDH version", 4)?,
            titles,
            settings,
            small: decode_icon(slice(bytes, "SMDH small icon", SMALL_AT, 24 * 24 * 2)?, 24),
            large: decode_icon(slice(bytes, "SMDH large icon", LARGE_AT, 48 * 48 * 2)?, 48),
        })
    }

    /// The title for `language`.
    pub fn title(&self, language: Language) -> &Title {
        &self.titles[language.index()]
    }

    /// The English title, or the first non-empty one.
    pub fn preferred_title(&self) -> &Title {
        let en = self.title(Language::English);
        if !en.short.is_empty() {
            return en;
        }
        self.titles
            .iter()
            .find(|t| !t.short.is_empty())
            .unwrap_or(en)
    }
}

fn morton_xy(i: usize) -> (usize, usize) {
    let mut x = 0;
    let mut y = 0;
    for b in 0..3 {
        x |= ((i >> (2 * b)) & 1) << b;
        y |= ((i >> (2 * b + 1)) & 1) << b;
    }
    (x, y)
}

/// The index within a tiled RGB565 image of pixel `(x, y)`.
pub fn tiled_index(x: usize, y: usize, width: usize) -> usize {
    let (tx, ty) = (x / 8, y / 8);
    let (ix, iy) = (x % 8, y % 8);
    let m = (0..64)
        .find(|i| morton_xy(*i) == (ix, iy))
        .unwrap_or(0);
    (ty * (width / 8) + tx) * 64 + m
}

fn decode_icon(raw: &[u8], size: usize) -> Icon {
    let mut rgba = vec![0u8; size * size * 4];
    for y in 0..size {
        for x in 0..size {
            let i = tiled_index(x, y, size) * 2;
            let v = u16::from_le_bytes([raw[i], raw[i + 1]]);
            let r = ((v >> 11) & 31) as u8;
            let g = ((v >> 5) & 63) as u8;
            let b = (v & 31) as u8;
            let o = (y * size + x) * 4;
            rgba[o] = (r << 3) | (r >> 2);
            rgba[o + 1] = (g << 2) | (g >> 4);
            rgba[o + 2] = (b << 3) | (b >> 2);
            rgba[o + 3] = 255;
        }
    }
    Icon {
        width: size,
        height: size,
        rgba,
    }
}
