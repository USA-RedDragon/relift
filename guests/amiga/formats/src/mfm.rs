//! The Amiga trackdisk MFM layout: per sector two zero bytes, the
//! `$4489 $4489` sync, then the info longword (format `$FF`, track,
//! sector, sectors to the gap), the 16-byte label, the header and data
//! checksums and 512 data bytes, each block split into its odd bits then
//! its even bits; a checksum is the XOR of a block's split longwords
//! masked to the data bits. Source: the ROM Kernel Reference Manual,
//! Devices, trackdisk.device.

use crate::be::{put_u32, u32_at};
use crate::error::{Error, Result};

/// The sync word.
pub const SYNC: u16 = 0x4489;
/// The MFM bytes of one sector, from the zero bytes to the end of data.
pub const SECTOR_MFM: usize = 4 + 4 + 8 + 32 + 8 + 8 + 1024;
/// The MFM bytes of a double-density track as trackdisk writes it.
pub const TRACK_DD: usize = 12_668;
/// The MFM bytes of a high-density track.
pub const TRACK_HD: usize = 2 * TRACK_DD;

const DATA_BITS: u32 = 0x5555_5555;

fn split(data: &[u8], out: &mut Vec<u8>) {
    let start = out.len();
    out.resize(start + data.len() * 2, 0);
    for (i, w) in data.as_chunks::<4>().0.iter().enumerate() {
        let v = u32::from_be_bytes(*w);
        put_u32(out, start + i * 4, (v >> 1) & DATA_BITS);
        put_u32(out, start + data.len() + i * 4, v & DATA_BITS);
    }
}

fn join(mfm: &[u8], n: usize) -> Vec<u8> {
    let mut out = vec![0u8; n];
    for i in (0..n).step_by(4) {
        let odd = u32_at(mfm, i) & DATA_BITS;
        let even = u32_at(mfm, n + i) & DATA_BITS;
        put_u32(&mut out, i, (odd << 1) | even);
    }
    out
}

fn xor_sum(split: &[u8]) -> u32 {
    let mut s = 0u32;
    for i in (0..split.len()).step_by(4) {
        s ^= u32_at(split, i);
    }
    s & DATA_BITS
}

/// Set the clock bits of `buf`, whose data bits are in place: a clock bit
/// is 1 between two 0 data bits. `prev` is the data bit before `buf`.
pub fn add_clocks(buf: &mut [u8], mut prev: bool) {
    for byte in buf.iter_mut() {
        let mut b = *byte & 0x55;
        for k in 0..4 {
            let clock = 0x80u8 >> (2 * k);
            let data = clock >> 1;
            if !prev && b & data == 0 {
                b |= clock;
            }
            prev = b & data != 0;
        }
        *byte = b;
    }
}

/// One decoded sector.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Sector {
    /// The format byte (`$FF` for AmigaDOS).
    pub format: u8,
    /// The track number in the header (cylinder times 2 plus head).
    pub track: u8,
    /// The sector number.
    pub sector: u8,
    /// Sectors until the track gap.
    pub to_gap: u8,
    /// The 16 label bytes.
    pub label: [u8; 16],
    /// Whether the header checksum matches.
    pub header_ok: bool,
    /// Whether the data checksum matches.
    pub data_ok: bool,
    /// The 512 data bytes.
    pub data: Vec<u8>,
}

/// The MFM bytes of one AmigaDOS sector.
#[must_use]
pub fn encode_sector(track: u8, sector: u8, to_gap: u8, data: &[u8], prev: bool) -> Vec<u8> {
    assert_eq!(data.len(), 512, "a sector holds 512 bytes");
    let mut out = vec![0u8; 4];
    out.extend_from_slice(&[0x44, 0x89, 0x44, 0x89]);
    let mut body = Vec::with_capacity(SECTOR_MFM - 8);
    split(&[0xFF, track, sector, to_gap], &mut body);
    split(&[0u8; 16], &mut body);
    let hsum = xor_sum(&body);
    split(&hsum.to_be_bytes(), &mut body);
    let mut data_split = Vec::with_capacity(1024);
    split(data, &mut data_split);
    let dsum = xor_sum(&data_split);
    split(&dsum.to_be_bytes(), &mut body);
    body.extend_from_slice(&data_split);
    add_clocks(&mut out[..4], prev);
    add_clocks(&mut body, true);
    out.extend_from_slice(&body);
    out
}

