//! The 1541's group code recording: every 4-bit nibble is written as 5
//! bits, a sync mark is a run of at least ten 1 bits, and a sector is a
//! header block (`$08`, checksum, sector, track, id, `$0F $0F`) and a data
//! block (`$07`, 256 bytes, checksum, two pad bytes), each after its own
//! sync. Decoding works on the track as a circular bit stream, so blocks
//! need not start on a byte boundary.

use crate::d64::{D64, SECTOR, sectors_per_track, speed_zone};

/// The 5-bit code of each nibble.
pub const ENCODE: [u8; 16] = [
    0x0A, 0x0B, 0x12, 0x13, 0x0E, 0x0F, 0x16, 0x17, 0x09, 0x19, 0x1A, 0x1B, 0x0D, 0x1D, 0x1E, 0x15,
];

/// The nibble of a 5-bit code, or `None` for a code no nibble has.
#[must_use]
pub fn decode_quintet(q: u8) -> Option<u8> {
    ENCODE.iter().position(|&c| c == q & 0x1F).map(|n| n as u8)
}

/// Encode bytes (a multiple of 4) to GCR (5 bytes per 4).
#[must_use]
pub fn encode(bytes: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(bytes.len() / 4 * 5);
    for group in bytes.chunks(4) {
        let mut bits: u64 = 0;
        for &b in group {
            bits = (bits << 10)
                | (u64::from(ENCODE[usize::from(b >> 4)]) << 5)
                | u64::from(ENCODE[usize::from(b & 15)]);
        }
        out.extend_from_slice(&bits.to_be_bytes()[3..8]);
    }
    out
}

/// Decode GCR bytes (a multiple of 5) to bytes; `None` on a bad code.
#[must_use]
pub fn decode(gcr: &[u8]) -> Option<Vec<u8>> {
    let mut out = Vec::with_capacity(gcr.len() / 5 * 4);
    for group in gcr.chunks(5) {
        let mut bits: u64 = 0;
        for &b in group {
            bits = (bits << 8) | u64::from(b);
        }
        for i in (0..8).rev() {
            let q = ((bits >> (i * 5)) & 0x1F) as u8;
            let n = decode_quintet(q)?;
            if i % 2 == 1 {
                out.push(n << 4);
            } else if let Some(last) = out.last_mut() {
                *last |= n;
            }
        }
    }
    Some(out)
}

/// The track sizes in bytes of the four speed zones at 300 rpm.
pub const ZONE_BYTES: [usize; 4] = [6250, 6666, 7142, 7692];

const SYNC: usize = 5;
const HEADER_GAP: usize = 9;
const PER_SECTOR: usize = SYNC + 10 + HEADER_GAP + SYNC + 325;

/// The GCR stream of one track of `disk` as the drive formats it: per
/// sector a sync, the header, a gap of `$55`, a sync, the data block and a
/// gap that spreads the sectors over the track's length.
#[must_use]
pub fn encode_track(disk: &D64, track: u8) -> Vec<u8> {
    let n = usize::from(sectors_per_track(track));
    let size = ZONE_BYTES[usize::from(speed_zone(track))];
    let gap = (size - n * PER_SECTOR) / n;
    let id = disk.id();
    let mut out = Vec::with_capacity(size);
    for s in 0..n as u8 {
        let data = disk.sector(track, s).unwrap_or(&[0u8; SECTOR]);
        out.extend_from_slice(&[0xFF; SYNC]);
        let check = s ^ track ^ id[1] ^ id[0];
        out.extend(encode(&[0x08, check, s, track, id[1], id[0], 0x0F, 0x0F]));
        out.extend_from_slice(&[0x55; HEADER_GAP]);
        out.extend_from_slice(&[0xFF; SYNC]);
        let mut block = Vec::with_capacity(260);
        block.push(0x07);
        block.extend_from_slice(data);
        block.push(data.iter().fold(0, |a, b| a ^ b));
        block.extend_from_slice(&[0, 0]);
        out.extend(encode(&block));
        out.extend(std::iter::repeat_n(0x55, gap));
    }
    out.resize(size, 0x55);
    out
}

/// A sector found on a track.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Found {
    /// The header's track.
    pub track: u8,
    /// The header's sector.
    pub sector: u8,
    /// The header's id, first byte first.
    pub id: [u8; 2],
    /// The header checksum matched.
    pub header_ok: bool,
    /// The data block, when one followed the header.
    pub data: Option<Vec<u8>>,
    /// The data checksum matched.
    pub data_ok: bool,
}

struct Bits<'a> {
    track: &'a [u8],
    pos: usize,
}

impl Bits<'_> {
    fn len(&self) -> usize {
        self.track.len() * 8
    }

    fn at(&self, i: usize) -> bool {
        let i = i % self.len();
        self.track[i / 8] & (0x80 >> (i % 8)) != 0
    }

    fn byte(&mut self) -> u8 {
        let mut b = 0u8;
        for _ in 0..8 {
            b = (b << 1) | u8::from(self.at(self.pos));
            self.pos += 1;
        }
        b
    }

    fn next_block(&mut self, limit: usize) -> Option<usize> {
        let mut ones = 0;
        while self.pos < limit {
            if self.at(self.pos) {
                ones += 1;
            } else if ones >= 10 {
                return Some(self.pos);
            } else {
                ones = 0;
            }
            self.pos += 1;
        }
        None
    }

    fn block(&mut self, gcr_len: usize) -> Option<Vec<u8>> {
        let raw: Vec<u8> = (0..gcr_len).map(|_| self.byte()).collect();
        decode(&raw)
    }
}

/// The sectors of a GCR track, in the order they pass the head from the
/// start of the stream.
#[must_use]
pub fn decode_track(track: &[u8]) -> Vec<Found> {
    let mut out: Vec<Found> = Vec::new();
    if track.is_empty() {
        return out;
    }
    let mut bits = Bits { track, pos: 0 };
    let limit = bits.len() + 8;
    while let Some(start) = bits.next_block(limit) {
        bits.pos = start;
        let save = bits.pos;
        let Some(h) = bits.block(10) else {
            bits.pos = save + 1;
            continue;
        };
        match h[0] {
            0x08 => out.push(Found {
                track: h[3],
                sector: h[2],
                id: [h[5], h[4]],
                header_ok: h[1] == h[2] ^ h[3] ^ h[4] ^ h[5],
                data: None,
                data_ok: false,
            }),
            0x07 => {
                bits.pos = save;
                if let (Some(d), Some(last)) = (bits.block(325), out.last_mut())
                    && last.data.is_none()
                {
                    let data = d[1..=SECTOR].to_vec();
                    last.data_ok = data.iter().fold(0, |a, b| a ^ b) == d[SECTOR + 1];
                    last.data = Some(data);
                }
            }
            _ => bits.pos = save + 1,
        }
    }
    out
}
