//! The cartridge header and the flash layout.

use crate::error::{Error, Result};

/// Length of the header.
pub const LEN: usize = 0x30;
/// Length of the license string.
pub const LICENSE_LEN: usize = 28;
/// The license string of an original cartridge.
pub const COPYRIGHT: [u8; 28] = *b"COPYRIGHT BY SNK CORPORATION";
/// The license string of a third-party cartridge.
pub const LICENSED: [u8; 28] = *b" LICENSED BY SNK CORPORATION";
/// Size of one flash chip at most, in bytes (16 Mbit).
pub const CHIP_MAX: usize = 2 * 1024 * 1024;

/// Which license string the image carries.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum License {
    /// `COPYRIGHT BY SNK CORPORATION`.
    Copyright,
    /// ` LICENSED BY SNK CORPORATION`.
    Licensed,
}

impl License {
    /// The text of the license string.
    #[must_use]
    pub fn text(self) -> &'static str {
        match self {
            License::Copyright => "COPYRIGHT BY SNK CORPORATION",
            License::Licensed => " LICENSED BY SNK CORPORATION",
        }
    }
}

/// The system flag at `0x23`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum System {
    /// `0x00`: monochrome.
    Mono,
    /// `0x10`: color.
    Color,
    /// Any other value, attached.
    Other(u8),
}

impl System {
    /// The system a flag byte names.
    #[must_use]
    pub fn from_flag(b: u8) -> System {
        match b {
            0x00 => System::Mono,
            0x10 => System::Color,
            o => System::Other(o),
        }
    }

    /// A short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            System::Mono => "ngp",
            System::Color => "ngpc",
            System::Other(_) => "unknown",
        }
    }
}

/// The flash chips an image is split over.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Layout {
    /// Image size in bytes.
    pub bytes: usize,
    /// Image size in Mbit.
    pub mbit: usize,
    /// Size of the first chip (at `$200000`).
    pub chip0: usize,
    /// Size of the second chip (at `$800000`); 0 when there is one.
    pub chip1: usize,
}

impl Layout {
    /// The layout of an image of `len` bytes.
    ///
    /// # Errors
    ///
    /// `len` is not 4, 8, 16 or 32 Mbit.
    pub fn of(len: usize) -> Result<Layout> {
        let mbit = len * 8 / (1024 * 1024);
        if !matches!(mbit, 4 | 8 | 16 | 32) || !len.is_multiple_of(512 * 1024) {
            return Err(Error::BadSize(len));
        }
        Ok(Layout {
            bytes: len,
            mbit,
            chip0: len.min(CHIP_MAX),
            chip1: len - len.min(CHIP_MAX),
        })
    }
}

/// A decoded header with its layout.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// The license string.
    pub license: License,
    /// The startup address at `0x1C`.
    pub startup: u32,
    /// The software id at `0x20`.
    pub software_id: u16,
    /// The version byte at `0x22`.
    pub version: u8,
    /// The system flag byte at `0x23`.
    pub system_flag: u8,
    /// The system the flag names.
    pub system: System,
    /// The title at `0x24`, trimmed of NUL and spaces.
    pub title: String,
    /// The flash layout.
    pub layout: Layout,
}

impl Header {
    /// Parse an image.
    ///
    /// # Errors
    ///
    /// The image is too short, has a bad size or no license string.
    pub fn parse(image: &[u8]) -> Result<Header> {
        if image.len() < LEN {
            return Err(Error::TooShort(image.len()));
        }
        let layout = Layout::of(image.len())?;
        let license = match &image[..LICENSE_LEN] {
            s if s == COPYRIGHT => License::Copyright,
            s if s == LICENSED => License::Licensed,
            _ => return Err(Error::BadLicense),
        };
        let title: String = image[0x24..0x30]
            .iter()
            .map(|&b| {
                if (0x20..0x7F).contains(&b) {
                    b as char
                } else {
                    ' '
                }
            })
            .collect();
        Ok(Header {
            license,
            startup: u32::from_le_bytes([image[0x1C], image[0x1D], image[0x1E], image[0x1F]]),
            software_id: u16::from_le_bytes([image[0x20], image[0x21]]),
            version: image[0x22],
            system_flag: image[0x23],
            system: System::from_flag(image[0x23]),
            title: title.trim().to_string(),
            layout,
        })
    }
}
