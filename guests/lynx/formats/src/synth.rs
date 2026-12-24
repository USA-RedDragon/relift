//! Synthetic images for tests and tools; never game data.

use crate::lnx::HEADER_LEN;

/// A `.lnx` image of `bank0` and `bank1` bytes (multiples of 256) with a
/// filler pattern that is not any real loader.
pub fn lnx(bank0: usize, bank1: usize, name: &str, rotation: u8, eeprom: u8) -> Vec<u8> {
    let mut v = vec![0u8; HEADER_LEN];
    v[..4].copy_from_slice(b"LYNX");
    v[4..6].copy_from_slice(&((bank0 / 256) as u16).to_le_bytes());
    v[6..8].copy_from_slice(&((bank1 / 256) as u16).to_le_bytes());
    v[8..10].copy_from_slice(&1u16.to_le_bytes());
    v[10..10 + name.len()].copy_from_slice(name.as_bytes());
    v[42..46].copy_from_slice(b"Test");
    v[58] = rotation;
    v[60] = eeprom;
    v.extend((0..bank0 + bank1).map(|i| (i % 251) as u8));
    v
}

/// A headerless image of `len` bytes.
pub fn headerless(len: usize) -> Vec<u8> {
    (0..len).map(|i| (i % 249) as u8).collect()
}

/// A BLL program loading at `load` with `payload` data bytes; the length
/// field is right unless `bad_length` is set.
pub fn bll(load: u16, payload: usize, bad_length: bool) -> Vec<u8> {
    let total = (10 + payload) as u16 + u16::from(bad_length);
    let mut v = vec![0x80, 0x08];
    v.extend(load.to_be_bytes());
    v.extend(total.to_be_bytes());
    v.extend(b"BS93");
    v.extend((0..payload).map(|i| (i % 7) as u8));
    v
}
