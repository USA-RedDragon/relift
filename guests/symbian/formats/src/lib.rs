//! Symbian OS files for the Symbian guest, whose first device is the Nokia
//! N-Gage (Symbian OS 6.1, Series 60 1.x): E32 executable images of the
//! EKA1 kernel ([`e32`]), SIS installers of the format before Symbian OS
//! 9.1 ([`sis`]), multi-bitmap files decoded to RGBA ([`mbm`]), compiled
//! resource files ([`rsc`]) and extracted memory card or drive trees
//! ([`drive`]), with a text and JSON summary of each ([`report`]). EKA2
//! images, SISX installers and dictionary-compressed resource files are
//! recognised and refused with named errors.
//!
//! Every reader works on bytes, checks every offset and size against the
//! input and returns a named error for a malformed file; none panics.
//! relift reads only unprotected files and never decrypts.

pub mod drive;
pub mod e32;
pub mod mbm;
pub mod report;
pub mod rsc;
pub mod sis;

/// The CRC-16-CCITT of `data` (polynomial 0x1021, initial value 0, no
/// reflection), the CRC of both the E32 UID checksum and the SIS checksums.
pub fn crc16(data: impl IntoIterator<Item = u8>) -> u16 {
    let mut crc: u16 = 0;
    for b in data {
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

/// The checked-UID word of three UIDs, as an E32 image header and a SIS
/// header store it: the low half is the CRC of the bytes at even offsets
/// of the twelve little-endian UID bytes, the high half the CRC of the
/// bytes at odd offsets.
pub fn uid_checksum(uid1: u32, uid2: u32, uid3: u32) -> u32 {
    let mut bytes = [0u8; 12];
    bytes[0..4].copy_from_slice(&uid1.to_le_bytes());
    bytes[4..8].copy_from_slice(&uid2.to_le_bytes());
    bytes[8..12].copy_from_slice(&uid3.to_le_bytes());
    let even = crc16(bytes.iter().step_by(2).copied());
    let odd = crc16(bytes.iter().skip(1).step_by(2).copied());
    (u32::from(odd) << 16) | u32::from(even)
}

/// The wrapping sum of the little-endian 32-bit words of `data`; a tail of
/// fewer than four bytes is not summed.
pub fn word_sum(data: &[u8]) -> u32 {
    data.as_chunks::<4>()
        .0
        .iter()
        .map(|w| u32::from_le_bytes(*w))
        .fold(0u32, u32::wrapping_add)
}

pub(crate) fn rd_u16(b: &[u8], at: usize) -> Option<u16> {
    let s = b.get(at..at.checked_add(2)?)?;
    Some(u16::from_le_bytes([s[0], s[1]]))
}

pub(crate) fn rd_u32(b: &[u8], at: usize) -> Option<u32> {
    let s = b.get(at..at.checked_add(4)?)?;
    Some(u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
}

pub(crate) fn rd_u64(b: &[u8], at: usize) -> Option<u64> {
    let s = b.get(at..at.checked_add(8)?)?;
    let mut w = [0u8; 8];
    w.copy_from_slice(s);
    Some(u64::from_le_bytes(w))
}
