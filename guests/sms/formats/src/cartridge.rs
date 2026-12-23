//! A parsed cartridge image.

use crate::banks::Layout;
use crate::codemasters::CodemastersHeader;
use crate::coleco::{Banking, ColecoHeader};
use crate::error::Result;
use crate::header::Header;
use crate::mapper::{self, MapperDecision, MapperKind};
use crate::msx::{self, MsxHeader, MsxStores};
use crate::system::{System, SystemSource};

/// An image with its layout, headers, system and mapper guess.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Cartridge {
    /// The size and bank layout.
    pub layout: Layout,
    /// The `TMR SEGA` header, when one is present.
    pub header: Option<Header>,
    /// The Codemasters header, when the ROM reaches `$7FF0`; present does
    /// not mean valid, see [`CodemastersHeader::checksum_ok`].
    pub codemasters: Option<CodemastersHeader>,
    /// The system and where it came from; `None` when neither the header
    /// nor the extension says.
    pub system: Option<(System, SystemSource)>,
    /// The mapper guess.
    pub mapper: MapperDecision,
    /// The ColecoVision header, when the system is ColecoVision and the boot
    /// bytes are valid.
    pub coleco: Option<ColecoHeader>,
    /// The MSX header, when the system is MSX1 and an `AB` header is present.
    pub msx: Option<MsxHeader>,
    /// The MSX bank-register store counts, for an MSX1 cartridge.
    pub msx_stores: Option<MsxStores>,
}

impl Cartridge {
    /// Parse an image. `extension` is the file extension (with or without
    /// the dot), used only when the header does not name the system.
    ///
    /// # Errors
    ///
    /// The image has no ROM bytes or is over 4 MiB.
    pub fn parse(image: &[u8], extension: Option<&str>) -> Result<Cartridge> {
        let layout = Layout::of(image.len())?;
        let rom = &image[layout.rom_start()..];
        let header = Header::find(rom);
        let codemasters = CodemastersHeader::read(rom);
        let from_header = header
            .as_ref()
            .and_then(|h| System::from_region_code(h.region_code))
            .map(|s| (s, SystemSource::Header));
        let coleco_hdr = ColecoHeader::read(rom);
        let msx_hdr = MsxHeader::read(rom);
        let from_ext = extension
            .and_then(System::from_extension)
            .filter(|s| match s {
                System::Msx1 => msx_hdr.is_some(),
                _ => true,
            });
        let from_cart = || {
            if msx_hdr.is_some() {
                Some(System::Msx1)
            } else if coleco_hdr.as_ref().is_some_and(|h| h.start >= 0x8000) {
                Some(System::Coleco)
            } else {
                None
            }
        };
        let system = from_header
            .or_else(|| from_ext.map(|s| (s, SystemSource::Extension)))
            .or_else(|| {
                if extension.and_then(System::from_extension).is_some() {
                    None
                } else {
                    from_cart().map(|s| (s, SystemSource::Cartridge))
                }
            });
        let mut mapper = mapper::detect(rom, codemasters.as_ref());
        let (mut coleco, mut msx, mut msx_stores) = (None, None, None);
        match system {
            Some((System::Coleco, _)) => {
                if let Some(h) = coleco_hdr {
                    if matches!(h.banking, Banking::MegaCart { .. }) {
                        mapper.kind = MapperKind::MegaCart;
                        mapper.reason = format!(
                            "{} KiB: over 32 KiB is a MegaCart",
                            rom.len().div_ceil(1024)
                        );
                    } else {
                        mapper.kind = MapperKind::None;
                        mapper.reason = "at most 32 KiB: plain ROM at $8000".to_owned();
                    }
                    coleco = Some(h);
                }
            }
            Some((System::Msx1, _)) => {
                let (m, s) = msx::detect(rom);
                mapper = m;
                msx = msx_hdr;
                msx_stores = Some(s);
            }
            _ => {}
        }
        Ok(Cartridge {
            layout,
            header,
            codemasters,
            system,
            mapper,
            coleco,
            msx,
            msx_stores,
        })
    }
}
