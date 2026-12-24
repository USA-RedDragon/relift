//! The `EBOOT.PBP` container.
//!
//! A 40-byte header: the bytes `00 50 42 50` (a NUL then `PBP`), a version
//! word (`0x00010000`, or `0x00010001` on some files) and eight little-endian
//! file offsets in a fixed order: `PARAM.SFO`, `ICON0.PNG`, `ICON1.PMF`,
//! `PIC0.PNG`, `PIC1.PNG`, `SND0.AT3`, `DATA.PSP`, `DATA.PSAR`. Each part
//! runs to the next offset; the last runs to the end of the file. An empty
//! part has equal consecutive offsets.

use crate::bytes::{guard_encrypted, u32_at};
use crate::error::{Error, Result};

const HEADER: usize = 40;

/// The parts of a PBP, in file order.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Part {
    /// `PARAM.SFO`.
    ParamSfo,
    /// `ICON0.PNG`.
    Icon0,
    /// `ICON1.PMF`.
    Icon1,
    /// `PIC0.PNG`.
    Pic0,
    /// `PIC1.PNG`.
    Pic1,
    /// `SND0.AT3`.
    Snd0,
    /// `DATA.PSP`, the executable.
    DataPsp,
    /// `DATA.PSAR`.
    DataPsar,
}

impl Part {
    /// Every part in file order.
    pub const ALL: [Part; 8] = [
        Part::ParamSfo,
        Part::Icon0,
        Part::Icon1,
        Part::Pic0,
        Part::Pic1,
        Part::Snd0,
        Part::DataPsp,
        Part::DataPsar,
    ];

    /// The part's conventional file name.
    pub fn name(self) -> &'static str {
        match self {
            Part::ParamSfo => "PARAM.SFO",
            Part::Icon0 => "ICON0.PNG",
            Part::Icon1 => "ICON1.PMF",
            Part::Pic0 => "PIC0.PNG",
            Part::Pic1 => "PIC1.PNG",
            Part::Snd0 => "SND0.AT3",
            Part::DataPsp => "DATA.PSP",
            Part::DataPsar => "DATA.PSAR",
        }
    }
}

/// A parsed PBP over its bytes.
#[derive(Clone, Debug)]
pub struct Pbp<'a> {
    bytes: &'a [u8],
    /// The version word.
    pub version: u32,
    /// The eight offsets.
    pub offsets: [u32; 8],
}

impl<'a> Pbp<'a> {
    /// Reads the header and checks that the offsets ascend inside the file.
    ///
    /// # Errors
    ///
    /// The bytes are not a PBP.
    pub fn parse(bytes: &'a [u8]) -> Result<Self> {
        if bytes.len() < HEADER {
            return Err(Error::TooShort("PBP header"));
        }
        if bytes[..4] != *b"\0PBP" {
            return Err(Error::BadMagic("PBP"));
        }
        let version = u32_at(bytes, 4, "PBP header")?;
        let mut offsets = [0u32; 8];
        for (i, o) in offsets.iter_mut().enumerate() {
            *o = u32_at(bytes, 8 + 4 * i, "PBP header")?;
        }
        let mut prev = HEADER as u32;
        for &o in &offsets {
            if o < prev || o as usize > bytes.len() {
                return Err(Error::Invalid(
                    "PBP offsets are not ascending inside the file",
                ));
            }
            prev = o;
        }
        Ok(Self {
            bytes,
            version,
            offsets,
        })
    }

    /// The bytes of one part (empty when the PBP has none).
    pub fn part(&self, part: Part) -> &'a [u8] {
        let i = part as usize;
        let start = self.offsets[i] as usize;
        let end = self
            .offsets
            .get(i + 1)
            .map_or(self.bytes.len(), |&o| o as usize);
        &self.bytes[start..end]
    }

    /// `DATA.PSP`, the executable; empty on a PBP with only a `DATA.PSAR`.
    pub fn data_psp(&self) -> &'a [u8] {
        self.part(Part::DataPsp)
    }

    /// Fails with [`Error::Encrypted`] or [`Error::SceWrapper`] when
    /// `DATA.PSP` is an encrypted or wrapped executable.
    ///
    /// # Errors
    ///
    /// The executable is not plain.
    pub fn check_plain(&self) -> Result<()> {
        guard_encrypted(self.data_psp())
    }
}
