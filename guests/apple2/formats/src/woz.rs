//! WOZ 1, WOZ 2 and WOZ 2.1 disk images (Applesauce's reference): the header
//! and its CRC, the INFO, TMAP, TRKS and META chunks; other chunks are listed
//! and skipped.

use crate::crc::crc32;
use crate::error::{Error, Result};
use crate::track::{Disk, Media, QUARTER_TRACKS, Track};

const MAGIC_TAIL: [u8; 4] = [0xFF, 0x0A, 0x0D, 0x0A];
const WOZ1_TRACK: usize = 6656;
const WOZ1_BITS: usize = 6646;

/// Machine models by the compatible-hardware bits of INFO.
pub const HARDWARE: [(u16, &str); 9] = [
    (0x0001, "Apple ]["),
    (0x0002, "Apple ][ plus"),
    (0x0004, "Apple //e"),
    (0x0008, "Apple //c"),
    (0x0010, "Apple //e enhanced"),
    (0x0020, "Apple IIgs"),
    (0x0040, "Apple //c plus"),
    (0x0080, "Apple ///"),
    (0x0100, "Apple /// plus"),
];

/// How the CRC of the file compares with its header.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CrcStatus {
    /// The header CRC matches.
    Ok,
    /// The header holds 0: not computed.
    Unset,
    /// The header CRC differs from the file's.
    Mismatch {
        /// The CRC in the header.
        stored: u32,
        /// The CRC of the bytes after the header.
        computed: u32,
    },
}

/// The INFO chunk.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Info {
    /// The INFO version (1, 2 or 3).
    pub version: u8,
    /// The media.
    pub media: Media,
    /// Whether the image says the disk is write protected.
    pub write_protected: bool,
    /// Whether the tracks are synchronized.
    pub synchronized: bool,
    /// Whether the tracks are cleaned of fake bits.
    pub cleaned: bool,
    /// The creator string.
    pub creator: String,
    /// Disk sides (2 and later).
    pub sides: u8,
    /// Boot sector format: 0 unknown, 1 16-sector, 2 13-sector, 3 both.
    pub boot_sector_format: u8,
    /// Optimal bit timing in 125 ns units (32 is 4 us).
    pub optimal_bit_timing: u8,
    /// Compatible hardware bits.
    pub compatible_hardware: u16,
    /// RAM in KiB the disk needs, 0 unknown.
    pub required_ram: u16,
    /// Blocks of the largest track.
    pub largest_track: u16,
    /// First block of FLUX data (3 and later).
    pub flux_block: u16,
    /// Blocks of the largest flux track (3 and later).
    pub largest_flux_track: u16,
}

impl Info {
    /// The names of the machines the compatibility bits list.
    #[must_use]
    pub fn hardware_names(&self) -> Vec<&'static str> {
        HARDWARE
            .iter()
            .filter(|(b, _)| self.compatible_hardware & b != 0)
            .map(|(_, n)| *n)
            .collect()
    }
}

/// A chunk of the file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ChunkRef {
    /// The four-letter id.
    pub id: String,
    /// The offset of its data.
    pub offset: usize,
    /// The size of its data.
    pub size: usize,
}

/// A track's record in a WOZ 2 TRKS chunk, or a WOZ 1 record summary.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct TrackRecord {
    /// The first 512-byte block (WOZ 2), 0 for WOZ 1.
    pub start_block: u16,
    /// Blocks used (WOZ 2), 0 for WOZ 1.
    pub block_count: u16,
    /// Bits in the track.
    pub bit_count: u32,
    /// WOZ 1: the splice point, or 0xFFFF.
    pub splice_point: u16,
}

/// A parsed WOZ file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Woz {
    /// 1 or 2: the container version of the magic.
    pub container: u8,
    /// The CRC check.
    pub crc: CrcStatus,
    /// The INFO chunk.
    pub info: Info,
    /// The 160 quarter-track map entries (0xFF none).
    pub tmap: Vec<u8>,
    /// The track records, in TRKS order.
    pub records: Vec<TrackRecord>,
    /// The tracks, in TRKS order.
    pub tracks: Vec<Track>,
    /// META key and value pairs in file order.
    pub meta: Vec<(String, String)>,
    /// The FLUX map when a FLUX chunk is present.
    pub flux_map: Option<Vec<u8>>,
    /// Every chunk of the file in order.
    pub chunks: Vec<ChunkRef>,
}

fn le16(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}

fn le32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

