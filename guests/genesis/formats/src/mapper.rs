//! A static first guess at the cartridge mapper.

use crate::header::Header;
use crate::system::SystemString;

/// The size of the plain cartridge window.
pub const PLAIN_WINDOW: usize = 4 * 1024 * 1024;
/// The size of one SSF2 page and bank.
pub const SSF_PAGE: usize = 512 * 1024;
/// The register that maps SRAM over the upper cartridge space.
pub const SRAM_TOGGLE: u32 = 0xA1_30F1;
/// The first of the SSF2 bank registers (for `$080000`); the seven
/// registers are two bytes apart.
pub const SSF_BANK_REGISTER: u32 = 0xA1_30F3;

/// The mapper the cartridge needs, as far as its bytes say.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MapperKind {
    /// The ROM is visible from `$000000`, up to 4 MiB.
    Plain,
    /// SRAM at `$200000` with the toggle at `$A130F1`.
    Sram,
    /// The SSF2 bank mapper: 512 KiB pages behind seven bank registers.
    Ssf2,
}

impl MapperKind {
    /// A short lowercase name, stable for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            MapperKind::Plain => "plain",
            MapperKind::Sram => "sram",
            MapperKind::Ssf2 => "ssf2",
        }
    }
}

/// The guess and what decided it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct MapperDecision {
    /// The mapper.
    pub kind: MapperKind,
    /// Why, in words.
    pub reason: String,
    /// The header gives SRAM in the `$200000-$3FFFFF` window.
    pub sram_window: bool,
    /// The ROM reaches the SRAM window, so SRAM is only visible while the
    /// toggle register is set.
    pub toggle_needed: bool,
    /// The header describes EEPROM, whose wiring it does not say.
    pub eeprom: bool,
}

impl MapperDecision {
    /// Decide from the ROM length and the header: SSF2 when the system
    /// type says `SEGA SSF` or the ROM is larger than 4 MiB; then SRAM
    /// when the header places it in the `$200000` window; else plain.
    #[must_use]
    pub fn guess(rom_len: usize, header: &Header) -> MapperDecision {
        let ram = header.ram();
        let sram = ram.filter(|r| !r.eeprom && r.in_sram_window());
        let eeprom = ram.is_some_and(|r| r.eeprom);
        let sram_window = sram.is_some();
        let toggle_needed = sram_window && rom_len > 0x20_0000;
        let (kind, reason) = if header.system_string == SystemString::Ssf {
            (MapperKind::Ssf2, "the system type field says SEGA SSF")
        } else if rom_len > PLAIN_WINDOW {
            (MapperKind::Ssf2, "the ROM is larger than 4 MiB")
        } else if sram_window {
            (
                MapperKind::Sram,
                "the header places SRAM at $200000 behind the $A130F1 toggle",
            )
        } else {
            (MapperKind::Plain, "the ROM fits the 4 MiB window")
        };
        MapperDecision {
            kind,
            reason: reason.to_string(),
            sram_window,
            toggle_needed,
            eeprom,
        }
    }
}
