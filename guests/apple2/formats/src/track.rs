//! The bit-level track model every container reads into: a bitstream packed
//! most significant bit first, a bit count, and a quarter-track map.

use crate::gcr::{self, GcrError};

/// Quarter-track positions of a 5.25 inch disk (40 tracks of four).
pub const QUARTER_TRACKS: usize = 160;

/// One track as a ring of bits.
#[derive(Clone, Debug, PartialEq, Eq, Default)]
pub struct Track {
    /// The bits, most significant bit of byte 0 first.
    pub bits: Vec<u8>,
    /// How many bits of `bits` are part of the ring.
    pub bit_count: u32,
}

impl Track {
    /// A track of `bit_count` bits taken from `bits`.
    ///
    /// # Panics
    ///
    /// `bits` is too short for `bit_count`.
    #[must_use]
    pub fn new(bits: Vec<u8>, bit_count: u32) -> Track {
        assert!(bits.len() * 8 >= bit_count as usize, "too few bytes");
        Track { bits, bit_count }
    }

    /// A track of whole disk bytes, eight bits each (as a `.nib` file holds).
    #[must_use]
    pub fn from_nibbles(bytes: &[u8]) -> Track {
        Track {
            bits: bytes.to_vec(),
            bit_count: (bytes.len() * 8) as u32,
        }
    }

    /// Bit `i` of the ring, wrapping.
    #[must_use]
    pub fn bit(&self, i: u32) -> bool {
        if self.bit_count == 0 {
            return false;
        }
        let i = i % self.bit_count;
        self.bits[(i / 8) as usize] & (0x80 >> (i % 8)) != 0
    }

    /// The disk bytes a Disk II data latch yields over `revolutions` turns
    /// from bit 0: bits shift in, and a byte is out when its top bit is set.
    #[must_use]
    pub fn nibbles(&self, revolutions: u32) -> Vec<u8> {
        let mut out = Vec::new();
        let mut reg = 0u8;
        for i in 0..u64::from(self.bit_count) * u64::from(revolutions) {
            reg = (reg << 1) | u8::from(self.bit((i % u64::from(self.bit_count)) as u32));
            if reg & 0x80 != 0 {
                out.push(reg);
                reg = 0;
            }
        }
        out
    }

    /// Find the address and data fields of the track and decode them.
    #[must_use]
    pub fn scan(&self) -> TrackScan {
        let stream = self.nibbles(2);
        let mut found: Vec<FoundSector> = Vec::new();
        let mut address_errors = 0u32;
        let mut i = 0;
        while i + 14 <= stream.len() {
            let five = match (stream[i], stream[i + 1], stream[i + 2]) {
                (0xD5, 0xAA, 0x96) => false,
                (0xD5, 0xAA, 0xB5) => true,
                _ => {
                    i += 1;
                    continue;
                }
            };
            let f = &stream[i + 3..i + 11];
            let vol = gcr::decode_4and4(f[0], f[1]);
            let trk = gcr::decode_4and4(f[2], f[3]);
            let sec = gcr::decode_4and4(f[4], f[5]);
            let sum = gcr::decode_4and4(f[6], f[7]);
            if vol ^ trk ^ sec != sum {
                address_errors += 1;
                i += 3;
                continue;
            }
            let epilogue_ok = stream[i + 11..i + 13] == [0xDE, 0xAA];
            let len = if five {
                gcr::NIBBLES_53
            } else {
                gcr::NIBBLES_62
            };
            let mut j = i + 11;
            let mut data = Err(DataError::NoData);
            while j < stream.len() && j < i + 11 + 64 {
                if stream[j..].starts_with(&[0xD5, 0xAA, 0xAD]) {
                    data = match stream.get(j + 3..j + 3 + len) {
                        None => Err(DataError::NoData),
                        Some(n) => if five {
                            gcr::decode_53(n)
                        } else {
                            gcr::decode_62(n)
                        }
                        .map_err(DataError::Gcr),
                    };
                    break;
                }
                j += 1;
            }
            let dup = found
                .iter()
                .any(|s| s.sector == sec && s.track == trk && s.data.is_ok());
            if !dup {
                found.retain(|s| !(s.sector == sec && s.track == trk));
                found.push(FoundSector {
                    volume: vol,
                    track: trk,
                    sector: sec,
                    five_and_three: five,
                    epilogue_ok,
                    data,
                });
            }
            i += 11;
        }
        found.sort_by_key(|s| s.sector);
        TrackScan {
            bit_count: self.bit_count,
            sectors: found,
            address_errors,
        }
    }
}

