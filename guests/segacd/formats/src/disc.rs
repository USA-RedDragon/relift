use std::path::Path;
use std::sync::Arc;

use crate::error::Error;
use crate::msf::{LEAD_IN, Msf};
use crate::source::{ByteSource, FileSource};
use crate::{RAW_SIZE, USER_SIZE, chd_image, cue};

/// What a track holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TrackKind {
    /// Red Book stereo audio.
    Audio,
    /// Yellow Book mode 1 data.
    Mode1,
    /// Yellow Book mode 2 data, read as form 1.
    Mode2,
}

impl TrackKind {
    /// True for the two data kinds.
    pub fn is_data(self) -> bool {
        self != TrackKind::Audio
    }

    fn user_offset(self) -> usize {
        match self {
            TrackKind::Mode2 => 24,
            _ => 16,
        }
    }
}

/// One table-of-contents entry, in logical sectors.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Track {
    /// Track number, from 1.
    pub number: u8,
    /// What the track holds.
    pub kind: TrackKind,
    /// Logical sector of index 01.
    pub start: u32,
    /// Sectors from index 01 to the next track's index 00 or pregap, or to the lead-out.
    pub length: u32,
    /// Logical sector of index 00, when the image has one.
    pub index0: Option<u32>,
    /// Silent sectors before index 01 that the image does not store.
    pub pregap: u32,
    /// Silent sectors after the track that the image does not store.
    pub postgap: u32,
}

impl Track {
    /// The sector after the last one of the track.
    pub fn end(&self) -> u32 {
        self.start + self.length
    }
}

/// A table-of-contents line with its time address.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct TocEntry {
    pub number: u8,
    pub kind: TrackKind,
    pub start: u32,
    pub msf: Msf,
}

/// The table of contents: tracks and the lead-out.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Toc {
    pub entries: Vec<TocEntry>,
    pub lead_out: u32,
    pub lead_out_msf: Msf,
}

impl Toc {
    /// The first track number.
    pub fn first(&self) -> u8 {
        self.entries.first().map_or(0, |e| e.number)
    }

    /// The last track number.
    pub fn last(&self) -> u8 {
        self.entries.last().map_or(0, |e| e.number)
    }
}

#[derive(Clone)]
pub(crate) struct Src {
    pub source: Arc<dyn ByteSource>,
    pub frame0: u64,
    pub stride: u32,
    pub cooked: bool,
    pub swap: bool,
}

struct Segment {
    start: u32,
    kind: TrackKind,
    src: Option<Src>,
}

pub(crate) struct FileTrack {
    pub number: u8,
    pub kind: TrackKind,
    pub index0: Option<u64>,
    pub index1: u64,
    pub pregap: u32,
    pub postgap: u32,
}

pub(crate) struct FileSpec {
    pub src: Src,
    pub frames: u64,
    pub tracks: Vec<FileTrack>,
}

/// A disc: its tracks, and sector access over all of them.
pub struct Disc {
    tracks: Vec<Track>,
    segments: Vec<Segment>,
    lead_out: u32,
    subcode: Option<FileSource>,
}

const SUBCODE_SIZE: usize = 96;

fn to_u32(v: u64) -> Result<u32, Error> {
    u32::try_from(v).map_err(|_| Error::Truncated)
}

/// Evidence available for the EDC in a packed data sector.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SectorEdc {
    /// No applicable EDC or no EDC supplied by the dump.
    Unknown,
    /// The EDC was synthesized for a cooked source or matched the raw data at staging.
    Verified,
    /// A supplied nonzero EDC did not match the raw data before any correction.
    Mismatch,
}

