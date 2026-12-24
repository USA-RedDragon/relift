//! The bankswitch schemes and their fixed properties.

use crate::error::Error;

/// A bankswitch scheme.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Scheme {
    /// 2 KiB, no switching, mirrored through the cartridge space.
    Rom2k,
    /// 4 KiB, no switching.
    Rom4k,
    /// 8 KiB, two 4 KiB banks, hotspots `$1FF8-$1FF9`.
    F8,
    /// 16 KiB, four banks, hotspots `$1FF6-$1FF9`.
    F6,
    /// 32 KiB, eight banks, hotspots `$1FF4-$1FFB`.
    F4,
    /// 12 KiB, three banks and 256 bytes of RAM, hotspots `$1FF8-$1FFA`.
    Fa,
    /// 8 KiB, two banks switched by the address bus on a subroutine call
    /// or return.
    Fe,
    /// 8 KiB in 1 KiB slices, hotspots `$1FE0-$1FF7`.
    E0,
    /// 16 KiB in 2 KiB banks with 2 KiB of RAM, hotspots `$1FE0-$1FEB`.
    E7,
    /// 64 KiB, sixteen banks stepped by `$1FF0`.
    F0,
    /// 64 KiB, sixteen banks, hotspots `$1FE0-$1FEF`.
    Ef,
    /// 2 KiB banks selected by writing the bank number to `$003F`.
    ThreeF,
    /// As 3F, and `$003E` selects 1 KiB banks of RAM.
    ThreeE,
    /// 8 KiB, two banks, hotspots `$0220` and `$0240`.
    Ua,
    /// 2 KiB or 4 KiB of ROM with 1 KiB of RAM at `$1000-$17FF`.
    Cv,
    /// 8 KiB program with 2 KiB of display data and a coprocessor; detect
    /// only.
    Dpc,
    /// 8 KiB, two banks, hotspots `$0800` and `$0840`.
    Mb0840,
    /// 64 KiB, sixteen banks switched from the `$0800` page.
    X07,
    /// 128 KiB or 256 KiB, banks switched by accesses to `$0800-$0FFF`.
    Sb,
    /// Starpath tape loads of 8448 bytes; detect only.
    Ar,
}

/// A scheme, with whether Superchip RAM is added, as the user names it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Choice {
    /// The scheme.
    pub scheme: Scheme,
    /// Superchip RAM requested (`f8sc`); `None` leaves it to detection.
    pub superchip: Option<bool>,
}

impl Scheme {
    /// Every scheme, in a stable order.
    pub const ALL: [Scheme; 20] = [
        Scheme::Rom2k,
        Scheme::Rom4k,
        Scheme::F8,
        Scheme::F6,
        Scheme::F4,
        Scheme::Fa,
        Scheme::Fe,
        Scheme::E0,
        Scheme::E7,
        Scheme::F0,
        Scheme::Ef,
        Scheme::ThreeF,
        Scheme::ThreeE,
        Scheme::Ua,
        Scheme::Cv,
        Scheme::Dpc,
        Scheme::Mb0840,
        Scheme::X07,
        Scheme::Sb,
        Scheme::Ar,
    ];

    /// A short lowercase name, stable for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Scheme::Rom2k => "2k",
            Scheme::Rom4k => "4k",
            Scheme::F8 => "f8",
            Scheme::F6 => "f6",
            Scheme::F4 => "f4",
            Scheme::Fa => "fa",
            Scheme::Fe => "fe",
            Scheme::E0 => "e0",
            Scheme::E7 => "e7",
            Scheme::F0 => "f0",
            Scheme::Ef => "ef",
            Scheme::ThreeF => "3f",
            Scheme::ThreeE => "3e",
            Scheme::Ua => "ua",
            Scheme::Cv => "cv",
            Scheme::Dpc => "dpc",
            Scheme::Mb0840 => "0840",
            Scheme::X07 => "x07",
            Scheme::Sb => "sb",
            Scheme::Ar => "ar",
        }
    }

    /// Parse a scheme name, case-insensitive, with an optional `sc` suffix
    /// on the schemes that take Superchip RAM.
    ///
    /// # Errors
    ///
    /// The name is not a scheme.
    pub fn parse(s: &str) -> Result<Choice, Error> {
        let lower = s.to_ascii_lowercase();
        if let Some(scheme) = Scheme::ALL.iter().copied().find(|c| c.name() == lower) {
            return Ok(Choice {
                scheme,
                superchip: None,
            });
        }
        if let Some(base) = lower.strip_suffix("sc")
            && let Some(scheme) = Scheme::ALL
                .iter()
                .copied()
                .find(|c| c.name() == base && c.takes_superchip())
        {
            return Ok(Choice {
                scheme,
                superchip: Some(true),
            });
        }
        Err(Error::UnknownScheme(s.to_owned()))
    }

    /// Whether the scheme takes a Superchip RAM overlay at `$1000-$10FF`.
    #[must_use]
    pub fn takes_superchip(self) -> bool {
        matches!(self, Scheme::F8 | Scheme::F6 | Scheme::F4 | Scheme::Ef)
    }

    /// Whether the runtime only recognises the scheme and does not model it.
    #[must_use]
    pub fn detect_only(self) -> bool {
        matches!(self, Scheme::Dpc | Scheme::Ar)
    }

    /// The size of one bank in bytes.
    #[must_use]
    pub fn bank_size(self) -> usize {
        match self {
            Scheme::Rom2k | Scheme::E7 | Scheme::ThreeF | Scheme::ThreeE | Scheme::Cv => 2048,
            Scheme::E0 => 1024,
            Scheme::Ar => 8448,
            _ => 4096,
        }
    }

    /// Whether a ROM of `len` bytes is a legal image of the scheme.
    #[must_use]
    pub fn accepts_size(self, len: usize) -> bool {
        match self {
            Scheme::Rom2k => len == 2048,
            Scheme::Rom4k => len == 4096,
            Scheme::Cv => len == 2048 || len == 4096,
            Scheme::F8 | Scheme::Fe | Scheme::E0 | Scheme::Ua | Scheme::Mb0840 => len == 8192,
            Scheme::F6 | Scheme::E7 => len == 16384,
            Scheme::F4 => len == 32768,
            Scheme::Fa => len == 12288,
            Scheme::F0 | Scheme::Ef | Scheme::X07 => len == 65536,
            Scheme::ThreeF | Scheme::ThreeE => {
                len.is_multiple_of(2048) && (4096..=524_288).contains(&len)
            }
            Scheme::Dpc => len == 10240 || len == 10495,
            Scheme::Sb => len == 131_072 || len == 262_144,
            Scheme::Ar => len > 0 && len.is_multiple_of(8448),
        }
    }

    /// The number of banks of an image of `len` bytes.
    #[must_use]
    pub fn banks(self, len: usize) -> usize {
        match self {
            Scheme::Rom2k | Scheme::Rom4k | Scheme::Cv => 1,
            Scheme::Dpc => 2,
            Scheme::Fa => 3,
            _ => (len / self.bank_size()).max(1),
        }
    }

    /// The RAM the scheme gives the cartridge, in bytes, with and without a
    /// Superchip. A 3E cartridge reports its 32 KiB ceiling.
    #[must_use]
    pub fn ram_bytes(self, superchip: bool) -> usize {
        match self {
            Scheme::Fa => 256,
            Scheme::E7 => 2048,
            Scheme::Cv => 1024,
            Scheme::ThreeE => 32 * 1024,
            Scheme::Ar => 6144,
            s if s.takes_superchip() && superchip => 128,
            _ => 0,
        }
    }
}
