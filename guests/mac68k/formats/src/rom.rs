//! Mac ROM identification from the size and the checksum stored in the first
//! four bytes. Only checksums are kept here; no ROM bytes are shipped, and
//! a ROM is always supplied by the user.

/// The hardware family of a ROM.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Family {
    /// 68000 compacts: 128K, 512K, Plus, SE, Classic.
    Compact,
    /// 68000 portables.
    Portable,
    /// Mac II class: II, IIx, IIcx, SE/30, IIci, IIsi.
    MacII,
    /// LC class and Color Classic, Classic II.
    Lc,
    /// 68040 Quadra and Centris class.
    Quadra,
    /// A size or checksum not in the table.
    Unknown,
}

/// A known ROM.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Model {
    /// The ROM size in bytes.
    pub size: usize,
    /// The checksum, the first four bytes of the ROM.
    pub checksum: u32,
    /// The machines that carry it.
    pub name: &'static str,
    /// The family.
    pub family: Family,
}

const K: usize = 1024;

/// The table: public checksums of the 64K to 1M ROMs.
pub const MODELS: &[Model] = &[
    m(64 * K, 0x28BA_61CE, "Macintosh 128K", Family::Compact),
    m(64 * K, 0x28BA_4E50, "Macintosh 512K", Family::Compact),
    m(128 * K, 0x4D1E_EEE1, "Macintosh Plus v1", Family::Compact),
    m(128 * K, 0x4D1E_EAE1, "Macintosh Plus v2", Family::Compact),
    m(128 * K, 0x4D1F_8172, "Macintosh Plus v3", Family::Compact),
    m(256 * K, 0xB2E3_62A8, "Macintosh SE", Family::Compact),
    m(256 * K, 0xB306_E171, "Macintosh SE FDHD", Family::Compact),
    m(256 * K, 0x9779_D2C4, "Macintosh II (v0)", Family::MacII),
    m(
        256 * K,
        0x9785_1DB6,
        "Macintosh II (800K v1)",
        Family::MacII,
    ),
    m(
        256 * K,
        0x9722_1136,
        "Macintosh II FDHD, IIx, IIcx, SE/30",
        Family::MacII,
    ),
    m(256 * K, 0x96CA_3846, "Macintosh Portable", Family::Portable),
    m(256 * K, 0x9664_5F9C, "PowerBook 100", Family::Portable),
    m(512 * K, 0xA49F_9914, "Macintosh Classic", Family::Compact),
    m(512 * K, 0x3193_670E, "Macintosh Classic II", Family::Lc),
    m(512 * K, 0x350E_ACF0, "Macintosh LC", Family::Lc),
    m(512 * K, 0x35C2_8F5F, "Macintosh LC II", Family::Lc),
    m(512 * K, 0xECD9_9DC0, "Macintosh Color Classic", Family::Lc),
    m(512 * K, 0x368C_ADFE, "Macintosh IIci", Family::MacII),
    m(512 * K, 0x36B7_FB6C, "Macintosh IIsi", Family::MacII),
    m(
        1024 * K,
        0x420D_BFF3,
        "Quadra 700, Quadra 900, Quadra 950",
        Family::Quadra,
    ),
    m(
        1024 * K,
        0xF1A6_F343,
        "Centris 610, Centris 650",
        Family::Quadra,
    ),
    m(
        1024 * K,
        0x5BF1_0FD1,
        "Quadra 660AV, Quadra 840AV",
        Family::Quadra,
    ),
    m(1024 * K, 0x0668_4214, "Quadra 630", Family::Quadra),
];

const fn m(size: usize, checksum: u32, name: &'static str, family: Family) -> Model {
    Model {
        size,
        checksum,
        name,
        family,
    }
}

/// What [`identify`] found.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct RomInfo {
    /// The input size in bytes.
    pub size: usize,
    /// The first four bytes, big-endian; zero for an input shorter than four.
    pub checksum: u32,
    /// The table entry, or `None` for an unknown ROM.
    pub model: Option<&'static Model>,
}

impl RomInfo {
    /// The family, or [`Family::Unknown`].
    pub fn family(&self) -> Family {
        self.model.map_or(Family::Unknown, |m| m.family)
    }

    /// The model name, or `"unknown"`.
    pub fn name(&self) -> &'static str {
        self.model.map_or("unknown", |m| m.name)
    }
}

/// Identify a ROM image by its size and the checksum in its first four bytes.
pub fn identify(rom: &[u8]) -> RomInfo {
    let checksum = rom
        .get(..4)
        .map_or(0, |b| u32::from_be_bytes([b[0], b[1], b[2], b[3]]));
    let model = MODELS
        .iter()
        .find(|m| m.size == rom.len() && m.checksum == checksum);
    RomInfo {
        size: rom.len(),
        checksum,
        model,
    }
}