impl Disc {
    pub(crate) fn assemble(files: Vec<FileSpec>) -> Result<Disc, Error> {
        let mut tracks = Vec::new();
        let mut segments = Vec::new();
        let mut pos: u32 = 0;
        for file in files {
            for (k, t) in file.tracks.iter().enumerate() {
                let span_start = if k == 0 {
                    0
                } else {
                    t.index0.unwrap_or(t.index1)
                };
                let span_end = file
                    .tracks
                    .get(k + 1)
                    .map_or(file.frames, |n| n.index0.unwrap_or(n.index1));
                if t.index1 < span_start || t.index1 > span_end || span_end > file.frames {
                    return Err(Error::Cue(format!(
                        "track {} indexes outside its file",
                        t.number
                    )));
                }
                if t.index0.is_some_and(|i| i > t.index1) {
                    return Err(Error::Cue(format!(
                        "track {} index 00 after index 01",
                        t.number
                    )));
                }
                if t.pregap > 0 {
                    segments.push(Segment {
                        start: pos,
                        kind: t.kind,
                        src: None,
                    });
                    pos += t.pregap;
                }
                let len = to_u32(span_end - span_start)?;
                let mut src = file.src.clone();
                src.frame0 += span_start;
                segments.push(Segment {
                    start: pos,
                    kind: t.kind,
                    src: Some(src),
                });
                tracks.push(Track {
                    number: t.number,
                    kind: t.kind,
                    start: pos + to_u32(t.index1 - span_start)?,
                    length: 0,
                    index0: t.index0.map(|i| pos + (i - span_start) as u32),
                    pregap: t.pregap,
                    postgap: t.postgap,
                });
                pos += len;
                if t.postgap > 0 {
                    segments.push(Segment {
                        start: pos,
                        kind: t.kind,
                        src: None,
                    });
                    pos += t.postgap;
                }
            }
        }
        if tracks.is_empty() {
            return Err(Error::NoTracks);
        }
        let lead_out = pos;
        for i in 0..tracks.len() {
            let next = tracks
                .get(i + 1)
                .map_or(lead_out, |n| n.index0.unwrap_or(n.start - n.pregap));
            tracks[i].length = next.saturating_sub(tracks[i].start);
        }
        Ok(Disc {
            tracks,
            segments,
            lead_out,
            subcode: None,
        })
    }

    /// Opens an image by extension (`cue`, `chd`, `iso`, `bin`), else by content.
    pub fn open(path: &Path) -> Result<Disc, Error> {
        let ext = path
            .extension()
            .and_then(|e| e.to_str())
            .map(str::to_ascii_lowercase);
        match ext.as_deref() {
            Some("cue") => cue::open(path),
            Some("chd") => chd_image::open(std::fs::File::open(path)?),
            _ => {
                let mut magic = [0u8; 8];
                let src = FileSource::open(path)?;
                if src.len() >= 8 {
                    src.read_at(0, &mut magic)?;
                }
                if &magic == b"MComprHD" {
                    chd_image::open(std::fs::File::open(path)?)
                } else {
                    Disc::from_image(Arc::new(src))
                }
            }
        }
    }

    /// A single-track image: `.iso` (2048-byte sectors) or `.bin` (2352-byte
    /// sectors, data with a sync pattern or audio without).
    /// coverage: segacd/formats image.iso image.bin
    pub fn from_image(source: Arc<dyn ByteSource>) -> Result<Disc, Error> {
        let len = source.len();
        let mut head = [0u8; 16];
        if len >= 16 {
            source.read_at(0, &mut head)?;
        }
        let sync = head[..12] == crate::SYNC;
        let (stride, cooked, kind) = if sync && len.is_multiple_of(RAW_SIZE as u64) {
            let kind = if head[15] == 2 {
                TrackKind::Mode2
            } else {
                TrackKind::Mode1
            };
            (RAW_SIZE as u32, false, kind)
        } else if len.is_multiple_of(USER_SIZE as u64) && len > 0 {
            (USER_SIZE as u32, true, TrackKind::Mode1)
        } else if len.is_multiple_of(RAW_SIZE as u64) && len > 0 {
            (RAW_SIZE as u32, false, TrackKind::Audio)
        } else {
            return Err(Error::UnknownFormat);
        };
        Disc::assemble(vec![FileSpec {
            src: Src {
                source,
                frame0: 0,
                stride,
                cooked,
                swap: false,
            },
            frames: len / u64::from(stride),
            tracks: vec![FileTrack {
                number: 1,
                kind,
                index0: None,
                index1: 0,
                pregap: 0,
                postgap: 0,
            }],
        }])
    }

