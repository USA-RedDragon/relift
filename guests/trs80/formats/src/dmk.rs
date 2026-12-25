//! DMK disk images: a 16-byte header, then each track as a 128-byte table
//! of 64 IDAM pointers and the raw bytes the controller sees.
//!
//! The header: byte 0 write protect (`0xFF`), byte 1 tracks, bytes 2-3 the
//! track length with the table (little endian), byte 4 the options (bit 4
//! single sided, bit 6 single density only, bit 7 ignore density), bytes
//! 12-15 `0x12345678` for a real-disk specification file. A pointer's bit
//! 15 is double density and its low 14 bits are the offset of the `0xFE`
//! mark from the start of the track, table included. Single density bytes
//! are stored twice unless option bit 6 or 7 is set. Sides are interleaved:
//! track 0 side 0, track 0 side 1, track 1 side 0.

use crate::crc;
use crate::disk::{Dam, Sector};
use crate::error::{Error, Result};

/// The header length.
pub const HEADER_LEN: usize = 16;
/// The IDAM pointer table length at the start of each track.
pub const TABLE_LEN: usize = 128;
/// The write-protect byte value of a protected image.
pub const WRITE_PROTECTED: u8 = 0xFF;
/// Option: one side.
pub const OPT_SINGLE_SIDED: u8 = 0x10;
/// Option: single density only; bytes stored once.
pub const OPT_SINGLE_DENSITY: u8 = 0x40;
/// Option: ignore density; every byte stored once.
pub const OPT_IGNORE_DENSITY: u8 = 0x80;
/// The real-disk flag at bytes 12-15.
pub const REAL_DISK: u32 = 0x1234_5678;
/// An IDAM pointer's double density bit.
pub const PTR_DOUBLE: u16 = 0x8000;
/// An IDAM pointer's offset bits.
pub const PTR_OFFSET: u16 = 0x3FFF;

const FM_DAM_WINDOW: usize = 30;
const MFM_DAM_WINDOW: usize = 43;

/// The 16-byte header.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Header {
    /// The write-protect byte.
    pub write_protect: u8,
    /// Tracks per side.
    pub tracks: u8,
    /// Bytes per track with the pointer table.
    pub track_len: u16,
    /// The options byte.
    pub options: u8,
    /// The real-disk word at bytes 12-15.
    pub real_disk: u32,
}

impl Header {
    /// Read the header.
    ///
    /// # Errors
    ///
    /// The bytes are fewer than 16.
    pub fn parse(bytes: &[u8]) -> Result<Header> {
        if bytes.len() < HEADER_LEN {
            return Err(Error::Truncated("DMK header"));
        }
        Ok(Header {
            write_protect: bytes[0],
            tracks: bytes[1],
            track_len: u16::from_le_bytes([bytes[2], bytes[3]]),
            options: bytes[4],
            real_disk: u32::from_le_bytes([bytes[12], bytes[13], bytes[14], bytes[15]]),
        })
    }

    /// Sides: 1 when option bit 4 is set, else 2.
    pub fn sides(&self) -> usize {
        if self.options & OPT_SINGLE_SIDED != 0 {
            1
        } else {
            2
        }
    }

    /// Whether single density bytes are stored once.
    pub fn single_bytes(&self) -> bool {
        self.options & (OPT_SINGLE_DENSITY | OPT_IGNORE_DENSITY) != 0
    }
}

/// One IDAM pointer of a track.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Idam {
    /// The physical track.
    pub track: u8,
    /// The side.
    pub side: u8,
    /// The offset of the `0xFE` mark in the track, table included.
    pub offset: usize,
    /// Double density.
    pub double_density: bool,
}

/// A DMK image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Dmk {
    /// The header.
    pub header: Header,
    /// Every IDAM pointer that was set, in track order.
    pub idams: Vec<Idam>,
    /// Every sector whose ID field was read; a sector with no data mark in
    /// reach has empty data and a bad data CRC.
    pub sectors: Vec<Sector>,
    /// Pointers that point at no `0xFE` byte.
    pub bad_pointers: usize,
}

