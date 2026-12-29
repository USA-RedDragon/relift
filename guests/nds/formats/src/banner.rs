//! Optional cartridge metadata (GBATEK, DS Icon/Title).
//!
//! Banner layout: <https://problemkaputt.de/gbatek-ds-cartridge-icon-title.htm>.

use crate::bytes::{u16_at, u32_at};
use crate::checksum::crc16;
use crate::header::HEADER_LEN;

/// Validated cartridge banner. Even DSi banners have a static DS icon.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Banner {
    /// On-disk version: 1, 2, 3, or 0x0103.
    pub version: u16,
    /// Original multiline text up to the first NUL in each UTF-16LE slot:
    /// Japanese, English, French, German, Italian, Spanish, then Chinese
    /// (v2+) and Korean (v3+). Invalid UTF-16 leaves that slot empty.
    pub titles: Vec<String>,
    /// Static 32 by 32 icon in row-major RGBA8, palette index zero transparent.
    pub icon_rgba: Vec<u8>,
    /// Decoded animation sequence, or no sequence for a static icon.
    pub animation: Option<Vec<AnimationFrame>>,
}

/// A display-ready frame from an animated cartridge banner.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AnimationFrame {
    /// Number of 60 Hz ticks that the frame is shown.
    pub duration_ticks: u8,
    /// Row-major 32 by 32 RGBA8 pixels with both flips applied.
    pub rgba: Vec<u8>,
}

impl Banner {
    /// Follow the optional banner offset in a cartridge header. Missing or
    /// invalid banners yield `None` independently of the rest of the image.
    #[must_use]
    pub fn from_rom(bytes: &[u8]) -> Option<Self> {
        let offset = u32_at(bytes, 0x68)? as usize;
        if offset < HEADER_LEN {
            return None;
        }
        Self::parse(bytes.get(offset..)?)
    }

    /// Prefer the requested language slot, then English, then any nonblank slot.
    #[must_use]
    pub fn title(&self, preferred: usize) -> Option<&str> {
        [preferred, 1]
            .into_iter()
            .filter_map(|i| self.titles.get(i))
            .chain(&self.titles)
            .find(|s| !s.trim().is_empty())
            .map(String::as_str)
    }

    /// First nonblank line of the selected title, trimmed for display.
    #[must_use]
    pub fn display_title(&self, preferred: usize) -> Option<&str> {
        self.title(preferred)?
            .split(['\r', '\n'])
            .map(str::trim)
            .find(|s| !s.is_empty())
    }

    /// Read from the start of a banner, ignoring any trailing ROM data.
    /// Unknown versions, truncated data and failed CRCs yield `None`.
    ///
    /// coverage: nds/dsi cartridge.icon.version cartridge.icon.anim
    #[must_use]
    pub fn parse(bytes: &[u8]) -> Option<Self> {
        let version = u16_at(bytes, 0)?;
        let end = match version {
            1 => 0x840,
            2 => 0x940,
            3 | 0x103 => 0xa40,
            _ => return None,
        };
        let data = bytes.get(..end)?;
        for (i, limit) in (0x840..=end).step_by(0x100).enumerate() {
            if crc16(&data[0x20..limit]) != u16_at(data, 2 + 2 * i)? {
                return None;
            }
        }
        if version == 0x103 && crc16(bytes.get(0x1240..0x23c0)?) != u16_at(data, 8)? {
            return None;
        }
        let titles = data[0x240..]
            .as_chunks::<0x100>()
            .0
            .iter()
            .map(decode_title)
            .collect();
        Some(Self {
            version,
            titles,
            icon_rgba: decode_icon(&data[0x20..0x220], &data[0x220..0x240], false, false),
            animation: (version == 0x103)
                .then(|| decode_animation(&bytes[0x1240..0x23c0]))
                .flatten(),
        })
    }

    /// Decode the animation in an extracted DSiWare `banner.sav`.
    #[must_use]
    pub fn parse_save(bytes: &[u8]) -> Option<Vec<AnimationFrame>> {
        if bytes.len() != 0x4000 || u16_at(bytes, 0)? != 0x0103 {
            return None;
        }
        let data = &bytes[0x20..0x11a0];
        if crc16(data) != u16_at(bytes, 8)? {
            return None;
        }
        decode_animation(data)
    }
}

fn decode_title(slot: &[u8; 0x100]) -> String {
    let words = slot
        .as_chunks::<2>()
        .0
        .iter()
        .copied()
        .map(u16::from_le_bytes)
        .take_while(|&word| word != 0);
    char::decode_utf16(words)
        .collect::<Result<String, _>>()
        .unwrap_or_default()
}

fn decode_animation(bytes: &[u8]) -> Option<Vec<AnimationFrame>> {
    let mut frames = Vec::new();
    for pair in bytes[0x1100..0x1180].as_chunks::<2>().0 {
        let [ticks, selectors] = *pair;
        if ticks == 0 {
            break;
        }
        let bitmap = usize::from(selectors & 7) * 0x200;
        let palette = 0x1000 + usize::from((selectors >> 3) & 7) * 0x20;
        frames.push(AnimationFrame {
            duration_ticks: ticks,
            rgba: decode_icon(
                &bytes[bitmap..bitmap + 0x200],
                &bytes[palette..palette + 0x20],
                selectors & 0x40 != 0,
                selectors & 0x80 != 0,
            ),
        });
    }
    (!frames.is_empty()).then_some(frames)
}

fn decode_icon(bitmap: &[u8], colors: &[u8], flip_x: bool, flip_y: bool) -> Vec<u8> {
    let mut palette = [[0u8; 4]; 16];
    for (entry, pair) in palette.iter_mut().zip(colors.as_chunks::<2>().0).skip(1) {
        let color = u16::from_le_bytes(*pair);
        let channel = |shift: u32| {
            let v = ((color >> shift) & 31) as u8;
            (v << 3) | (v >> 2)
        };
        *entry = [channel(0), channel(5), channel(10), 255];
    }
    let mut rgba = Vec::with_capacity(32 * 32 * 4);
    for row in 0..32 {
        let y = if flip_y { 31 - row } else { row };
        for col in 0..32 {
            let x = if flip_x { 31 - col } else { col };
            let tile = (y / 8) * 4 + x / 8;
            let pair = bitmap[tile * 32 + (y % 8) * 4 + (x % 8) / 2];
            let index = (pair >> (4 * (x & 1))) & 15;
            rgba.extend_from_slice(&palette[usize::from(index)]);
        }
    }
    rgba
}
