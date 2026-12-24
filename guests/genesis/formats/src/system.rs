//! Which console a cartridge is for.

/// The console a cartridge targets.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum System {
    /// The Genesis or Mega Drive.
    Genesis,
    /// The Mega Drive with the 32X add-on.
    Sega32x,
}

/// The kind of the system type field at `$100`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SystemString {
    /// `SEGA MEGA DRIVE`.
    MegaDrive,
    /// `SEGA GENESIS`.
    Genesis,
    /// `SEGA 32X`.
    Sega32x,
    /// `SEGA SSF`, the extended bank mapper.
    Ssf,
    /// `SEGA EVERDRIVE`, `SEGA MEGAWIFI`, `SEGA PICO` and the other
    /// `SEGA` strings.
    OtherSega,
    /// A string with no leading `SEGA`: a console with TMSS refuses it.
    NotSega,
}

impl System {
    /// A short lowercase name, stable for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            System::Genesis => "genesis",
            System::Sega32x => "32x",
        }
    }
}

impl SystemString {
    /// Classify the trimmed system type field.
    #[must_use]
    pub fn classify(s: &str) -> SystemString {
        if !s.starts_with("SEGA") {
            SystemString::NotSega
        } else if s.starts_with("SEGA MEGA DRIVE") {
            SystemString::MegaDrive
        } else if s.starts_with("SEGA GENESIS") {
            SystemString::Genesis
        } else if s.starts_with("SEGA 32X") {
            SystemString::Sega32x
        } else if s.starts_with("SEGA SSF") {
            SystemString::Ssf
        } else {
            SystemString::OtherSega
        }
    }

    /// A short lowercase name, stable for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            SystemString::MegaDrive => "mega-drive",
            SystemString::Genesis => "genesis",
            SystemString::Sega32x => "32x",
            SystemString::Ssf => "ssf",
            SystemString::OtherSega => "other-sega",
            SystemString::NotSega => "not-sega",
        }
    }
}

/// Where the 32X cartridge header starts; its entry text sits in
/// `$3C0-$3FF`.
pub const MARS_RANGE: std::ops::Range<usize> = 0x3C0..0x400;

/// Whether the 32X header area holds the text `MARS`.
#[must_use]
pub fn has_mars_entry(rom: &[u8]) -> bool {
    rom.get(MARS_RANGE)
        .is_some_and(|r| r.windows(4).any(|w| w == b"MARS"))
}

/// Detect the system: 32X when the system type field says `32X` anywhere
/// or the `MARS` entry is there, else Genesis. The second value says which
/// evidence decided.
#[must_use]
pub fn detect(system_type: &str, rom: &[u8]) -> (System, &'static str) {
    if system_type.contains("32X") {
        (System::Sega32x, "the system type field names 32X")
    } else if has_mars_entry(rom) {
        (System::Sega32x, "the 32X MARS entry is at $3C0-$3FF")
    } else {
        (System::Genesis, "no 32X evidence")
    }
}
