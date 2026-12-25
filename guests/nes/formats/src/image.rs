//! Detection of an image by its content.

use crate::error::{Error, Result};
use crate::fds::Fds;
use crate::ines::Ines;
use crate::unif::Unif;

/// The format of an image.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// iNES 1.0, archaic iNES or NES 2.0.
    Ines,
    /// UNIF.
    Unif,
    /// FDS, with or without a header.
    Fds,
    /// QD.
    Qd,
}

impl Kind {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Kind::Ines => "ines",
            Kind::Unif => "unif",
            Kind::Fds => "fds",
            Kind::Qd => "qd",
        }
    }
}

/// A parsed image of any of the formats.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Image {
    /// An iNES or NES 2.0 cartridge.
    Ines(Box<Ines>),
    /// A UNIF cartridge.
    Unif(Box<Unif>),
    /// A disk image.
    Disk(Fds),
}

impl Image {
    /// The format of `image`, from its magic or, for a disk, its size.
    ///
    /// # Errors
    ///
    /// The image is empty or none of the formats.
    pub fn detect(image: &[u8]) -> Result<Kind> {
        if image.is_empty() {
            return Err(Error::Empty);
        }
        if Ines::present(image) {
            Ok(Kind::Ines)
        } else if Unif::present(image) {
            Ok(Kind::Unif)
        } else if Fds::present(image) {
            Ok(Kind::Fds)
        } else {
            match Fds::size_fits(image.len()) {
                Some(crate::fds::Container::Qd) => Ok(Kind::Qd),
                Some(_) => Ok(Kind::Fds),
                None => Err(Error::UnknownFormat),
            }
        }
    }

    /// Detect and parse `image`.
    ///
    /// # Errors
    ///
    /// The image is none of the formats, or its format reader refuses it.
    pub fn parse(image: &[u8]) -> Result<Image> {
        match Image::detect(image)? {
            Kind::Ines => Ines::parse(image).map(|c| Image::Ines(Box::new(c))),
            Kind::Unif => Unif::parse(image).map(|c| Image::Unif(Box::new(c))),
            Kind::Fds | Kind::Qd => Fds::parse(image).map(Image::Disk),
        }
    }

    /// The format.
    #[must_use]
    pub fn kind(&self) -> Kind {
        match self {
            Image::Ines(_) => Kind::Ines,
            Image::Unif(_) => Kind::Unif,
            Image::Disk(d) if d.container == crate::fds::Container::Qd => Kind::Qd,
            Image::Disk(_) => Kind::Fds,
        }
    }
}
