//! Detection across floppy and hard disk images.

use crate::disk::{HddFormat, HddImage};
use crate::error::{FloppyError, HddError};
use crate::floppy::{FloppyFormat, FloppyImage, detect_floppy_format};
use crate::nhd::NHD_SIGNATURE;

/// The detected kind of a disk image file.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ImageKind {
    /// A floppy image.
    Floppy(FloppyFormat),
    /// A hard disk image.
    Hdd(HddFormat),
}

/// A parsed disk image of either kind.
#[derive(Debug, Clone)]
pub enum Image {
    /// A floppy image.
    Floppy(Box<FloppyImage>),
    /// A hard disk image.
    Hdd(Box<HddImage>),
}

impl Image {
    /// Serialises the image back to the bytes of its format.
    #[must_use]
    pub fn to_bytes(&self) -> Vec<u8> {
        match self {
            Image::Floppy(image) => image.to_bytes(),
            Image::Hdd(image) => image.to_bytes(),
        }
    }
}

fn hdd_of_extension(extension: &str) -> Option<HddFormat> {
    match extension {
        "nhd" => Some(HddFormat::Nhd),
        "hdi" => Some(HddFormat::Hdi),
        "thd" => Some(HddFormat::Thd),
        "h0" | "h1" | "h2" | "h3" | "h4" => Some(HddFormat::Raw),
        "hdd" => Some(HddFormat::AtFlat),
        _ => None,
    }
}

/// Detects the kind and format of a disk image from its bytes and an optional
/// file extension hint. The NHD signature wins, then a hard disk extension,
/// then the floppy detection, then a headered HDI that parses in full.
pub fn detect_image(data: &[u8], extension: Option<&str>) -> Result<ImageKind, FloppyError> {
    if data.len() >= NHD_SIGNATURE.len() && data[..NHD_SIGNATURE.len()] == NHD_SIGNATURE[..] {
        return Ok(ImageKind::Hdd(HddFormat::Nhd));
    }
    let extension = extension.map(str::to_ascii_lowercase);
    if let Some(format) = extension.as_deref().and_then(hdd_of_extension) {
        return Ok(ImageKind::Hdd(format));
    }
    match detect_floppy_format(data, extension.as_deref()) {
        Ok(format) => Ok(ImageKind::Floppy(format)),
        Err(error) => {
            if HddImage::from_hdi(data).is_ok_and(|image| image.to_bytes().len() == data.len()) {
                Ok(ImageKind::Hdd(HddFormat::Hdi))
            } else {
                Err(error)
            }
        }
    }
}

/// An error of [`load_image`].
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ImageError {
    /// A floppy image failed to parse.
    Floppy(FloppyError),
    /// A hard disk image failed to parse.
    Hdd(HddError),
}

impl std::fmt::Display for ImageError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            ImageError::Floppy(error) => write!(f, "{error}"),
            ImageError::Hdd(error) => write!(f, "{error}"),
        }
    }
}

impl std::error::Error for ImageError {}

/// Detects and parses a disk image. A buffer of concatenated D88 images
/// loads its first disk.
pub fn load_image(data: &[u8], extension: Option<&str>) -> Result<Image, ImageError> {
    match detect_image(data, extension).map_err(ImageError::Floppy)? {
        ImageKind::Floppy(format) => crate::floppy::load_floppy_image(data, extension)
            .map(|image| {
                debug_assert_eq!(image.format.name(), format.name());
                Image::Floppy(Box::new(image))
            })
            .map_err(ImageError::Floppy),
        ImageKind::Hdd(_) => crate::disk::load_hdd_image(extension, data)
            .or_else(|error| {
                if extension.is_none() {
                    HddImage::from_hdi(data)
                } else {
                    Err(error)
                }
            })
            .map(|image| Image::Hdd(Box::new(image)))
            .map_err(ImageError::Hdd),
    }
}
