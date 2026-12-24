//! A parsed cartridge image and its memory layout.

use crate::error::{Error, Result};

/// First address of the cartridge window.
pub const WINDOW_START: u32 = 0x4000;
/// One past the last address of the cartridge window.
pub const WINDOW_END: u32 = 0xC000;
/// The jump targets a code scan must see before a 16 KiB image is judged.
pub const MIN_JUMPS: u32 = 2;

/// The image kinds.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// 4 KiB at `$B000`, mirrored up to `$BFFF`.
    Rom4k,
    /// 8 KiB at `$A000`, mirrored down to `$4000`.
    Rom8k,
    /// 16 KiB, either one chip at `$8000` or two 8 KiB chips.
    Rom16k,
    /// 32 KiB at `$4000`.
    Rom32k,
    /// 40 KiB: two 4 KiB windows at `$4000` and `$5000`, each picking one of
    /// four banks, and a fixed 8 KiB at `$8000` mirrored at `$A000`.
    Bank40k,
}

/// How a 16 KiB image is chipped.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Chips {
    /// One 16 KiB chip at `$8000-$BFFF`.
    One,
    /// Two 8 KiB chips: the first at `$4000` (mirrored at `$6000`), the
    /// second at `$8000` (mirrored at `$A000`).
    Two,
}

/// Where the layout came from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Source {
    /// Fixed by the image size alone.
    Size,
    /// Judged from the code bytes.
    Evidence,
    /// Chosen by the user.
    Override,
}

impl Source {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Source::Size => "size",
            Source::Evidence => "evidence",
            Source::Override => "override",
        }
    }
}

/// The memory layout.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Layout {
    /// The image kind.
    pub kind: Kind,
    /// The chips, for a 16 KiB image.
    pub chips: Option<Chips>,
    /// The first address the image is loaded at.
    pub load_addr: u16,
    /// The number of switchable banks (1 when none).
    pub banks: usize,
    /// How many times the image repeats through the window.
    pub mirrors: usize,
    /// The bank-select hotspots of a 40 KiB image.
    pub hotspots: Vec<(u16, u16)>,
    /// Whether another layout fits as well.
    pub ambiguous: bool,
    /// Why.
    pub reasons: Vec<String>,
    /// Where it came from.
    pub source: Source,
}

/// A parsed image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Cartridge {
    /// The image length.
    pub len: usize,
    /// The layout.
    pub layout: Layout,
    /// The reset vector, the last two bytes read little-endian.
    pub reset: u16,
}

fn kind_of(len: usize) -> Result<Kind> {
    match len {
        4096 => Ok(Kind::Rom4k),
        8192 => Ok(Kind::Rom8k),
        16384 => Ok(Kind::Rom16k),
        32768 => Ok(Kind::Rom32k),
        40960 => Ok(Kind::Bank40k),
        n => Err(Error::UnknownSize(n)),
    }
}

fn jump_targets(rom: &[u8]) -> [u32; 16] {
    let mut n = [0u32; 16];
    for w in rom.windows(3) {
        if w[0] == 0x20 || w[0] == 0x4C {
            n[usize::from(w[2] >> 4)] += 1;
        }
    }
    n
}

fn chips_of(rom: &[u8], reasons: &mut Vec<String>) -> (Chips, Source, bool) {
    let j = jump_targets(rom);
    let low: u32 = j[4..8].iter().sum();
    let high: u32 = j[8..12].iter().sum();
    if low >= MIN_JUMPS {
        reasons.push(format!(
            "{low} JSR/JMP targets in $4000-$7FFF, where only a two-chip board has ROM"
        ));
        return (Chips::Two, Source::Evidence, false);
    }
    if high >= MIN_JUMPS {
        reasons.push(format!(
            "{high} JSR/JMP targets in $8000-$BFFF and none in $4000-$7FFF"
        ));
        return (Chips::One, Source::Evidence, false);
    }
    reasons.push("no jump targets decide it; one chip assumed".into());
    if rom[..8192] == rom[8192..] {
        reasons.push("the two 8 KiB halves are identical".into());
    }
    (Chips::One, Source::Size, true)
}

fn hotspots() -> Vec<(u16, u16)> {
    vec![(0x4FF6, 0x4FF9), (0x5FF6, 0x5FF9)]
}

/// Parse a layout name for the override: `one-chip`, `two-chip`, or a size
/// kind (`4k`, `8k`, `16k`, `32k`, `40k`).
fn parse_override(name: &str, len: usize) -> Result<(Kind, Option<Chips>)> {
    let n = name.to_ascii_lowercase();
    let (kind, chips) = match n.as_str() {
        "4k" => (Kind::Rom4k, None),
        "8k" => (Kind::Rom8k, None),
        "16k" | "one-chip" => (Kind::Rom16k, Some(Chips::One)),
        "two-chip" => (Kind::Rom16k, Some(Chips::Two)),
        "32k" => (Kind::Rom32k, None),
        "40k" => (Kind::Bank40k, None),
        _ => return Err(Error::UnknownLayout(name.to_owned())),
    };
    if kind_of(len).ok() != Some(kind) {
        return Err(Error::SizeMismatch {
            layout: name.to_owned(),
            len,
        });
    }
    Ok((kind, chips))
}

impl Cartridge {
    /// Parse an image. `override_layout` is a layout name that replaces
    /// the chip judgement.
    ///
    /// # Errors
    ///
    /// The image is empty, of an unknown size, or the override does not fit.
    pub fn parse(image: &[u8], override_layout: Option<&str>) -> Result<Cartridge> {
        if image.is_empty() {
            return Err(Error::Empty);
        }
        let mut kind = kind_of(image.len())?;
        let mut reasons = vec![format!("{} bytes", image.len())];
        let mut source = Source::Size;
        let mut ambiguous = false;
        let mut chips = None;
        if let Some(name) = override_layout {
            let (k, c) = parse_override(name, image.len())?;
            kind = k;
            chips = c;
            source = Source::Override;
            reasons.push(format!("layout {name} given explicitly"));
        } else if kind == Kind::Rom16k {
            let (c, s, a) = chips_of(image, &mut reasons);
            chips = Some(c);
            source = s;
            ambiguous = a;
        }
        let (load_addr, banks, mirrors) = match kind {
            Kind::Rom4k => (0xB000, 1, 4),
            Kind::Rom8k => (0xA000, 1, 4),
            Kind::Rom16k => match chips {
                Some(Chips::Two) => (0x4000, 1, 2),
                _ => (0x8000, 1, 1),
            },
            Kind::Rom32k => (0x4000, 1, 1),
            Kind::Bank40k => (0x4000, 4, 1),
        };
        let hot = if kind == Kind::Bank40k {
            hotspots()
        } else {
            Vec::new()
        };
        let reset = u16::from_le_bytes([image[image.len() - 2], image[image.len() - 1]]);
        Ok(Cartridge {
            len: image.len(),
            layout: Layout {
                kind,
                chips,
                load_addr,
                banks,
                mirrors,
                hotspots: hot,
                ambiguous,
                reasons,
                source,
            },
            reset,
        })
    }
}
