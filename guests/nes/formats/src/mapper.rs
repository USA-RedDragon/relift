//! The iNES mapper table: number to board names and a short description.

/// Whether relift runs a board yet.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Support {
    /// A guest implementation is planned and none exists yet.
    Planned,
}

impl Support {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Support::Planned => "planned",
        }
    }
}

/// One iNES mapper number.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct MapperInfo {
    /// The iNES (NES 2.0) mapper number.
    pub number: u16,
    /// The short chip or board family name.
    pub name: &'static str,
    /// The cartridge boards that use it.
    pub boards: &'static str,
    /// What the board does.
    pub description: &'static str,
    /// Whether relift runs it.
    pub support: Support,
}

/// A mapper number resolved with the submapper and ROM layout of a header.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Resolved {
    /// The table row.
    pub info: &'static MapperInfo,
    /// The more specific name the submapper or layout picks.
    pub name: &'static str,
}

const fn row(
    number: u16,
    name: &'static str,
    boards: &'static str,
    description: &'static str,
) -> MapperInfo {
    MapperInfo {
        number,
        name,
        boards,
        description,
        support: Support::Planned,
    }
}

/// The mapper table, in number order.
pub const MAPPERS: &[MapperInfo] = &[
    row(
        0,
        "NROM",
        "NROM-128, NROM-256",
        "No mapper: 16 or 32 KiB PRG, 8 KiB CHR",
    ),
    row(
        1,
        "MMC1",
        "SxROM",
        "Serial-port mapper: PRG 16/32 KiB banks, CHR 4/8 KiB banks, switchable mirroring, PRG RAM",
    ),
    row(
        2,
        "UxROM",
        "UNROM, UOROM",
        "16 KiB switchable PRG at $8000, last bank fixed, CHR RAM",
    ),
    row(3, "CNROM", "CNROM", "32 KiB PRG fixed, 8 KiB CHR banks"),
    row(
        4,
        "MMC3",
        "TxROM (MMC6: HKROM, submapper 1)",
        "8 KiB PRG banks, 1/2 KiB CHR banks, scanline IRQ, PRG RAM",
    ),
    row(
        5,
        "MMC5",
        "ExROM",
        "Large PRG and CHR banking, extra nametable RAM, scanline IRQ, expansion audio, 8-bit multiplier",
    ),
    row(
        7,
        "AxROM",
        "ANROM, AOROM",
        "32 KiB PRG banks, single-screen mirroring select, CHR RAM",
    ),
    row(
        9,
        "MMC2",
        "PNROM",
        "8 KiB switchable PRG, CHR banks switched by tile fetch latches",
    ),
    row(
        10,
        "MMC4",
        "FxROM",
        "16 KiB switchable PRG, CHR banks switched by tile fetch latches, PRG RAM",
    ),
    row(
        11,
        "Color Dreams",
        "Color Dreams",
        "32 KiB PRG and 8 KiB CHR banks from one register",
    ),
    row(
        13,
        "CPROM",
        "CPROM",
        "Fixed 32 KiB PRG, 4 KiB switchable CHR RAM",
    ),
    row(
        16,
        "Bandai FCG",
        "FCG-1, FCG-2, LZ93D50",
        "Bandai: 16 KiB PRG banks, 1 KiB CHR banks, cycle IRQ, optional serial EEPROM",
    ),
    row(
        18,
        "Jaleco SS88006",
        "Jaleco SS 88006",
        "8 KiB PRG banks, 1 KiB CHR banks, cycle IRQ",
    ),
    row(
        19,
        "Namco 163",
        "Namco 129, 163",
        "8 KiB PRG banks, 1 KiB CHR banks, nametable CHR, wavetable expansion audio",
    ),
    row(
        21,
        "VRC4 (a)",
        "Konami VRC4 (VRC4a, VRC4c)",
        "VRC4 wiring with address lines A1 and A2, or A6 and A7",
    ),
    row(
        22,
        "VRC2 (a)",
        "Konami VRC2a",
        "VRC2 wiring with address lines A1 and A0 and halved CHR banks",
    ),
    row(
        23,
        "VRC2 (b) / VRC4 (e, f)",
        "Konami VRC2b, VRC4e, VRC4f",
        "VRC2 or VRC4 wiring with address lines A0 and A1, or A2 and A3",
    ),
    row(
        24,
        "VRC6 (a)",
        "Konami VRC6a",
        "16 and 8 KiB PRG banks, 1 KiB CHR banks, cycle IRQ, two pulse and a sawtooth channel",
    ),
    row(
        25,
        "VRC4 (b, d) / VRC2 (c)",
        "Konami VRC4b, VRC4d, VRC2c",
        "VRC2 or VRC4 wiring with address lines A1 and A0, or A3 and A2",
    ),
    row(
        26,
        "VRC6 (b)",
        "Konami VRC6b",
        "VRC6 with the address lines A0 and A1 swapped",
    ),
    row(
        28,
        "Action 53",
        "Action 53",
        "Homebrew multicart mapper with inner and outer banking",
    ),
    row(
        30,
        "UNROM 512",
        "UNROM 512",
        "Homebrew: 16 KiB PRG banks up to 512 KiB, 8 KiB CHR RAM banks, optional flash saving",
    ),
    row(
        31,
        "INL-NSF",
        "INL-NSF",
        "4 KiB PRG banks at $8000-$FFFF for NSF playback carts",
    ),
    row(
        32,
        "Irem G-101",
        "Irem G-101",
        "8 KiB PRG banks, 1 KiB CHR banks, mirroring select",
    ),
    row(
        33,
        "Taito TC0190",
        "Taito TC0190",
        "8 KiB PRG banks, 1 and 2 KiB CHR banks",
    ),
    row(
        34,
        "BNROM / NINA-001",
        "BNROM, AVE NINA-001",
        "32 KiB PRG banks with CHR RAM (BNROM), or PRG and CHR banks with PRG RAM (NINA-001)",
    ),
    row(
        48,
        "Taito TC0690",
        "Taito TC0690",
        "TC0190 with an MMC3-style scanline IRQ",
    ),
    row(
        64,
        "Tengen RAMBO-1",
        "Tengen 800032",
        "MMC3-like with extra PRG and CHR banking and a cycle or scanline IRQ",
    ),
    row(
        65,
        "Irem H-3001",
        "Irem H-3001",
        "8 KiB PRG banks, 1 KiB CHR banks, cycle IRQ",
    ),
    row(
        66,
        "GxROM",
        "GNROM, MHROM",
        "32 KiB PRG and 8 KiB CHR banks from one register",
    ),
    row(
        67,
        "Sunsoft 3",
        "Sunsoft 3",
        "16 KiB PRG banks, 2 KiB CHR banks, cycle IRQ",
    ),
    row(
        68,
        "Sunsoft 4",
        "Sunsoft 4",
        "16 KiB PRG banks, 2 KiB CHR banks, CHR ROM nametables",
    ),
    row(
        69,
        "FME-7 / Sunsoft 5B",
        "Sunsoft FME-7, 5B",
        "8 KiB PRG banks, 1 KiB CHR banks, cycle IRQ, 5B expansion audio",
    ),
    row(
        70,
        "Bandai 74161",
        "Bandai 74161/32",
        "16 KiB PRG and 8 KiB CHR banks from one register",
    ),
    row(
        71,
        "Camerica",
        "Camerica BF9093, BF9097",
        "16 KiB PRG banks (Codemasters), CHR RAM, optional single-screen select",
    ),
    row(
        72,
        "Jaleco JF-17",
        "Jaleco JF-17",
        "16 KiB PRG and 8 KiB CHR banks latched by strobe bits",
    ),
    row(
        73,
        "VRC3",
        "Konami VRC3",
        "16 KiB PRG banks, CHR RAM, cycle IRQ",
    ),
    row(
        75,
        "VRC1",
        "Konami VRC1",
        "8 KiB PRG banks, 4 KiB CHR banks",
    ),
    row(
        76,
        "Namco 3446",
        "Namco 3446",
        "Namco 108 with 2 KiB CHR banks",
    ),
    row(
        77,
        "Irem LROG017",
        "Irem LROG017",
        "32 KiB PRG banks, CHR ROM and RAM",
    ),
    row(
        78,
        "Jaleco JF-16",
        "Jaleco JF-16",
        "16 KiB PRG and 8 KiB CHR banks with mirroring select",
    ),
    row(
        79,
        "NINA-03 / NINA-06",
        "AVE NINA-03, NINA-06",
        "32 KiB PRG and 8 KiB CHR banks from one register at $4100",
    ),
    row(
        80,
        "Taito X1-005",
        "Taito X1-005",
        "8 KiB PRG banks, 1 and 2 KiB CHR banks, internal RAM",
    ),
    row(
        82,
        "Taito X1-017",
        "Taito X1-017",
        "8 KiB PRG banks, 1 and 2 KiB CHR banks, RAM with protect",
    ),
    row(
        85,
        "VRC7",
        "Konami VRC7",
        "8 KiB PRG banks, 1 KiB CHR banks, cycle IRQ, FM expansion audio",
    ),
    row(
        86,
        "Jaleco JF-13",
        "Jaleco JF-13",
        "32 KiB PRG and 8 KiB CHR banks from one register",
    ),
    row(
        87,
        "Jaleco JF-05",
        "Jaleco JF-05, JF-06, JF-09",
        "8 KiB CHR bank with swapped register bits",
    ),
    row(
        88,
        "Namco 3433",
        "Namco 3433",
        "Namco 108 with 128 KiB CHR split",
    ),
    row(
        89,
        "Sunsoft 2 (a)",
        "Sunsoft 2 on Sunsoft-3 board",
        "16 KiB PRG and 8 KiB CHR banks with single-screen select",
    ),
    row(
        90,
        "JY Company",
        "J.Y. Company ASIC",
        "Large multicart ASIC: PRG and CHR banking modes, multiplier, IRQ",
    ),
    row(
        92,
        "Jaleco JF-19",
        "Jaleco JF-19",
        "Jaleco JF-17 with the fixed bank swapped",
    ),
    row(
        93,
        "Sunsoft 2 (b)",
        "Sunsoft 2 on Sunsoft-2 board",
        "16 KiB PRG banks, CHR RAM, mirroring select",
    ),
    row(
        94,
        "UN1ROM",
        "HVC-UN1ROM",
        "UNROM with the bank bits shifted",
    ),
    row(
        95,
        "Namco 3425",
        "Namco 3425",
        "Namco 108 with CHR-controlled nametable select",
    ),
    row(
        96,
        "Bandai Oeka Kids",
        "Bandai Oeka Kids",
        "32 KiB PRG banks, CHR RAM banked by tile fetch",
    ),
    row(
        97,
        "Irem TAM-S1",
        "Irem TAM-S1",
        "UNROM-like with the fixed bank at $8000",
    ),
    row(
        105,
        "NES-EVENT",
        "NES-EVENT",
        "MMC1-based competition cart with a timer IRQ",
    ),
    row(
        111,
        "GTROM",
        "GTROM",
        "Homebrew: 32 KiB PRG banks, 8 KiB CHR RAM, 16 KiB of nametable RAM, flash and LED",
    ),
    row(
        118,
        "TxSROM",
        "TKSROM, TLSROM",
        "MMC3 with CHR bank bit 7 selecting the nametable",
    ),
    row(
        119,
        "TQROM",
        "TQROM",
        "MMC3 with CHR ROM and CHR RAM selected by bank bit 6",
    ),
    row(132, "TXC 22211A", "TXC 22211A", "TXC security chip board"),
    row(
        140,
        "Jaleco JF-11",
        "Jaleco JF-11, JF-14",
        "32 KiB PRG and 8 KiB CHR banks from one register at $6000",
    ),
    row(
        148,
        "Sachen SA-0037",
        "Sachen SA-0037",
        "32 KiB PRG and 8 KiB CHR banks from one register",
    ),
    row(
        150,
        "Sachen 74LS374N",
        "Sachen SA-015, SA-630",
        "Indirect register file for PRG and CHR banks",
    ),
    row(
        152,
        "Bandai 74161A",
        "Bandai 74161/161/32 (a)",
        "Mapper 70 with single-screen mirroring select",
    ),
    row(
        153,
        "Bandai FCG (PRG RAM)",
        "Bandai LZ93D50 with PRG RAM",
        "Mapper 16 variant with 512 KiB PRG and battery RAM",
    ),
    row(
        154,
        "Namco 3453",
        "Namco 3453",
        "Namco 108 with single-screen select",
    ),
    row(
        155,
        "MMC1 (A)",
        "SxROM variant",
        "MMC1 with PRG RAM always enabled",
    ),
    row(
        157,
        "Bandai Datach",
        "Bandai Datach Joint ROM System",
        "Mapper 16 with a barcode reader and an optional EEPROM cart",
    ),
    row(
        158,
        "Tengen 800037",
        "Tengen 800037",
        "RAMBO-1 with CHR-controlled nametable select",
    ),
    row(
        159,
        "Bandai FCG (X24C01)",
        "Bandai LZ93D50 with 24C01",
        "Mapper 16 variant with a 128-byte serial EEPROM",
    ),
    row(
        172,
        "TXC 22211B",
        "TXC 22211B",
        "TXC security chip board with reversed CHR bits",
    ),
    row(173, "TXC 22211C", "TXC 22211C", "TXC security chip board"),
    row(
        180,
        "UNROM (A)",
        "HVC-UNROM variant",
        "UNROM with the fixed bank at $8000 and the switch at $C000",
    ),
    row(
        184,
        "Sunsoft 1",
        "Sunsoft 1",
        "4 KiB CHR banks from one register",
    ),
    row(
        185,
        "CNROM (protected)",
        "CNROM with a security diode",
        "CHR ROM enabled only after the right bank value",
    ),
    row(
        188,
        "Bandai Karaoke Studio",
        "Bandai Karaoke Studio",
        "UNROM-like 16 KiB PRG switching",
    ),
    row(
        206,
        "Namco 118",
        "DxROM, Namco 108, Tengen MIMIC-1",
        "Namco 108 family: 8 KiB PRG banks, 1 and 2 KiB CHR banks, no IRQ",
    ),
    row(
        207,
        "Taito X1-005 (a)",
        "Taito X1-005 variant",
        "Mapper 80 with CHR-controlled nametable select",
    ),
    row(
        209,
        "JY Company (C)",
        "J.Y. Company ASIC variant",
        "Mapper 90 with CHR-controlled nametable select",
    ),
    row(
        210,
        "Namco 175 / 340",
        "Namco 175, Namco 340",
        "Namco 163 without audio (175), with mirroring control (340)",
    ),
    row(
        211,
        "JY Company (B)",
        "J.Y. Company ASIC variant",
        "Mapper 90 with ROM nametables",
    ),
    row(
        218,
        "Magic Floor",
        "Magic Floor",
        "Homebrew: nametable memory used as CHR",
    ),
    row(
        225,
        "BMC 64-in-1",
        "BMC multicart",
        "Multicart: PRG and CHR banks from the address of a write",
    ),
    row(
        228,
        "Action 52",
        "Action 52",
        "Multicart: PRG and CHR banks from the address of a write",
    ),
    row(
        229,
        "BMC 31-in-1",
        "BMC 31-in-1",
        "Multicart: PRG and CHR banks from the address of a write",
    ),
    row(
        232,
        "Camerica Quattro",
        "Camerica BF9096",
        "Multicart with 64 KiB blocks and 16 KiB banks",
    ),
    row(
        243,
        "Sachen 74LS374NA",
        "Sachen SA-020A",
        "Indirect register file for PRG and CHR banks",
    ),
    row(
        255,
        "BMC 110-in-1",
        "BMC multicart",
        "Mapper 225 with a few bytes of RAM",
    ),
];

/// The row for mapper `number`.
#[must_use]
pub fn lookup(number: u16) -> Option<&'static MapperInfo> {
    MAPPERS
        .binary_search_by_key(&number, |m| m.number)
        .ok()
        .map(|i| &MAPPERS[i])
}

/// The row for `number`, with the name the submapper picks where the number
/// covers more than one board.
#[must_use]
pub fn resolve(number: u16, submapper: u8) -> Option<Resolved> {
    let info = lookup(number)?;
    let name = match (number, submapper) {
        (4, 1) => "MMC6",
        (4, 3) => "MC-ACC",
        (4, 4) => "MMC3A",
        (21, 1) => "VRC4a",
        (21, 2) => "VRC4c",
        (22, _) => "VRC2a",
        (23, 1) => "VRC4f",
        (23, 2) => "VRC4e",
        (23, 3) => "VRC2b",
        (25, 1) => "VRC4b",
        (25, 2) => "VRC4d",
        (25, 3) => "VRC2c",
        (34, 1) => "NINA-001",
        (34, 2) => "BNROM",
        (71, 1) => "Camerica BF9097",
        (210, 1) => "Namco 175",
        (210, 2) => "Namco 340",
        _ => info.name,
    };
    Some(Resolved { info, name })
}