fn read(track: &[u8], at: usize, step: usize, n: usize) -> Option<Vec<u8>> {
    (0..n).map(|i| track.get(at + i * step).copied()).collect()
}

impl Dmk {
    /// Parse a DMK image.
    ///
    /// # Errors
    ///
    /// The image is empty or shorter than its header; the header is a
    /// real-disk specification; the track length cannot hold the pointer
    /// table; or the tracks run past the end.
    pub fn parse(bytes: &[u8]) -> Result<Dmk> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        let header = Header::parse(bytes)?;
        if header.real_disk == REAL_DISK {
            return Err(Error::Unsupported(
                "a DMK real-disk specification names a host drive, not track data".into(),
            ));
        }
        let track_len = usize::from(header.track_len);
        if track_len <= TABLE_LEN || track_len > usize::from(PTR_OFFSET) + 1 {
            return Err(Error::Malformed(format!(
                "DMK track length {track_len} is outside 129..=16384"
            )));
        }
        let sides = header.sides();
        let count = usize::from(header.tracks) * sides;
        if HEADER_LEN + count * track_len > bytes.len() {
            return Err(Error::Truncated("DMK tracks"));
        }
        let mut dmk = Dmk {
            header,
            idams: Vec::new(),
            sectors: Vec::new(),
            bad_pointers: 0,
        };
        for i in 0..count {
            let start = HEADER_LEN + i * track_len;
            let t = &bytes[start..start + track_len];
            let track = (i / sides) as u8;
            let side = (i % sides) as u8;
            for p in t[..TABLE_LEN].as_chunks::<2>().0 {
                let ptr = u16::from_le_bytes([p[0], p[1]]);
                if ptr == 0 {
                    break;
                }
                let offset = usize::from(ptr & PTR_OFFSET);
                let double_density = ptr & PTR_DOUBLE != 0;
                dmk.idams.push(Idam {
                    track,
                    side,
                    offset,
                    double_density,
                });
                if offset < TABLE_LEN || t.get(offset) != Some(&0xFE) {
                    dmk.bad_pointers += 1;
                    continue;
                }
                let step = if double_density || header.single_bytes() {
                    1
                } else {
                    2
                };
                if let Some(s) = sector(t, offset, step, double_density, track, side, start) {
                    dmk.sectors.push(s);
                } else {
                    dmk.bad_pointers += 1;
                }
            }
        }
        Ok(dmk)
    }
}

fn sector(
    t: &[u8],
    offset: usize,
    step: usize,
    dd: bool,
    track: u8,
    side: u8,
    base: usize,
) -> Option<Sector> {
    let id = read(t, offset, step, 7)?;
    let id_crc = u16::from_be_bytes([id[5], id[6]]);
    let id_crc_ok = crc::field(dd, id[..5].iter().copied()) == id_crc;
    let len = 128usize << (id[4] & 3);
    let mut s = Sector {
        track,
        side,
        id_track: id[1],
        id_side: id[2],
        sector: id[3],
        size_code: id[4],
        double_density: dd,
        dam: Dam::Normal,
        id_crc_ok,
        data_crc_ok: false,
        offset: 0,
        data: Vec::new(),
    };
    let window = if dd { MFM_DAM_WINDOW } else { FM_DAM_WINDOW };
    let after = offset + 7 * step;
    for k in 0..window {
        let at = after + k * step;
        let Some(&b) = t.get(at) else {
            break;
        };
        let Some(dam) = Dam::from_byte(b) else {
            continue;
        };
        if dd && (at < 1 || t[at - 1] != 0xA1) {
            continue;
        }
        let Some(field) = read(t, at, step, len + 3) else {
            break;
        };
        let data_crc = u16::from_be_bytes([field[len + 1], field[len + 2]]);
        s.dam = dam;
        s.data_crc_ok = crc::field(dd, field[..=len].iter().copied()) == data_crc;
        s.offset = base + at + step;
        s.data = field[1..=len].to_vec();
        break;
    }
    Some(s)
}