    pub(crate) fn attach_subcode(&mut self, source: FileSource) -> Result<(), Error> {
        let expected = u64::from(self.lead_out) * SUBCODE_SIZE as u64;
        match source.len().cmp(&expected) {
            std::cmp::Ordering::Less => return Err(Error::Truncated),
            std::cmp::Ordering::Greater => {
                return Err(Error::Cue("SUB size does not match the disc".into()));
            }
            std::cmp::Ordering::Equal => self.subcode = Some(source),
        }
        Ok(())
    }

    /// Returns the packed P–W symbols of a program sector from an adjacent CUE SUB file.
    /// The sidecar stores 12 consecutive bytes per channel, P first, with one block
    /// per LBA starting at zero. The resulting symbols put P at bit 7 and W at bit 0.
    /// `None` means the image has no sidecar; the drive may synthesize P and Q.
    pub fn read_subcode(&self, lba: u32) -> Result<Option<[u8; SUBCODE_SIZE]>, Error> {
        if lba >= self.lead_out {
            return Err(Error::OutOfRange(lba));
        }
        let Some(source) = &self.subcode else {
            return Ok(None);
        };
        let mut stored = [0u8; SUBCODE_SIZE];
        source.read_at(u64::from(lba) * SUBCODE_SIZE as u64, &mut stored)?;
        let mut symbols = [0u8; SUBCODE_SIZE];
        for (i, symbol) in symbols.iter_mut().enumerate() {
            for channel in 0..8 {
                let bit = (stored[channel * 12 + i / 8] >> (7 - i % 8)) & 1;
                *symbol |= bit << (7 - channel);
            }
        }
        Ok(Some(symbols))
    }

    /// The tracks in order.
    pub fn tracks(&self) -> &[Track] {
        &self.tracks
    }

    /// The track with this number.
    pub fn track(&self, number: u8) -> Option<&Track> {
        self.tracks.iter().find(|t| t.number == number)
    }

    /// The track whose range from index 01 holds this sector.
    pub fn track_at(&self, lba: u32) -> Option<&Track> {
        self.tracks
            .iter()
            .rev()
            .find(|t| t.start <= lba && lba < t.end())
    }

    /// The first sector past the last track.
    pub fn lead_out(&self) -> u32 {
        self.lead_out
    }

    /// The table of contents.
    pub fn toc(&self) -> Toc {
        Toc {
            entries: self
                .tracks
                .iter()
                .map(|t| TocEntry {
                    number: t.number,
                    kind: t.kind,
                    start: t.start,
                    msf: Msf::from_lba(t.start),
                })
                .collect(),
            lead_out: self.lead_out,
            lead_out_msf: Msf::from_lba(self.lead_out),
        }
    }

    /// Sectors from the start of the first track to the lead-out.
    pub fn sector_count(&self) -> u32 {
        self.lead_out
    }

    /// The lead-in length in sectors.
    pub fn lead_in(&self) -> u32 {
        LEAD_IN
    }

    fn locate(&self, lba: u32) -> Result<&Segment, Error> {
        if lba >= self.lead_out {
            return Err(Error::OutOfRange(lba));
        }
        let i = self.segments.partition_point(|s| s.start <= lba);
        self.segments
            .get(i.wrapping_sub(1))
            .ok_or(Error::OutOfRange(lba))
    }

