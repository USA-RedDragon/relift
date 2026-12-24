//! A parsed cartridge image.

use crate::container::{Container, deinterleave};
use crate::error::{Error, Result};
use crate::header::Header;
use crate::mapper::MapperDecision;
use crate::system::{System, detect};

/// A cartridge image: the container, the ROM bytes, the header, the
/// console and the mapper guess.
#[derive(Clone, Debug)]
pub struct Cartridge {
    /// How the file stores the ROM.
    pub container: Container,
    /// The bytes of the file.
    pub image_bytes: usize,
    /// The ROM as the 68000 sees it.
    pub rom: Vec<u8>,
    /// The decoded header.
    pub header: Header,
    /// The console.
    pub system: System,
    /// What decided the console.
    pub system_reason: &'static str,
    /// The mapper guess.
    pub mapper: MapperDecision,
}

impl Cartridge {
    /// Read `image`; `extension` (`bin`, `smd`, with or without the dot)
    /// breaks ties when the container is not obvious from the bytes.
    ///
    /// # Errors
    ///
    /// The image is empty or shorter than the vectors and header.
    pub fn parse(image: &[u8], extension: Option<&str>) -> Result<Cartridge> {
        if image.is_empty() {
            return Err(Error::Empty);
        }
        let container = Container::detect(image, extension);
        let rom = match container {
            Container::Raw => image.to_vec(),
            Container::Smd => deinterleave(image),
        };
        let header = Header::parse(&rom)?;
        let (system, system_reason) = detect(&header.system_type, &rom);
        let mapper = MapperDecision::guess(rom.len(), &header);
        Ok(Cartridge {
            container,
            image_bytes: image.len(),
            rom,
            header,
            system,
            system_reason,
            mapper,
        })
    }
}
