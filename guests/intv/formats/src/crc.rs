//! The checksums the formats use: the Intellicart CRC-16 (.ROM segments,
//! tables and metadata tags), and LUIGI's DOWCRC, CRC32/4 and IEEE 802.3
//! CRC-32 (the source UID).

/// The Intellicart CRC-16: polynomial 0x1021, initial 0xFFFF, no
/// reflection, no final XOR.
#[must_use]
pub fn icart16(data: &[u8]) -> u16 {
    let mut crc: u16 = 0xFFFF;
    for &b in data {
        crc ^= u16::from(b) << 8;
        for _ in 0..8 {
            crc = if crc & 0x8000 != 0 {
                (crc << 1) ^ 0x1021
            } else {
                crc << 1
            };
        }
    }
    crc
}

/// DOWCRC: polynomial 0x98, right shifting, initial 0, not inverted.
#[must_use]
pub fn dowcrc(data: &[u8]) -> u8 {
    let mut crc: u8 = 0;
    for &b in data {
        crc ^= b;
        for _ in 0..8 {
            crc = (crc >> 1) ^ if crc & 1 != 0 { 0x98 } else { 0 };
        }
    }
    crc
}

/// CRC32/4 (Castagnoli, Brauer, Hermann): polynomial 0x82F63B78, right
/// shifting, initial 0, not inverted.
#[must_use]
pub fn crc32_4(data: &[u8]) -> u32 {
    let mut crc: u32 = 0;
    for &b in data {
        crc ^= u32::from(b);
        for _ in 0..8 {
            crc = (crc >> 1) ^ if crc & 1 != 0 { 0x82F6_3B78 } else { 0 };
        }
    }
    crc
}

/// IEEE 802.3 CRC-32: polynomial 0xEDB88320, right shifting, initial and
/// final XOR 0xFFFFFFFF.
#[must_use]
pub fn ieee32(data: &[u8]) -> u32 {
    let mut crc: u32 = 0xFFFF_FFFF;
    for &b in data {
        crc ^= u32::from(b);
        for _ in 0..8 {
            crc = (crc >> 1) ^ if crc & 1 != 0 { 0xEDB8_8320 } else { 0 };
        }
    }
    !crc
}
