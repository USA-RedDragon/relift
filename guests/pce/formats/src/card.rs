//! A parsed HuCard image and its bank map.

use crate::error::{Error, Result};

/// The size of one bank.
pub const BANK_SIZE: usize = 8192;
/// The length of a copier header.
pub const COPIER_LEN: usize = 512;
/// The number of banks a card can map: `$00-$7F`.
pub const MAX_BANKS: usize = 128;
/// The size of a Street Fighter II style image.
pub const SF2_LEN: usize = 2_621_440;

/// The console the card is for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum System {
    /// PC Engine or TurboGrafx-16.
    Pce,
    /// SuperGrafx.
    SuperGrafx,
}

impl System {
    /// The short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            System::Pce => "pce",
            System::SuperGrafx => "supergrafx",
        }
    }
}

/// How the card maps its ROM.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Mapper {
    /// 8 KiB banks `$00-$7F` straight from the image, mirrored.
    Plain,
    /// The first 512 KiB at `$00-$3F`, and at `$40-$7F` one of four more
    /// 512 KiB blocks picked by a write to `$1FF0-$1FF3`.
    StreetFighter2,
}

impl Mapper {
    /// The short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Mapper::Plain => "plain",
            Mapper::StreetFighter2 => "sf2",
        }
    }
}

/// Choices that replace what the reader would decide.
#[derive(Clone, Copy, Debug, Default)]
pub struct Options {
    /// Treat the image as bit-reversed (`Some(true)`) or not.
    pub reversed: Option<bool>,
    /// The console.
    pub system: Option<System>,
}

/// A parsed card.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Card {
    /// The file length.
    pub file_len: usize,
    /// Whether a 512-byte copier header was found and skipped.
    pub copier_header: bool,
    /// Whether the bytes had their bits reversed.
    pub reversed: bool,
    /// The console.
    pub system: System,
    /// The mapper.
    pub mapper: Mapper,
    /// The number of 8 KiB banks in the ROM.
    pub banks: usize,
    /// The reset vector of the first bank.
    pub reset: u16,
    /// Whether the vectors left room for doubt.
    pub ambiguous: bool,
    /// Why.
    pub reasons: Vec<String>,
}

fn vectors(rom: &[u8]) -> [u16; 5] {
    let at = BANK_SIZE - 10;
    let mut v = [0u16; 5];
    for (i, x) in v.iter_mut().enumerate() {
        *x = u16::from_le_bytes([rom[at + i * 2], rom[at + i * 2 + 1]]);
    }
    v
}

fn score(rom: &[u8]) -> usize {
    vectors(rom).iter().filter(|&&a| a >= 0xE000).count()
}

impl Card {
    /// Parse an image. `ext` is the lower-case file extension.
    ///
    /// # Errors
    ///
    /// The image is empty, not a whole number of banks, or too large.
    pub fn parse(image: &[u8], ext: Option<&str>, options: Options) -> Result<Card> {
        if image.is_empty() {
            return Err(Error::Empty);
        }
        let mut reasons = Vec::new();
        let copier = image.len() % BANK_SIZE == COPIER_LEN;
        let body = if copier {
            reasons.push("512-byte copier header skipped".into());
            &image[COPIER_LEN..]
        } else {
            image
        };
        if body.is_empty() || !body.len().is_multiple_of(BANK_SIZE) {
            return Err(Error::Unsupported(format!(
                "{} bytes is not a whole number of 8 KiB banks",
                body.len()
            )));
        }
        let plain = score(body);
        let flipped: Vec<u8> = body[..BANK_SIZE].iter().map(|b| b.reverse_bits()).collect();
        let swapped = score(&flipped);
        let mut ambiguous = false;
        let reversed = match options.reversed {
            Some(r) => {
                reasons.push("bit order given explicitly".into());
                r
            }
            None if plain >= 4 => {
                reasons.push(format!("{plain} of 5 vectors point into $E000-$FFFF"));
                false
            }
            None if swapped >= 4 => {
                reasons.push(format!(
                    "{swapped} of 5 vectors point into $E000-$FFFF only with the bits reversed"
                ));
                true
            }
            None => {
                reasons.push(format!(
                    "no clear vector table ({plain} plain, {swapped} reversed)"
                ));
                ambiguous = true;
                swapped > plain
            }
        };
        let first: Vec<u8> = if reversed {
            flipped
        } else {
            body[..BANK_SIZE].to_vec()
        };
        let reset = vectors(&first)[4];
        let banks = body.len() / BANK_SIZE;
        if body.len() > SF2_LEN {
            return Err(Error::Unsupported(format!(
                "{} bytes is larger than any HuCard",
                body.len()
            )));
        }
        let mapper = if body.len() == SF2_LEN {
            reasons.push("2.5 MiB: the Street Fighter II style mapper".into());
            Mapper::StreetFighter2
        } else if banks > MAX_BANKS {
            return Err(Error::Unsupported(format!(
                "{} bytes needs a mapper this crate does not know",
                body.len()
            )));
        } else {
            Mapper::Plain
        };
        let system = match options.system {
            Some(s) => s,
            None if ext == Some("sgx") => {
                reasons.push("the .sgx extension marks a SuperGrafx card".into());
                System::SuperGrafx
            }
            None => System::Pce,
        };
        Ok(Card {
            file_len: image.len(),
            copier_header: copier,
            reversed,
            system,
            mapper,
            banks,
            reset,
            ambiguous,
            reasons,
        })
    }

    /// The ROM with the copier header removed and the bits in normal order.
    #[must_use]
    pub fn normalize(&self, image: &[u8]) -> Vec<u8> {
        let body = if self.copier_header {
            &image[COPIER_LEN..]
        } else {
            image
        };
        if self.reversed {
            body.iter().map(|b| b.reverse_bits()).collect()
        } else {
            body.to_vec()
        }
    }

    /// The ROM bank that CPU-visible bank `logical` (`$00-$7F`) shows with
    /// the SF2 window set to `window` (0-3, ignored by a plain card).
    #[must_use]
    pub fn bank_for(&self, logical: usize, window: usize) -> usize {
        let logical = logical % MAX_BANKS;
        if self.mapper == Mapper::StreetFighter2 {
            return if logical < 0x40 {
                logical
            } else {
                0x40 + (window % 4) * 0x40 + (logical - 0x40)
            };
        }
        let n = self.banks;
        let size = n.next_power_of_two();
        let b = logical % size;
        if b >= n { b - (size - n) } else { b }
    }
}
