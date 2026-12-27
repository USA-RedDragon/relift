//! A ROM image read through bank-qualified locations.

use relift_gb_formats::banks::RomMap;

use crate::loc::Loc;

/// Read access to the code bytes of an image.
pub struct Image<'a> {
    rom: &'a [u8],
    pub map: RomMap,
}

impl<'a> Image<'a> {
    /// Wrap `rom`.
    #[must_use]
    pub fn new(rom: &'a [u8]) -> Image<'a> {
        Image {
            rom,
            map: RomMap::for_rom(rom),
        }
    }

    /// The bytes from `loc` to the end of the bank window it is in, or
    /// `None` when `loc` is not in ROM or the image is too short.
    #[must_use]
    pub fn fetch(&self, loc: Loc) -> Option<&'a [u8]> {
        let start = self.map.offset(usize::from(loc.bank), loc.addr)?;
        let len = usize::from(self.map.end(loc.addr) - loc.addr);
        let end = start.checked_add(len)?.min(self.rom.len());
        self.rom.get(start..end).filter(|s| !s.is_empty())
    }
}