impl Woz {
    /// Parse a file, failing on a CRC mismatch.
    ///
    /// # Errors
    ///
    /// The file is not a WOZ image, a chunk is outside the file, or the CRC
    /// in the header does not match.
    pub fn parse(bytes: &[u8]) -> Result<Woz> {
        let w = Woz::parse_lenient(bytes)?;
        if let CrcStatus::Mismatch { stored, computed } = w.crc {
            return Err(Error::Malformed(format!(
                "WOZ CRC mismatch: header {stored:08X}, file {computed:08X}"
            )));
        }
        Ok(w)
    }

    /// Parse a file and report a CRC mismatch in `crc` instead of failing.
    ///
    /// # Errors
    ///
    /// The file is not a WOZ image or a chunk is outside the file.
    pub fn parse_lenient(bytes: &[u8]) -> Result<Woz> {
        if bytes.len() < 12 {
            return Err(Error::Malformed("shorter than the WOZ header".into()));
        }
        let container = match &bytes[..4] {
            b"WOZ1" => 1,
            b"WOZ2" => 2,
            _ => return Err(Error::Malformed("not a WOZ file".into())),
        };
        if bytes[4..8] != MAGIC_TAIL {
            return Err(Error::Malformed(
                "the WOZ header's FF 0A 0D 0A check bytes are damaged".into(),
            ));
        }
        let stored = le32(bytes, 8);
        let computed = crc32(&bytes[12..]);
        let crc = if stored == 0 {
            CrcStatus::Unset
        } else if stored == computed {
            CrcStatus::Ok
        } else {
            CrcStatus::Mismatch { stored, computed }
        };
        let mut chunks = Vec::new();
        let mut at = 12;
        while at < bytes.len() {
            if at + 8 > bytes.len() {
                return Err(Error::Malformed("a chunk header is cut off".into()));
            }
            let id = String::from_utf8_lossy(&bytes[at..at + 4]).into_owned();
            let size = le32(bytes, at + 4) as usize;
            let offset = at + 8;
            if offset.checked_add(size).is_none_or(|e| e > bytes.len()) {
                return Err(Error::Bounds {
                    what: format!("chunk {id}"),
                    offset: offset as u64,
                    len: size as u64,
                    file_len: bytes.len() as u64,
                });
            }
            chunks.push(ChunkRef { id, offset, size });
            at = offset + size;
        }
        let find = |id: &str| chunks.iter().find(|c| c.id == id);
        let data = |c: &ChunkRef| &bytes[c.offset..c.offset + c.size];
        let info_c = find("INFO").ok_or_else(|| Error::Malformed("no INFO chunk".into()))?;
        let info = parse_info(data(info_c))?;
        let tmap_c = find("TMAP").ok_or_else(|| Error::Malformed("no TMAP chunk".into()))?;
        if tmap_c.size < QUARTER_TRACKS {
            return Err(Error::Malformed("the TMAP chunk is under 160 bytes".into()));
        }
        let tmap = data(tmap_c)[..QUARTER_TRACKS].to_vec();
        let trks_c = find("TRKS").ok_or_else(|| Error::Malformed("no TRKS chunk".into()))?;
        let (records, tracks) = if container == 1 {
            parse_trks1(data(trks_c))?
        } else {
            parse_trks2(bytes, trks_c)?
        };
        for (q, &m) in tmap.iter().enumerate() {
            if m != 0xFF && usize::from(m) >= tracks.len() {
                return Err(Error::Malformed(format!(
                    "TMAP quarter track {q} names track {m} of {}",
                    tracks.len()
                )));
            }
        }
        let meta = find("META").map_or(Ok(Vec::new()), |c| parse_meta(data(c)))?;
        let flux_map = find("FLUX").map(|c| data(c)[..data(c).len().min(QUARTER_TRACKS)].to_vec());
        Ok(Woz {
            container,
            crc,
            info,
            tmap,
            records,
            tracks,
            meta,
            flux_map,
            chunks,
        })
    }

    /// The disk the tracks and the TMAP make.
    #[must_use]
    pub fn disk(&self) -> Disk {
        Disk {
            media: self.info.media,
            map: self
                .tmap
                .iter()
                .map(|&m| (m != 0xFF).then_some(usize::from(m)))
                .collect(),
            tracks: self.tracks.clone(),
        }
    }

    /// The ids of chunks this reader lists and skips.
    #[must_use]
    pub fn skipped_chunks(&self) -> Vec<&str> {
        self.chunks
            .iter()
            .map(|c| c.id.as_str())
            .filter(|id| !matches!(*id, "INFO" | "TMAP" | "TRKS" | "META"))
            .collect()
    }
}

