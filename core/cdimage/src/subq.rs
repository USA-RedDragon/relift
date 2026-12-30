//! The Q channel of a CloneCD `.sub` file: 96 bytes per sector, eight
//! channels of 12 bytes (P, Q, R, S, T, U, V, W), of which only Q is read.

use crate::msf::Msf;

/// Bytes of sub-channel per sector.
pub const SUB_SIZE: usize = 96;

/// The position data of the Q channel in mode 1 (ADR 1).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SubQ {
    /// The control nibble: bit 2 marks a data track.
    pub control: u8,
    /// The ADR nibble.
    pub adr: u8,
    /// The track number, 0xA0 to 0xAA for lead-in points, from BCD.
    pub track: u8,
    /// The index within the track.
    pub index: u8,
    /// The time within the track.
    pub relative: Option<Msf>,
    /// The time on the disc.
    pub absolute: Option<Msf>,
    /// Whether the CRC of the ten data bytes matches.
    pub crc_ok: bool,
}

/// CRC-16 with polynomial 0x1021 and a zero start, as the Q channel uses
/// before storing it inverted.
pub fn crc16(data: &[u8]) -> u16 {
    let mut crc = 0u16;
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

fn bcd(v: u8) -> u8 {
    if v >> 4 < 10 && v & 15 < 10 {
        (v >> 4) * 10 + (v & 15)
    } else {
        v
    }
}

impl SubQ {
    /// Decode the Q channel of one sector's 96 bytes.
    pub fn parse(sub: &[u8; SUB_SIZE]) -> SubQ {
        let q = &sub[12..24];
        let stored = u16::from_be_bytes([q[10], q[11]]);
        SubQ {
            control: q[0] >> 4,
            adr: q[0] & 15,
            track: bcd(q[1]),
            index: bcd(q[2]),
            relative: Msf::from_bcd([q[3], q[4], q[5]]),
            absolute: Msf::from_bcd([q[7], q[8], q[9]]),
            crc_ok: !crc16(&q[..10]) == stored,
        }
    }
}