    /// The 2048 bytes of user data of a data sector; silent gaps read as zeros.
    pub fn read_sector(&self, lba: u32) -> Result<[u8; USER_SIZE], Error> {
        let seg = self.locate(lba)?;
        if !seg.kind.is_data() {
            return Err(Error::NotData(lba));
        }
        let mut out = [0u8; USER_SIZE];
        let Some(src) = &seg.src else {
            return Ok(out);
        };
        let at = src.frame0 + u64::from(lba - seg.start);
        let base = at * u64::from(src.stride);
        let off = if src.cooked {
            0
        } else {
            seg.kind.user_offset()
        };
        src.source.read_at(base + off as u64, &mut out)?;
        Ok(out)
    }

    /// The 2352 raw bytes of a sector. Cooked data gets a synthesized sync
    /// pattern, header and, for mode 2, form 1 subheader; EDC and ECC bytes
    /// are zero. Audio comes back as little-endian 16-bit stereo.
    pub fn read_raw(&self, lba: u32) -> Result<[u8; RAW_SIZE], Error> {
        let seg = self.locate(lba)?;
        let mut out = [0u8; RAW_SIZE];
        match &seg.src {
            Some(src) if !src.cooked => {
                let at = src.frame0 + u64::from(lba - seg.start);
                src.source.read_at(at * u64::from(src.stride), &mut out)?;
                if src.swap && seg.kind == TrackKind::Audio {
                    for pair in out.as_chunks_mut::<2>().0 {
                        pair.swap(0, 1);
                    }
                }
            }
            Some(_) | None if seg.kind.is_data() => {
                let user = self.read_sector(lba)?;
                synthesize(seg.kind, lba, &user, &mut out);
            }
            _ => {}
        }
        Ok(out)
    }

    /// Prepares the EDC of a raw-length data record produced by [`Self::read_raw`].
    /// Completes cooked records; preserves all original raw data, even on a mismatch.
    ///
    /// # Errors
    /// The LBA is outside the disc.
    pub fn packed_edc(&self, lba: u32, raw: &mut [u8; RAW_SIZE]) -> Result<SectorEdc, Error> {
        let seg = self.locate(lba)?;
        if !seg.kind.is_data() {
            return Ok(SectorEdc::Unknown);
        }
        if seg.src.as_ref().is_some_and(|src| !src.cooked) {
            return Ok(raw_edc(raw));
        }
        finish_edc(seg.kind, raw);
        Ok(SectorEdc::Verified)
    }

    /// An audio sector as 588 interleaved left/right sample pairs.
    pub fn read_audio(&self, lba: u32) -> Result<[[i16; 2]; 588], Error> {
        let seg = self.locate(lba)?;
        if seg.kind != TrackKind::Audio {
            return Err(Error::NotAudio(lba));
        }
        let raw = self.read_raw(lba)?;
        let mut out = [[0i16; 2]; 588];
        for (frame, bytes) in out.iter_mut().zip(raw.as_chunks::<4>().0) {
            frame[0] = i16::from_le_bytes([bytes[0], bytes[1]]);
            frame[1] = i16::from_le_bytes([bytes[2], bytes[3]]);
        }
        Ok(out)
    }

    /// `len` bytes of the user-data stream that starts at sector `lba`.
    pub fn read_data(&self, lba: u32, offset: u64, len: usize) -> Result<Vec<u8>, Error> {
        let mut out = Vec::with_capacity(len);
        let mut sector = lba + (offset / USER_SIZE as u64) as u32;
        let mut skip = (offset % USER_SIZE as u64) as usize;
        while out.len() < len {
            let data = self.read_sector(sector)?;
            let take = (USER_SIZE - skip).min(len - out.len());
            out.extend_from_slice(&data[skip..skip + take]);
            skip = 0;
            sector += 1;
        }
        Ok(out)
    }
}