/// The MFM bytes of a whole AmigaDOS track (`data` is all its sectors),
/// sector 0 first, the gap after the last sector filled with `$AA`.
#[must_use]
pub fn encode_track(track: u8, data: &[u8]) -> Vec<u8> {
    let sectors = data.len() / 512;
    let len = if sectors > 11 { TRACK_HD } else { TRACK_DD };
    let mut out = Vec::with_capacity(len);
    for s in 0..sectors {
        let prev = out.last().is_some_and(|b: &u8| b & 1 != 0);
        out.extend(encode_sector(
            track,
            s as u8,
            (sectors - s) as u8,
            &data[s * 512..(s + 1) * 512],
            prev,
        ));
    }
    let prev = out.last().is_some_and(|b: &u8| b & 1 != 0);
    let mut gap = vec![0u8; len.saturating_sub(out.len())];
    add_clocks(&mut gap, prev);
    out.extend(gap);
    out
}

struct Bits<'a> {
    b: &'a [u8],
    bits: usize,
}

impl Bits<'_> {
    fn bit(&self, i: usize) -> u8 {
        let i = i % self.bits;
        (self.b[i / 8] >> (7 - i % 8)) & 1
    }

    fn bytes(&self, at: usize, n: usize) -> Vec<u8> {
        (0..n)
            .map(|k| (0..8).fold(0u8, |v, j| (v << 1) | self.bit(at + k * 8 + j)))
            .collect()
    }

    fn word(&self, at: usize) -> u16 {
        (0..16).fold(0u16, |v, j| (v << 1) | u16::from(self.bit(at + j)))
    }
}

/// Decode every AmigaDOS sector of one revolution of MFM bits (`bits`
/// long, any bit alignment; the track wraps around). Sectors are returned
/// in the order they are found after the first sync.
pub fn decode_track(mfm: &[u8], bits: usize) -> Result<Vec<Sector>> {
    let bits = bits.min(mfm.len() * 8);
    if bits < SECTOR_MFM * 8 {
        return Err(Error::Malformed(format!(
            "an MFM track of {bits} bits is shorter than one sector"
        )));
    }
    let r = Bits { b: mfm, bits };
    let mut out = Vec::new();
    let mut seen = std::collections::BTreeSet::new();
    let mut i = 0usize;
    while i < bits {
        if r.word(i) == SYNC && r.word(i + 16) == SYNC {
            let mut at = i + 32;
            while r.word(at) == SYNC {
                at += 16;
            }
            let body = r.bytes(at, SECTOR_MFM - 8);
            let info = join(&body[0..8], 4);
            let label = join(&body[8..40], 16);
            let hsum = u32_at(&join(&body[40..48], 4), 0);
            let dsum = u32_at(&join(&body[48..56], 4), 0);
            let data = join(&body[56..], 512);
            let sector = Sector {
                format: info[0],
                track: info[1],
                sector: info[2],
                to_gap: info[3],
                label: label.try_into().expect("16 bytes"),
                header_ok: xor_sum(&body[0..40]) == hsum,
                data_ok: xor_sum(&body[56..]) == dsum,
                data,
            };
            if seen.insert(sector.sector) {
                out.push(sector);
            } else {
                break;
            }
            i = at + (SECTOR_MFM - 8) * 8;
        } else {
            i += 1;
        }
    }
    Ok(out)
}

/// The AmigaDOS data of a track, `sectors` long, from its MFM bits: every
/// sector 0 to `sectors - 1` must be present with both checksums right and
/// the AmigaDOS format byte, else the track is a custom format and the
/// reason is returned.
pub fn decode_dos_track(mfm: &[u8], bits: usize, sectors: usize) -> Result<Vec<u8>> {
    let found = decode_track(mfm, bits)?;
    let mut out = vec![0u8; sectors * 512];
    let mut have = vec![false; sectors];
    for s in found {
        let n = usize::from(s.sector);
        if s.format != 0xFF || n >= sectors || !s.header_ok || !s.data_ok {
            return Err(Error::Malformed(format!(
                "sector {n} is not an AmigaDOS sector (format {:#04x}, header {}, data {})",
                s.format, s.header_ok, s.data_ok
            )));
        }
        out[n * 512..(n + 1) * 512].copy_from_slice(&s.data);
        have[n] = true;
    }
    if let Some(n) = have.iter().position(|h| !h) {
        return Err(Error::Malformed(format!("sector {n} is missing")));
    }
    Ok(out)
}