/// Why a data field gave no sector.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DataError {
    /// No data prologue (or too few nibbles) after the address field.
    NoData,
    /// The data field did not decode.
    Gcr(GcrError),
}

/// One sector found on a track.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FoundSector {
    /// The volume number of the address field.
    pub volume: u8,
    /// The track number of the address field.
    pub track: u8,
    /// The physical sector number of the address field.
    pub sector: u8,
    /// Whether the fields use 5-and-3 coding.
    pub five_and_three: bool,
    /// Whether the address epilogue starts `DE AA`.
    pub epilogue_ok: bool,
    /// The 256 bytes, or why there are none.
    pub data: Result<[u8; 256], DataError>,
}

/// Everything a scan of one track found.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct TrackScan {
    /// The track's bit count.
    pub bit_count: u32,
    /// The sectors, by physical sector number.
    pub sectors: Vec<FoundSector>,
    /// Address fields whose checksum failed.
    pub address_errors: u32,
}

impl TrackScan {
    /// Sectors whose data field did not decode.
    #[must_use]
    pub fn data_errors(&self) -> usize {
        self.sectors.iter().filter(|s| s.data.is_err()).count()
    }

    /// Checksum failures: address fields and data fields.
    #[must_use]
    pub fn checksum_errors(&self) -> usize {
        self.address_errors as usize
            + self
                .sectors
                .iter()
                .filter(|s| matches!(s.data, Err(DataError::Gcr(GcrError::BadChecksum))))
                .count()
    }
}

/// The kind of media a disk image holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Media {
    /// 5.25 inch.
    Floppy525,
    /// 3.5 inch.
    Floppy35,
}

/// A disk as quarter tracks of bit rings.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Disk {
    /// The media.
    pub media: Media,
    /// For each quarter track, the index into `tracks`, if it has data.
    pub map: Vec<Option<usize>>,
    /// The distinct tracks.
    pub tracks: Vec<Track>,
}

impl Disk {
    /// A 5.25 inch disk with no tracks.
    #[must_use]
    pub fn empty() -> Disk {
        Disk {
            media: Media::Floppy525,
            map: vec![None; QUARTER_TRACKS],
            tracks: Vec::new(),
        }
    }

    /// A disk whose whole track `t` sits at quarter track `4t`, and is also
    /// read from the quarter tracks next to it.
    #[must_use]
    pub fn from_whole_tracks(tracks: Vec<Track>) -> Disk {
        let mut d = Disk::empty();
        for (t, track) in tracks.into_iter().enumerate() {
            let idx = d.tracks.len();
            d.tracks.push(track);
            for q in [4 * t, 4 * t + 1] {
                if q < QUARTER_TRACKS {
                    d.map[q] = Some(idx);
                }
            }
            if t > 0 {
                d.map[4 * t - 1] = Some(idx);
            }
        }
        d
    }

    /// The track at quarter track `q`.
    #[must_use]
    pub fn quarter(&self, q: usize) -> Option<&Track> {
        self.map.get(q).copied().flatten().map(|i| &self.tracks[i])
    }

    /// The quarter tracks that have data, with their track.
    pub fn mapped(&self) -> impl Iterator<Item = (usize, &Track)> {
        self.map
            .iter()
            .enumerate()
            .filter_map(|(q, i)| i.map(|i| (q, &self.tracks[i])))
    }
}

/// A writer of track bits.
#[derive(Clone, Debug, Default)]
pub struct BitWriter {
    bits: Vec<u8>,
    count: u32,
}

impl BitWriter {
    /// One bit.
    pub fn bit(&mut self, b: bool) {
        if self.count.is_multiple_of(8) {
            self.bits.push(0);
        }
        if b && let Some(last) = self.bits.last_mut() {
            *last |= 0x80 >> (self.count % 8);
        }
        self.count += 1;
    }

    /// A disk byte, eight bits.
    pub fn byte(&mut self, v: u8) {
        for i in (0..8).rev() {
            self.bit(v >> i & 1 != 0);
        }
    }

    /// Several disk bytes.
    pub fn bytes(&mut self, v: &[u8]) {
        for &b in v {
            self.byte(b);
        }
    }

    /// `n` ten-bit self-sync bytes (`FF` and two zero bits).
    pub fn sync(&mut self, n: usize) {
        for _ in 0..n {
            self.byte(0xFF);
            self.bit(false);
            self.bit(false);
        }
    }

    /// The finished track.
    #[must_use]
    pub fn finish(self) -> Track {
        Track {
            bits: self.bits,
            bit_count: self.count,
        }
    }
}
