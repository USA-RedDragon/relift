//! The error types of the image parsers.

use std::fmt;

use crate::d88::D88Error;
use crate::dim::DimError;
use crate::fdi::FdiError;
use crate::hdm::HdmError;
use crate::img::ImgError;
use crate::msa::MsaError;
use crate::nfd::NfdError;
use crate::st::StError;
use crate::two_d::TwoDError;
use crate::xdf::XdfError;

/// Error type for floppy image parsing.
#[derive(Debug, Clone, PartialEq, Eq)]
#[non_exhaustive]
pub enum FloppyError {
    /// D88 format parsing error.
    D88(D88Error),
    /// HDM format parsing error.
    Hdm(HdmError),
    /// NFD format parsing error.
    Nfd(NfdError),
    /// 2D format parsing error.
    TwoD(TwoDError),
    /// DIM format parsing error.
    Dim(DimError),
    /// XDF format parsing error.
    Xdf(XdfError),
    /// IMG format parsing error.
    Img(ImgError),
    /// FDI format parsing error.
    Fdi(FdiError),
    /// DSK or Extended DSK parsing error.
    Edsk(crate::edsk::EdskError),
    /// The image does not fit the runtime's track model.
    Tracks(crate::tracks::TracksError),
    /// Atari ST raw sector format parsing error.
    St(StError),
    /// Atari ST MSA format parsing error.
    Msa(MsaError),
    /// Atari ST Pasti STX format parsing error.
    Stx(crate::stx::StxError),
    /// The bytes and the extension hint match no supported floppy format.
    UnrecognizedFormat,
}

impl fmt::Display for FloppyError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            FloppyError::D88(err) => write!(f, "{err}"),
            FloppyError::Hdm(err) => write!(f, "{err}"),
            FloppyError::Nfd(err) => write!(f, "{err}"),
            FloppyError::TwoD(err) => write!(f, "{err}"),
            FloppyError::Dim(err) => write!(f, "{err}"),
            FloppyError::Xdf(err) => write!(f, "{err}"),
            FloppyError::Img(err) => write!(f, "{err}"),
            FloppyError::Fdi(err) => write!(f, "{err}"),
            FloppyError::Edsk(err) => write!(f, "{err}"),
            FloppyError::Tracks(err) => write!(f, "{err}"),
            FloppyError::St(err) => write!(f, "{err}"),
            FloppyError::Msa(err) => write!(f, "{err}"),
            FloppyError::Stx(err) => write!(f, "{err}"),
            FloppyError::UnrecognizedFormat => write!(f, "unrecognized floppy image format"),
        }
    }
}

impl std::error::Error for FloppyError {}

/// Error type for HDD image parsing.
#[derive(Debug, Clone, PartialEq, Eq)]
#[non_exhaustive]
pub enum HddError {
    /// Image data too small for the format header.
    TooSmall {
        /// Format name.
        format: &'static str,
        /// Minimum required size.
        minimum: usize,
        /// Actual data size.
        actual: usize,
    },
    /// File signature does not match expected value.
    InvalidSignature {
        /// Format name.
        format: &'static str,
        /// Expected signature string.
        expected: &'static str,
    },
    /// A geometry field has an invalid value.
    InvalidGeometry {
        /// Which field is invalid.
        field: &'static str,
        /// The invalid value.
        value: u32,
    },
    /// Image data is shorter than the geometry requires.
    DataTruncated {
        /// Expected minimum file size.
        expected: usize,
        /// Actual file size.
        actual: usize,
    },
    /// The bytes and the extension hint match no supported HDD format.
    UnrecognizedFormat,
}

impl fmt::Display for HddError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            HddError::TooSmall {
                format,
                minimum,
                actual,
            } => write!(
                f,
                "{format} image too small: need at least {minimum} bytes, got {actual}"
            ),
            HddError::InvalidSignature { format, expected } => {
                write!(
                    f,
                    "{format} image has invalid signature, expected {expected}"
                )
            }
            HddError::InvalidGeometry { field, value } => {
                write!(f, "invalid HDD geometry: {field} = {value}")
            }
            HddError::DataTruncated { expected, actual } => {
                write!(
                    f,
                    "HDD image data truncated: expected {expected} bytes, got {actual}"
                )
            }
            HddError::UnrecognizedFormat => write!(f, "unrecognized HDD image format"),
        }
    }
}

impl std::error::Error for HddError {}