fn parse_info(d: &[u8]) -> Result<Info> {
    if d.len() < 37 {
        return Err(Error::Malformed("the INFO chunk is under 37 bytes".into()));
    }
    let version = d[0];
    if !(1..=3).contains(&version) {
        return Err(Error::Unsupported(format!("INFO version {version}")));
    }
    let media = match d[1] {
        1 => Media::Floppy525,
        2 => Media::Floppy35,
        n => return Err(Error::Malformed(format!("disk type {n}"))),
    };
    let creator = String::from_utf8_lossy(&d[5..37]).trim_end().to_string();
    let has2 = version >= 2 && d.len() >= 46;
    let has3 = version >= 3 && d.len() >= 50;
    Ok(Info {
        version,
        media,
        write_protected: d[2] == 1,
        synchronized: d[3] == 1,
        cleaned: d[4] == 1,
        creator,
        sides: if has2 { d[37] } else { 1 },
        boot_sector_format: if has2 { d[38] } else { 0 },
        optimal_bit_timing: if has2 { d[39] } else { 32 },
        compatible_hardware: if has2 { le16(d, 40) } else { 0 },
        required_ram: if has2 { le16(d, 42) } else { 0 },
        largest_track: if has2 { le16(d, 44) } else { 0 },
        flux_block: if has3 { le16(d, 46) } else { 0 },
        largest_flux_track: if has3 { le16(d, 48) } else { 0 },
    })
}

fn parse_trks1(d: &[u8]) -> Result<(Vec<TrackRecord>, Vec<Track>)> {
    if !d.len().is_multiple_of(WOZ1_TRACK) {
        return Err(Error::Malformed(
            "the WOZ 1 TRKS chunk is not whole 6656-byte records".into(),
        ));
    }
    let mut records = Vec::new();
    let mut tracks = Vec::new();
    for r in d.chunks(WOZ1_TRACK) {
        let used = usize::from(le16(r, WOZ1_BITS));
        let bit_count = u32::from(le16(r, WOZ1_BITS + 2));
        if used > WOZ1_BITS || bit_count as usize > used * 8 {
            return Err(Error::Malformed(
                "a WOZ 1 track record counts more bits than it holds".into(),
            ));
        }
        records.push(TrackRecord {
            start_block: 0,
            block_count: 0,
            bit_count,
            splice_point: le16(r, WOZ1_BITS + 4),
        });
        tracks.push(Track::new(r[..used].to_vec(), bit_count));
    }
    Ok((records, tracks))
}

fn parse_trks2(bytes: &[u8], c: &ChunkRef) -> Result<(Vec<TrackRecord>, Vec<Track>)> {
    if c.size < QUARTER_TRACKS * 8 {
        return Err(Error::Malformed(
            "the WOZ 2 TRKS chunk is under 1280 bytes".into(),
        ));
    }
    let d = &bytes[c.offset..c.offset + c.size];
    let mut records = Vec::new();
    let mut tracks = Vec::new();
    for i in 0..QUARTER_TRACKS {
        let e = &d[i * 8..i * 8 + 8];
        let (start, count, bits) = (le16(e, 0), le16(e, 2), le32(e, 4));
        if start == 0 && count == 0 {
            records.push(TrackRecord {
                start_block: 0,
                block_count: 0,
                bit_count: 0,
                splice_point: 0xFFFF,
            });
            tracks.push(Track::default());
            continue;
        }
        let off = usize::from(start) * 512;
        let len = usize::from(count) * 512;
        if off + len > bytes.len() || start < 3 {
            return Err(Error::Bounds {
                what: format!("track {i} bitstream"),
                offset: off as u64,
                len: len as u64,
                file_len: bytes.len() as u64,
            });
        }
        if u64::from(bits) > len as u64 * 8 {
            return Err(Error::Malformed(format!(
                "track {i} counts {bits} bits in {len} bytes"
            )));
        }
        records.push(TrackRecord {
            start_block: start,
            block_count: count,
            bit_count: bits,
            splice_point: 0xFFFF,
        });
        tracks.push(Track::new(bytes[off..off + len].to_vec(), bits));
    }
    while records.last().is_some_and(|r| r.block_count == 0) {
        records.pop();
        tracks.pop();
    }
    Ok((records, tracks))
}

fn parse_meta(d: &[u8]) -> Result<Vec<(String, String)>> {
    let s = std::str::from_utf8(d)
        .map_err(|_| Error::Malformed("the META chunk is not UTF-8".into()))?;
    Ok(s.split('\n')
        .filter(|l| !l.is_empty())
        .map(|l| match l.split_once('\t') {
            Some((k, v)) => (k.to_string(), v.to_string()),
            None => (l.to_string(), String::new()),
        })
        .collect())
}
