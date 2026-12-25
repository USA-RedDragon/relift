//! DOS binary load files (XEX, COM, OBX). The file starts with `$FFFF`;
//! then segments, each a start and an end address (inclusive, little
//! endian) and the bytes between, with `$FFFF` allowed again before any
//! segment. A segment that writes INITAD (`$02E2-$02E3`) makes DOS call that
//! address once the segment is loaded; RUNAD (`$02E0-$02E1`) is where DOS
//! jumps when the whole file is in.

use crate::error::{Error, Result, le16};

/// The binary file marker.
pub const MARKER: [u8; 2] = [0xFF, 0xFF];
/// The run vector.
pub const RUNAD: u16 = 0x02E0;
/// The init vector.
pub const INITAD: u16 = 0x02E2;

/// One segment.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Segment {
    /// Whether `$FFFF` comes before the segment.
    pub marker: bool,
    /// The first address.
    pub start: u16,
    /// The last address, as the header says.
    pub end: u16,
    /// The bytes; shorter than `end - start + 1` only for a truncated last
    /// segment.
    pub data: Vec<u8>,
    /// The file offset of the segment's header.
    pub offset: usize,
    /// The init address DOS calls after this segment, if it wrote INITAD.
    pub init: Option<u16>,
}

impl Segment {
    /// The length the header says.
    #[must_use]
    pub fn declared_len(&self) -> usize {
        usize::from(self.end - self.start) + 1
    }

    /// Whether the segment writes `addr`.
    #[must_use]
    pub fn covers(&self, addr: u16) -> bool {
        let n = self.data.len() as u32;
        u32::from(addr) >= u32::from(self.start) && u32::from(addr) < u32::from(self.start) + n
    }

    fn byte(&self, addr: u16) -> Option<u8> {
        self.covers(addr)
            .then(|| self.data[usize::from(addr - self.start)])
    }
}

/// A truncated last segment.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Truncation {
    /// The segment's index.
    pub segment: usize,
    /// The bytes its header says.
    pub declared: usize,
    /// The bytes the file has.
    pub present: usize,
}

/// A parsed binary load file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Xex {
    /// The segments in file order.
    pub segments: Vec<Segment>,
    /// The run address, if a segment wrote RUNAD.
    pub run: Option<u16>,
    /// The truncated last segment, if any.
    pub truncated: Option<Truncation>,
    /// Bytes at the end too few for a segment header.
    pub trailing: usize,
}

impl Xex {
    /// Read a binary load file.
    ///
    /// # Errors
    ///
    /// The file does not start with `$FFFF`, or a segment ends before it
    /// starts.
    pub fn parse(b: &[u8]) -> Result<Xex> {
        Error::need("XEX", 2, b.len())?;
        if b[..2] != MARKER {
            return Err(Error::Signature("XEX"));
        }
        let mut at = 2;
        let mut marker = true;
        let mut segments: Vec<Segment> = Vec::new();
        let mut vectors: [Option<u8>; 4] = [None; 4];
        let mut truncated = None;
        let mut trailing = 0;
        while at < b.len() {
            if b.len() - at >= 2 && b[at..at + 2] == MARKER {
                marker = true;
                at += 2;
                continue;
            }
            if b.len() - at < 4 {
                trailing = b.len() - at;
                break;
            }
            let offset = at;
            let start = le16(b, at);
            let end = le16(b, at + 2);
            if end < start {
                return Err(Error::malformed(
                    "XEX",
                    format!("segment at offset {offset} ends at ${end:04X} before ${start:04X}"),
                ));
            }
            at += 4;
            let declared = usize::from(end - start) + 1;
            let present = declared.min(b.len() - at);
            let mut seg = Segment {
                marker,
                start,
                end,
                data: b[at..at + present].to_vec(),
                offset,
                init: None,
            };
            at += present;
            marker = false;
            let wrote_init = seg.covers(INITAD) || seg.covers(INITAD + 1);
            for (i, v) in vectors.iter_mut().enumerate() {
                if let Some(x) = seg.byte(RUNAD + i as u16) {
                    *v = Some(x);
                }
            }
            if wrote_init {
                seg.init = Some(u16::from_le_bytes([
                    vectors[2].unwrap_or(0),
                    vectors[3].unwrap_or(0),
                ]));
            }
            if present < declared {
                truncated = Some(Truncation {
                    segment: segments.len(),
                    declared,
                    present,
                });
            }
            segments.push(seg);
        }
        if segments.is_empty() {
            return Err(Error::malformed("XEX", "no segments"));
        }
        let run = (vectors[0].is_some() || vectors[1].is_some())
            .then(|| u16::from_le_bytes([vectors[0].unwrap_or(0), vectors[1].unwrap_or(0)]));
        Ok(Xex {
            segments,
            run,
            truncated,
            trailing,
        })
    }

    /// The init calls in load order: (segment index, address).
    #[must_use]
    pub fn inits(&self) -> Vec<(usize, u16)> {
        self.segments
            .iter()
            .enumerate()
            .filter_map(|(i, s)| s.init.map(|a| (i, a)))
            .collect()
    }

    /// Where execution starts after the load: RUNAD, or the first byte of
    /// the first segment as DOS 2 does when RUNAD is not written.
    #[must_use]
    pub fn entry(&self) -> u16 {
        self.run.unwrap_or(self.segments[0].start)
    }

    /// The file bytes.
    #[must_use]
    pub fn encode(&self) -> Vec<u8> {
        let mut out = Vec::new();
        for s in &self.segments {
            if s.marker {
                out.extend_from_slice(&MARKER);
            }
            out.extend_from_slice(&s.start.to_le_bytes());
            out.extend_from_slice(&s.end.to_le_bytes());
            out.extend_from_slice(&s.data);
        }
        out
    }
}
