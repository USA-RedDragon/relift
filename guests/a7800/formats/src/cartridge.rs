//! A parsed image: header, ROM and the memory layout the mapper implies.

use crate::error::{Error, Result};
use crate::header::{HEADER_LEN, Header, Mapper};

/// Where the layout came from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Source {
    /// The `.a78` header.
    Header,
    /// The ROM size alone, for a headerless image.
    Size,
    /// Chosen by the user.
    Override,
}

impl Source {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Source::Header => "header",
            Source::Size => "size",
            Source::Override => "override",
        }
    }
}

/// The memory layout of the ROM.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Layout {
    /// The mapper.
    pub mapper: Mapper,
    /// The number of banks (1 when none).
    pub banks: usize,
    /// The size of one bank in bytes.
    pub bank_size: usize,
    /// The address the ROM is loaded at, for a linear image.
    pub load_addr: Option<u32>,
    /// The switchable window, for the SuperGame board.
    pub window: Option<(u32, u32)>,
    /// The fixed window, for the SuperGame board.
    pub fixed: Option<(u32, u32)>,
    /// Another mapper fits as well.
    pub ambiguous: bool,
    /// The other mappers that fit.
    pub alternatives: Vec<Mapper>,
    /// Why.
    pub reasons: Vec<String>,
    /// Where it came from.
    pub source: Source,
}

/// A parsed image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Cartridge {
    /// The file length.
    pub len: usize,
    /// The header, when the file has one.
    pub header: Option<Header>,
    /// Offset of the ROM in the file.
    pub rom_offset: usize,
    /// Length of the ROM in bytes.
    pub rom_len: usize,
    /// The layout.
    pub layout: Layout,
}

fn size_fits(mapper: Mapper, len: usize) -> bool {
    match mapper {
        Mapper::Linear => matches!(len, 8192 | 16384 | 32768 | 49152),
        Mapper::SuperGame => len >= 65536 && len.is_multiple_of(16384) && len <= 524_288,
        Mapper::Activision => len == 131_072,
        Mapper::Absolute => len == 65536,
        Mapper::Souper => matches!(len, 262_144 | 524_288),
    }
}

fn guess(len: usize, reasons: &mut Vec<String>) -> Result<(Mapper, Vec<Mapper>)> {
    let mapper = match len {
        8192 | 16384 | 32768 | 49152 => Mapper::Linear,
        65536 => Mapper::Absolute,
        n if n >= 65536 && n.is_multiple_of(16384) && n <= 524_288 => Mapper::SuperGame,
        n => return Err(Error::UnknownSize(n)),
    };
    let alt: Vec<Mapper> = Mapper::ALL
        .into_iter()
        .filter(|&m| m != mapper && size_fits(m, len))
        .collect();
    reasons.push(format!("{len} bytes fit {}", mapper.name()));
    Ok((mapper, alt))
}

impl Cartridge {
    /// Parse an image. `override_mapper` names a mapper that replaces the
    /// header's or the size's choice.
    ///
    /// # Errors
    ///
    /// The image is empty, truncated, of an unknown size, or the override
    /// does not fit.
    pub fn parse(image: &[u8], override_mapper: Option<&str>) -> Result<Cartridge> {
        if image.is_empty() {
            return Err(Error::Empty);
        }
        let header = Header::parse(image);
        let mut reasons = Vec::new();
        let (rom_offset, rom_len) = match &header {
            Some(h) => {
                let present = image.len() - HEADER_LEN;
                let declared = h.rom_size as usize;
                if declared > present {
                    return Err(Error::Truncated { declared, present });
                }
                reasons.push(format!("header version {}", h.version));
                let used = if declared == 0 { present } else { declared };
                if used < present {
                    reasons.push(format!("{} trailing bytes ignored", present - used));
                }
                (HEADER_LEN, used)
            }
            None => {
                reasons.push("no .a78 header".into());
                (0, image.len())
            }
        };
        let mut source = if header.is_some() {
            Source::Header
        } else {
            Source::Size
        };
        let (mut mapper, mut alternatives) = match &header {
            Some(h) => {
                reasons.push(format!("header mapper {}", h.mapper.name()));
                (h.mapper, Vec::new())
            }
            None => guess(rom_len, &mut reasons)?,
        };
        if let Some(name) = override_mapper {
            let m = Mapper::from_name(name).ok_or_else(|| Error::UnknownMapper(name.to_owned()))?;
            if !size_fits(m, rom_len) {
                return Err(Error::SizeMismatch {
                    mapper: name.to_owned(),
                    len: rom_len,
                });
            }
            mapper = m;
            alternatives.clear();
            source = Source::Override;
            reasons.push(format!("mapper {name} given explicitly"));
        }
        if header.is_none() && source != Source::Override && !alternatives.is_empty() {
            reasons.push("another mapper takes this size".into());
        }
        let layout = layout_of(mapper, rom_len, alternatives, reasons, source)?;
        Ok(Cartridge {
            len: image.len(),
            header,
            rom_offset,
            rom_len,
            layout,
        })
    }
}

fn layout_of(
    mapper: Mapper,
    len: usize,
    alternatives: Vec<Mapper>,
    reasons: Vec<String>,
    source: Source,
) -> Result<Layout> {
    let ambiguous = !alternatives.is_empty();
    let (banks, bank_size, load_addr, window, fixed) = match mapper {
        Mapper::Linear => (1, len, Some(0x10000 - len as u32), None, None),
        Mapper::SuperGame => (
            len / 16384,
            16384,
            None,
            Some((0x8000, 0xC000)),
            Some((0xC000, 0x10000)),
        ),
        Mapper::Activision => (len / 8192, 8192, None, None, None),
        Mapper::Absolute => (len / 16384, 16384, None, None, None),
        Mapper::Souper => (len / 16384, 16384, None, None, None),
    };
    if len == 0 {
        return Err(Error::Empty);
    }
    Ok(Layout {
        mapper,
        banks,
        bank_size,
        load_addr,
        window,
        fixed,
        ambiguous,
        alternatives,
        reasons,
        source,
    })
}