fn synthesize(kind: TrackKind, lba: u32, user: &[u8; USER_SIZE], out: &mut [u8; RAW_SIZE]) {
    out[..12].copy_from_slice(&crate::SYNC);
    out[12..15].copy_from_slice(&Msf::from_lba(lba).bcd());
    match kind {
        TrackKind::Mode2 => {
            out[15] = 2;
            out[18] = 0x08;
            out[22] = 0x08;
            out[24..24 + USER_SIZE].copy_from_slice(user);
        }
        _ => {
            out[15] = 1;
            out[16..16 + USER_SIZE].copy_from_slice(user);
        }
    }
}

fn finish_edc(kind: TrackKind, out: &mut [u8; RAW_SIZE]) {
    let (begin, end) = if kind == TrackKind::Mode2 {
        (16, 2072)
    } else {
        (0, 2064)
    };
    let edc = sector_crc(&out[begin..end]);
    out[end..end + 4].copy_from_slice(&edc);
}

fn sector_crc(bytes: &[u8]) -> [u8; 4] {
    const TABLE: [u32; 256] = {
        let mut table = [0; 256];
        let mut i = 0;
        while i < 256 {
            let mut crc = i as u32;
            let mut bit = 0;
            while bit < 8 {
                crc = (crc >> 1) ^ if crc & 1 != 0 { 0xd801_8001 } else { 0 };
                bit += 1;
            }
            table[i] = crc;
            i += 1;
        }
        table
    };
    bytes
        .iter()
        .fold(0u32, |crc, &byte| {
            (crc >> 8) ^ TABLE[usize::from(crc as u8 ^ byte)]
        })
        .to_le_bytes()
}

fn raw_edc(raw: &[u8; RAW_SIZE]) -> SectorEdc {
    let (begin, end) = match raw[15] {
        1 => (0, 2064),
        2 if raw[16..20] == raw[20..24] => (16, if raw[18] & 0x20 != 0 { 2348 } else { 2072 }),
        _ => return SectorEdc::Unknown,
    };
    let code = &raw[end..end + 4];
    if code == [0; 4] {
        SectorEdc::Unknown
    } else if code == sector_crc(&raw[begin..end]) {
        SectorEdc::Verified
    } else {
        SectorEdc::Mismatch
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn raw_edc_distinguishes_verified_blank_and_mismatched_codes() {
        let mut mode1 = [0; RAW_SIZE];
        synthesize(TrackKind::Mode1, 0, &[0; USER_SIZE], &mut mode1);
        assert_eq!(raw_edc(&mode1), SectorEdc::Unknown);
        mode1[2064..2068].copy_from_slice(&[0xc5, 0x13, 0x68, 0x2b]);
        assert_eq!(raw_edc(&mode1), SectorEdc::Verified);
        mode1[30] = 0x80;
        assert_eq!(raw_edc(&mode1), SectorEdc::Mismatch);

        let mut form2 = [0; RAW_SIZE];
        form2[15] = 2;
        form2[18] = 0x20;
        form2[22] = 0x20;
        assert_eq!(raw_edc(&form2), SectorEdc::Unknown);
        form2[2348..2352].copy_from_slice(&[0x3f, 0x13, 0xb0, 0xbe]);
        assert_eq!(raw_edc(&form2), SectorEdc::Verified);
        form2[2347] = 0x80;
        assert_eq!(raw_edc(&form2), SectorEdc::Mismatch);
    }

    #[test]
    fn cooked_data_synthesizes_the_mode_specific_edc() {
        for (kind, at, expected) in [
            (TrackKind::Mode1, 2064, [0xc5, 0x13, 0x68, 0x2b]),
            (TrackKind::Mode2, 2072, [0x0b, 0x88, 0x81, 0x94]),
        ] {
            let mut raw = [0; RAW_SIZE];
            synthesize(kind, 0, &[0; USER_SIZE], &mut raw);
            assert_eq!(raw[at..at + 4], [0; 4]);
            finish_edc(kind, &mut raw);
            assert_eq!(raw[at..at + 4], expected);
            assert!(raw[at + 4..].iter().all(|&byte| byte == 0));
        }
    }
}
