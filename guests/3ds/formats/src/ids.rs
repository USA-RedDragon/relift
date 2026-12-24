//! Title IDs, languages and region bits.

/// A 64-bit title or program ID.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct TitleId(pub u64);

/// What the high word of a title ID says the title is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum TitleKind {
    /// `0004 0000`: a game or other application.
    Application,
    /// `0004 0002`: a demo.
    Demo,
    /// `0004 000E`: an update patch.
    Patch,
    /// `0004 008C`: downloadable content.
    Dlc,
    /// `0004 0010`: a system application.
    SystemApplication,
    /// `0004 0030`: a system applet.
    Applet,
    /// `0004 0130`: a system module.
    SystemModule,
    /// `0004 0138`: system firmware.
    SystemFirmware,
    /// `0004 8004`: a DSi-enhanced title.
    DsiWare,
    /// Any other high word.
    Other(u32),
}

impl TitleId {
    /// The high 32 bits: platform and category.
    pub fn high(self) -> u32 {
        (self.0 >> 32) as u32
    }

    /// The low 32 bits: unique ID and variation.
    pub fn low(self) -> u32 {
        self.0 as u32
    }

    /// The 24-bit unique ID.
    pub fn unique_id(self) -> u32 {
        self.low() >> 8
    }

    /// The variation byte.
    pub fn variation(self) -> u8 {
        self.low() as u8
    }

    /// The kind named by the high word.
    pub fn kind(self) -> TitleKind {
        match self.high() {
            0x0004_0000 => TitleKind::Application,
            0x0004_0002 => TitleKind::Demo,
            0x0004_000E => TitleKind::Patch,
            0x0004_008C => TitleKind::Dlc,
            0x0004_0010 => TitleKind::SystemApplication,
            0x0004_0030 => TitleKind::Applet,
            0x0004_0130 => TitleKind::SystemModule,
            0x0004_0138 => TitleKind::SystemFirmware,
            0x0004_8004 => TitleKind::DsiWare,
            other => TitleKind::Other(other),
        }
    }
}

impl std::fmt::Display for TitleId {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{:016x}", self.0)
    }
}

/// The 12 languages of the SMDH title table, in table order.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
#[non_exhaustive]
pub enum Language {
    /// Japanese.
    Japanese,
    /// English.
    English,
    /// French.
    French,
    /// German.
    German,
    /// Italian.
    Italian,
    /// Spanish.
    Spanish,
    /// Simplified Chinese.
    SimplifiedChinese,
    /// Korean.
    Korean,
    /// Dutch.
    Dutch,
    /// Portuguese.
    Portuguese,
    /// Russian.
    Russian,
    /// Traditional Chinese.
    TraditionalChinese,
}

impl Language {
    /// Every language in table order.
    pub const ALL: [Language; 12] = [
        Language::Japanese,
        Language::English,
        Language::French,
        Language::German,
        Language::Italian,
        Language::Spanish,
        Language::SimplifiedChinese,
        Language::Korean,
        Language::Dutch,
        Language::Portuguese,
        Language::Russian,
        Language::TraditionalChinese,
    ];

    /// The language at table slot `index`.
    pub fn from_index(index: usize) -> Option<Language> {
        Language::ALL.get(index).copied()
    }

    /// The table slot.
    pub fn index(self) -> usize {
        Language::ALL.iter().position(|l| *l == self).unwrap_or(0)
    }
}

/// A set of regions in the SMDH region lockout word.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Regions(pub u32);

impl Regions {
    /// Japan.
    pub const JAPAN: u32 = 0x01;
    /// North America.
    pub const USA: u32 = 0x02;
    /// Europe.
    pub const EUROPE: u32 = 0x04;
    /// Australia.
    pub const AUSTRALIA: u32 = 0x08;
    /// China.
    pub const CHINA: u32 = 0x10;
    /// Korea.
    pub const KOREA: u32 = 0x20;
    /// Taiwan.
    pub const TAIWAN: u32 = 0x40;
    /// The word that means no region lock.
    pub const FREE: u32 = 0x7FFF_FFFF;

    /// Whether every region in `mask` is allowed.
    pub fn allows(self, mask: u32) -> bool {
        self.0 & mask == mask
    }

    /// Whether the title is playable everywhere.
    pub fn is_free(self) -> bool {
        self.0 == Self::FREE
    }
}
