//! The seven machines of the guest and their fixed numbers.

use std::fmt;
use std::str::FromStr;

use crate::error::Error;

/// Which family a machine belongs to.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Family {
    /// A Sinclair or Amstrad ZX Spectrum.
    Spectrum,
    /// An Amstrad CPC.
    Cpc,
}

/// One machine the guest runs.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Machine {
    /// ZX Spectrum 16K/48K.
    Zx48,
    /// ZX Spectrum 128K.
    Zx128,
    /// ZX Spectrum +2 (grey).
    ZxPlus2,
    /// ZX Spectrum +2A and +3.
    ZxPlus3,
    /// Amstrad CPC 464.
    Cpc464,
    /// Amstrad CPC 664.
    Cpc664,
    /// Amstrad CPC 6128.
    Cpc6128,
}

impl Machine {
    /// Every machine, Spectrums first.
    pub const ALL: [Machine; 7] = [
        Machine::Zx48,
        Machine::Zx128,
        Machine::ZxPlus2,
        Machine::ZxPlus3,
        Machine::Cpc464,
        Machine::Cpc664,
        Machine::Cpc6128,
    ];

    /// The short name used in configuration and on the command line.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Machine::Zx48 => "zx48",
            Machine::Zx128 => "zx128",
            Machine::ZxPlus2 => "zxp2",
            Machine::ZxPlus3 => "zxp3",
            Machine::Cpc464 => "cpc464",
            Machine::Cpc664 => "cpc664",
            Machine::Cpc6128 => "cpc6128",
        }
    }

    /// The family.
    #[must_use]
    pub fn family(self) -> Family {
        match self {
            Machine::Cpc464 | Machine::Cpc664 | Machine::Cpc6128 => Family::Cpc,
            _ => Family::Spectrum,
        }
    }

    /// The CPU clock in Hz.
    #[must_use]
    pub fn clock_hz(self) -> u32 {
        match self {
            Machine::Zx48 => 3_500_000,
            Machine::Zx128 | Machine::ZxPlus2 | Machine::ZxPlus3 => 3_546_900,
            _ => 4_000_000,
        }
    }

    /// CPU T-states in one video frame: 69888 on the 48K, 70908 on the 128K
    /// family, and 79872 on the CPC (312 lines of 64 microseconds at 4 MHz).
    #[must_use]
    pub fn tstates_per_frame(self) -> u32 {
        match self {
            Machine::Zx48 => 69_888,
            Machine::Zx128 | Machine::ZxPlus2 | Machine::ZxPlus3 => 70_908,
            _ => 79_872,
        }
    }

    /// The RAM size in bytes.
    #[must_use]
    pub fn ram_bytes(self) -> usize {
        match self {
            Machine::Zx48 => 48 * 1024,
            Machine::Zx128 | Machine::ZxPlus2 | Machine::ZxPlus3 | Machine::Cpc6128 => 128 * 1024,
            Machine::Cpc464 | Machine::Cpc664 => 64 * 1024,
        }
    }

    /// How many 16 KiB ROM pages the machine carries: the Spectrum ROMs, or
    /// on a CPC the lower ROM, the BASIC upper ROM and, from the 664 on, the
    /// AMSDOS ROM.
    #[must_use]
    pub fn rom_pages(self) -> usize {
        match self {
            Machine::Zx48 => 1,
            Machine::Zx128 | Machine::ZxPlus2 | Machine::Cpc464 => 2,
            Machine::ZxPlus3 => 4,
            Machine::Cpc664 | Machine::Cpc6128 => 3,
        }
    }

    /// The size of one ROM page in bytes.
    #[must_use]
    pub fn rom_page_len(self) -> usize {
        16 * 1024
    }

    /// The machines of one family.
    #[must_use]
    pub fn of_family(family: Family) -> Vec<Machine> {
        Machine::ALL
            .into_iter()
            .filter(|m| m.family() == family)
            .collect()
    }
}

impl fmt::Display for Machine {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(self.name())
    }
}

impl FromStr for Machine {
    type Err = Error;

    fn from_str(s: &str) -> Result<Machine, Error> {
        Machine::ALL
            .into_iter()
            .find(|m| m.name() == s)
            .ok_or_else(|| Error::UnknownMachine(s.to_string()))
    }
}
