//! CRC-16-CCITT as the WD177x and WD179x floppy controllers compute it:
//! polynomial 0x1021, preset 0xFFFF, most significant bit first.

/// The preset of the controller's CRC register.
pub const PRESET: u16 = 0xFFFF;

/// The CRC of `bytes`, continuing from `crc`.
pub fn update(mut crc: u16, bytes: impl IntoIterator<Item = u8>) -> u16 {
    for b in bytes {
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

/// The CRC of a field that starts at its address mark: double density
/// fields also cover the three `A1` sync bytes before the mark.
pub fn field(double_density: bool, bytes: impl IntoIterator<Item = u8>) -> u16 {
    let start = if double_density {
        update(PRESET, [0xA1, 0xA1, 0xA1])
    } else {
        PRESET
    };
    update(start, bytes)
}
