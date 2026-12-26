//! The Dreamcast's device address ranges and the register names the report
//! prints, from public documentation (KallistiOS headers, the SH-4 hardware
//! manual): physical addresses, as the P0, P1 and P2 mirrors decode.

/// A device range: physical start, end (exclusive) and name.
pub const REGIONS: &[(u32, u32, &str)] = &[
    (0x0020_0000, 0x0022_0000, "flash"),
    (0x005F_6800, 0x005F_6C00, "holly-sb"),
    (0x005F_6C00, 0x005F_7000, "maple"),
    (0x005F_7000, 0x005F_70A0, "g1-gdrom"),
    (0x005F_70A0, 0x005F_7800, "g1"),
    (0x005F_7800, 0x005F_7C00, "g2"),
    (0x005F_7C00, 0x005F_8000, "pvr-if"),
    (0x005F_8000, 0x005F_A000, "holly-pvr"),
    (0x0060_0000, 0x0068_0000, "modem"),
    (0x0070_0000, 0x0071_0000, "aica"),
    (0x0071_0000, 0x0071_0010, "aica-rtc"),
    (0x0080_0000, 0x00A0_0000, "aica-ram"),
    (0x0400_0000, 0x0800_0000, "pvr-vram"),
    (0x1000_0000, 0x1400_0000, "ta-fifo"),
    (0x1F00_0000, 0x2000_0000, "sh4-onchip"),
];

/// The G1 GD-ROM data port: PIO data and SPI packet words.
pub const GD_DATA: u32 = 0x005F_7080;

/// The G1 GD-ROM status (read) and command (write) register.
pub const GD_COMMAND: u32 = 0x005F_709C;

/// The ATA command that starts an SPI packet.
pub const ATA_PACKET: u32 = 0xA0;

/// The SPI command whose reply the report traces.
pub const SPI_71: u32 = 0x71;

/// The device range a physical address is in.
#[must_use]
pub fn region(p: u32) -> Option<&'static str> {
    REGIONS
        .iter()
        .find(|(lo, hi, _)| (*lo..*hi).contains(&p))
        .map(|r| r.2)
}

/// The name of a G1 GD-ROM register, read or written.
#[must_use]
pub fn gdrom_register(p: u32, write: bool) -> Option<&'static str> {
    Some(match (p, write) {
        (0x005F_7018, false) => "alternate-status",
        (0x005F_7018, true) => "device-control",
        (0x005F_7080, _) => "data",
        (0x005F_7084, false) => "error",
        (0x005F_7084, true) => "features",
        (0x005F_7088, false) => "interrupt-reason",
        (0x005F_7088, true) => "sector-count",
        (0x005F_708C, _) => "sector-number",
        (0x005F_7090, _) => "byte-count-low",
        (0x005F_7094, _) => "byte-count-high",
        (0x005F_7098, _) => "drive-select",
        (0x005F_709C, false) => "status",
        (0x005F_709C, true) => "command",
        _ => return None,
    })
}
