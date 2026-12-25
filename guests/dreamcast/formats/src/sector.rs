//! Raw 2352 byte and cooked 2048 byte sectors, and the LBA and MSF address
//! conversion.

use crate::error::{Error, Result};

/// The bytes of a raw CD sector.
pub const SECTOR_RAW: usize = 2352;
/// The user data bytes of a mode 1 or mode 2 form 1 sector.
pub const SECTOR_COOKED: usize = 2048;
/// The sectors between the start of the disc and MSF 00:02:00.
pub const PREGAP: u32 = 150;
/// The first LBA of the high-density area.
pub const HIGH_DENSITY_LBA: u32 = 45000;

const SYNC: [u8; 12] = [0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0];
const SUBMODE_FORM2: u8 = 0x20;

/// The header of a raw sector.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct RawHeader {
    /// The minute, second and frame bytes as stored (BCD).
    pub msf: [u8; 3],
    /// The mode byte: 1, or 2 for mode 2.
    pub mode: u8,
}

impl RawHeader {
    /// The LBA the header's MSF names, if it is valid BCD.
    pub fn lba(&self) -> Option<u32> {
        let mut v = [0u32; 3];
        for (out, b) in v.iter_mut().zip(self.msf) {
            if b & 15 > 9 || b >> 4 > 9 {
                return None;
            }
            *out = u32::from(b >> 4) * 10 + u32::from(b & 15);
        }
        msf_to_lba(v[0], v[1], v[2])
    }
}

/// The MSF of an LBA, with the 150 sector pregap added.
pub fn lba_to_msf(lba: u32) -> (u32, u32, u32) {
    let n = lba + PREGAP;
    (n / (60 * 75), n / 75 % 60, n % 75)
}

/// The LBA of an MSF, or `None` before the pregap ends.
pub fn msf_to_lba(minute: u32, second: u32, frame: u32) -> Option<u32> {
    (minute * 60 * 75 + second * 75 + frame).checked_sub(PREGAP)
}

fn bcd(v: u32) -> u8 {
    u8::try_from(v / 10 * 16 + v % 10).unwrap_or(0)
}

/// Builds a raw mode 1 sector holding `user` (at most 2048 bytes, zero
/// padded) for `lba`; the EDC and ECC bytes are left zero.
pub fn encode_mode1(lba: u32, user: &[u8]) -> Vec<u8> {
    let mut s = vec![0u8; SECTOR_RAW];
    s[..12].copy_from_slice(&SYNC);
    let (m, sec, f) = lba_to_msf(lba);
    s[12] = bcd(m);
    s[13] = bcd(sec);
    s[14] = bcd(f);
    s[15] = 1;
    let n = user.len().min(SECTOR_COOKED);
    s[16..16 + n].copy_from_slice(&user[..n]);
    s
}

/// Reads the header of a raw sector.
pub fn header(raw: &[u8], lba: u32) -> Result<RawHeader> {
    if raw.len() < SECTOR_RAW {
        return Err(Error::OutOfRange);
    }
    if raw[..12] != SYNC {
        return Err(Error::BadSync(lba));
    }
    Ok(RawHeader {
        msf: [raw[12], raw[13], raw[14]],
        mode: raw[15],
    })
}

/// The user data of a raw sector: 2048 bytes of a mode 1 sector or of a
/// mode 2 form 1 sector, or the 2324 bytes of a mode 2 form 2 sector.
pub fn user_data(raw: &[u8], lba: u32) -> Result<&[u8]> {
    let h = header(raw, lba)?;
    match h.mode {
        1 => Ok(&raw[16..16 + SECTOR_COOKED]),
        2 if raw[18] & SUBMODE_FORM2 != 0 => Ok(&raw[24..24 + 2324]),
        2 => Ok(&raw[24..24 + SECTOR_COOKED]),
        m => Err(Error::BadMode(lba, m)),
    }
}
