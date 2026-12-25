//! One entry point for all three formats: the container is recognised from
//! its bytes (a LUIGI magic, a consistent .ROM header, otherwise BIN) and
//! read into the common [`Layout`].

use crate::bin;
use crate::cfg::Cfg;
use crate::error::Result;
use crate::luigi;
use crate::map::{Features, Layout, Preload, Segment};
use crate::rom;

/// The container an image came in.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Format {
    /// BIN with a CFG.
    BinCfg,
    /// BIN with relift's default map.
    Bin,
    /// Intellicart `.ROM`.
    Rom,
    /// CC3 `.ROM`.
    RomCc3,
    /// LUIGI.
    Luigi,
}

impl Format {
    /// The name relift prints.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Format::BinCfg => "bin+cfg",
            Format::Bin => "bin",
            Format::Rom => "rom",
            Format::RomCc3 => "rom-cc3",
            Format::Luigi => "luigi",
        }
    }
}

/// A cartridge read from any of the formats.
#[derive(Debug, Clone)]
pub struct Cartridge {
    /// The container.
    pub format: Format,
    /// The image size in bytes.
    pub len: usize,
    /// The memory and its tables at reset.
    pub layout: Layout,
    /// The segments as the image lists them (empty for LUIGI, whose
    /// hunks are in [`Cartridge::hunks`]).
    pub segments: Vec<Segment>,
    /// The `[preload]` blocks of a BIN+CFG.
    pub preloads: Vec<Preload>,
    /// LUIGI data hunks: cartridge address and word count.
    pub hunks: Vec<(u32, usize)>,
    /// What the program asks for.
    pub features: Features,
    /// The title from the metadata, if any.
    pub title: Option<String>,
    /// Why the result is what it is.
    pub notes: Vec<String>,
}

impl Cartridge {
    /// Read an image; `cfg` is the text of the CFG beside a BIN (ignored
    /// for .ROM and LUIGI, which carry their own map).
    ///
    /// # Errors
    ///
    /// The image or CFG does not parse.
    pub fn parse(bytes: &[u8], cfg: Option<&str>) -> Result<Cartridge> {
        if luigi::sniff(bytes) {
            let l = luigi::parse(bytes)?;
            let title = l
                .meta
                .iter()
                .find(|m| m.tag == 0)
                .map(|m| String::from_utf8_lossy(&m.value).into_owned());
            let mut notes = l.notes;
            notes.insert(0, format!("LUIGI version {}", l.version));
            return Ok(Cartridge {
                format: Format::Luigi,
                len: bytes.len(),
                layout: l.layout,
                segments: Vec::new(),
                preloads: Vec::new(),
                hunks: l.hunks,
                features: l.features,
                title,
                notes,
            });
        }
        if rom::sniff(bytes) {
            let r = rom::parse(bytes)?;
            return Ok(Cartridge {
                format: if r.cc3 { Format::RomCc3 } else { Format::Rom },
                len: bytes.len(),
                layout: r.layout,
                segments: r.segments,
                preloads: Vec::new(),
                hunks: Vec::new(),
                features: r.features,
                title: r.title,
                notes: r.notes,
            });
        }
        let parsed = cfg.map(Cfg::parse).transpose()?;
        let p = bin::place(bytes, parsed.as_ref())?;
        let title = parsed
            .as_ref()
            .and_then(|c| c.var("name"))
            .map(str::to_string);
        Ok(Cartridge {
            format: if parsed.is_some() {
                Format::BinCfg
            } else {
                Format::Bin
            },
            len: bytes.len(),
            layout: p.layout,
            segments: p.segments,
            preloads: p.preloads,
            hunks: Vec::new(),
            features: p.features,
            title,
            notes: p.notes,
        })
    }
}
