//! ATX (VAPI) disk images: a 48-byte file header (`AT8X`, versions,
//! creator, density, the offset of the first record) and then records. A
//! track record (type 0) has a 32-byte header (track number, side, sector
//! count, rate, flags, the offset of its chunks) followed by chunks, each
//! a 32-bit size, a type, a sector index and a 16-bit aux field: the sector
//! list (type 1: number, FDC status, angular position and data offset per
//! physical sector), the sector data (type 0), weak data (type `$10`, aux:
//! the first weak byte) and the extended sector header (type `$11`, aux:
//! the sector size code). A chunk of size 0 ends the track. Duplicate sector
//! numbers on one track are kept, in their physical order. All values are
//! little endian.

use crate::error::{Error, Result, le16, le32};

/// The header signature.
pub const MAGIC: &[u8; 4] = b"AT8X";
/// The file header length.
pub const HEADER_LEN: usize = 48;
/// The track header length.
pub const TRACK_HEADER_LEN: usize = 32;
/// One rotation in angular position units (8 µs each).
pub const ROTATION: u16 = 26042;

/// Sector status bit 2: FDC lost data (a long sector).
pub const ST_LOST_DATA: u8 = 0x04;
/// Sector status bit 3: FDC CRC error.
pub const ST_CRC: u8 = 0x08;
/// Sector status bit 4: no data (record not found).
pub const ST_MISSING: u8 = 0x10;
/// Sector status bit 5: deleted data mark.
pub const ST_DELETED: u8 = 0x20;
/// Sector status bit 6: extended data present.
pub const ST_EXTENDED: u8 = 0x40;

/// Chunk type: sector data.
pub const CHUNK_DATA: u8 = 0x00;
/// Chunk type: sector list.
pub const CHUNK_SECTORS: u8 = 0x01;
/// Chunk type: weak sector data.
pub const CHUNK_WEAK: u8 = 0x10;
/// Chunk type: extended sector header.
pub const CHUNK_EXTENDED: u8 = 0x11;

/// The file header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// The format version.
    pub version: u16,
    /// The oldest reader version that can read it.
    pub min_version: u16,
    /// The creator code.
    pub creator: u16,
    /// The creator's version.
    pub creator_version: u16,
    /// The flags.
    pub flags: u32,
    /// The image type.
    pub image_type: u16,
    /// The density: 0 single, 1 enhanced, 2 double.
    pub density: u8,
    /// The image id.
    pub image_id: u32,
    /// The image version.
    pub image_version: u16,
    /// The offset of the first record.
    pub start: u32,
    /// The offset past the last record (0: the file end).
    pub end: u32,
}

impl Header {
    /// The density's name.
    #[must_use]
    pub fn density_name(&self) -> &'static str {
        match self.density {
            0 => "single (SD)",
            1 => "enhanced (ED)",
            2 => "double (DD)",
            _ => "unknown",
        }
    }

    /// The sector data size of the density.
    #[must_use]
    pub fn sector_size(&self) -> usize {
        if self.density == 2 { 256 } else { 128 }
    }

    /// The sectors per track of the density.
    #[must_use]
    pub fn sectors_per_track(&self) -> u32 {
        if self.density == 1 { 26 } else { 18 }
    }

    fn encode(&self) -> [u8; HEADER_LEN] {
        let mut h = [0u8; HEADER_LEN];
        h[..4].copy_from_slice(MAGIC);
        h[4..6].copy_from_slice(&self.version.to_le_bytes());
        h[6..8].copy_from_slice(&self.min_version.to_le_bytes());
        h[8..10].copy_from_slice(&self.creator.to_le_bytes());
        h[10..12].copy_from_slice(&self.creator_version.to_le_bytes());
        h[12..16].copy_from_slice(&self.flags.to_le_bytes());
        h[16..18].copy_from_slice(&self.image_type.to_le_bytes());
        h[18] = self.density;
        h[20..24].copy_from_slice(&self.image_id.to_le_bytes());
        h[24..26].copy_from_slice(&self.image_version.to_le_bytes());
        h[28..32].copy_from_slice(&self.start.to_le_bytes());
        h[32..36].copy_from_slice(&self.end.to_le_bytes());
        h
    }
}

/// One physical sector.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Sector {
    /// The sector number in its address field (1-based).
    pub number: u8,
    /// The FDC status bits.
    pub status: u8,
    /// The angular position of its start, in 8 µs units.
    pub position: u16,
    /// The data, unless the status says it is missing.
    pub data: Option<Vec<u8>>,
    /// The first weak byte, from a weak chunk.
    pub weak_offset: Option<u16>,
    /// The sector size code, from an extended header chunk.
    pub size_code: Option<u16>,
}

impl Sector {
    /// Whether the FDC reports no data for it.
    #[must_use]
    pub fn missing(&self) -> bool {
        self.status & ST_MISSING != 0
    }

    /// Whether the FDC reports a CRC error.
    #[must_use]
    pub fn crc_error(&self) -> bool {
        self.status & ST_CRC != 0
    }

    /// Whether it has a deleted data mark.
    #[must_use]
    pub fn deleted(&self) -> bool {
        self.status & ST_DELETED != 0
    }

    /// Whether the FDC reports lost data (a long sector).
    #[must_use]
    pub fn lost_data(&self) -> bool {
        self.status & ST_LOST_DATA != 0
    }
}

/// One track record.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Track {
    /// The track number (0-39).
    pub number: u8,
    /// The side.
    pub side: u8,
    /// The sector count the header gives.
    pub sector_count: u16,
    /// The recording rate.
    pub rate: u16,
    /// The track flags.
    pub flags: u32,
    /// The sectors in physical order.
    pub sectors: Vec<Sector>,
    /// The types of chunks the reader does not know.
    pub unknown_chunks: Vec<u8>,
}

impl Track {
    /// The physical sectors with number `n`, in physical order.
    #[must_use]
    pub fn find(&self, n: u8) -> Vec<&Sector> {
        self.sectors.iter().filter(|s| s.number == n).collect()
    }

    /// The sector numbers found more than once: (number, copies).
    #[must_use]
    pub fn duplicates(&self) -> Vec<(u8, usize)> {
        let mut out: Vec<(u8, usize)> = Vec::new();
        for s in &self.sectors {
            match out.iter_mut().find(|(n, _)| *n == s.number) {
                Some(e) => e.1 += 1,
                None => out.push((s.number, 1)),
            }
        }
        out.retain(|(_, c)| *c > 1);
        out
    }
}

/// A parsed ATX image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Atx {
    /// The file header.
    pub header: Header,
    /// The track records in file order.
    pub tracks: Vec<Track>,
    /// The types of other records, skipped.
    pub other_records: Vec<u16>,
}

fn track(rec: &[u8], at: usize, size: usize, len: usize) -> Result<Track> {
    Error::need("ATX track", TRACK_HEADER_LEN, rec.len())?;
    let mut t = Track {
        number: rec[8],
        side: rec[9],
        sector_count: le16(rec, 10),
        rate: le16(rec, 12),
        flags: le32(rec, 16),
        sectors: Vec::new(),
        unknown_chunks: Vec::new(),
    };
    let mut c = le32(rec, 20) as usize;
    let mut list: Vec<(u8, u8, u16, u32)> = Vec::new();
    let mut weak: Vec<(u8, u16)> = Vec::new();
    let mut ext: Vec<(u8, u16)> = Vec::new();
    loop {
        if c + 4 > rec.len() {
            return Err(Error::malformed(
                "ATX",
                format!("track {} at offset {at} has no end chunk", t.number),
            ));
        }
        let csize = le32(rec, c) as usize;
        if csize == 0 {
            break;
        }
        if csize < 8 || c + csize > size {
            return Err(Error::malformed(
                "ATX",
                format!(
                    "track {} chunk at {c} has size {csize} in a record of {size}",
                    t.number
                ),
            ));
        }
        let (kind, index, aux) = (rec[c + 4], rec[c + 5], le16(rec, c + 6));
        match kind {
            CHUNK_SECTORS => {
                for e in rec[c + 8..c + csize].as_chunks::<8>().0 {
                    list.push((e[0], e[1], le16(e, 2), le32(e, 4)));
                }
            }
            CHUNK_DATA => {}
            CHUNK_WEAK => weak.push((index, aux)),
            CHUNK_EXTENDED => ext.push((index, aux)),
            k => t.unknown_chunks.push(k),
        }
        c += csize;
    }
    for (number, status, position, start) in list {
        let data = if status & ST_MISSING != 0 {
            None
        } else {
            let s = start as usize;
            if s + len > rec.len() {
                return Err(Error::malformed(
                    "ATX",
                    format!(
                        "track {} sector {number} data at {s} runs past the record",
                        t.number
                    ),
                ));
            }
            Some(rec[s..s + len].to_vec())
        };
        t.sectors.push(Sector {
            number,
            status,
            position,
            data,
            weak_offset: None,
            size_code: None,
        });
    }
    for (i, off) in weak {
        if let Some(s) = t.sectors.get_mut(usize::from(i)) {
            s.weak_offset = Some(off);
        }
    }
    for (i, code) in ext {
        if let Some(s) = t.sectors.get_mut(usize::from(i)) {
            s.size_code = Some(code);
        }
    }
    Ok(t)
}

impl Atx {
    /// Read an ATX image.
    ///
    /// # Errors
    ///
    /// The header is short or wrong, a record or chunk runs past its end,
    /// or a sector's data is outside its track.
    pub fn parse(b: &[u8]) -> Result<Atx> {
        Error::need("ATX", HEADER_LEN, b.len())?;
        if &b[..4] != MAGIC {
            return Err(Error::Signature("ATX"));
        }
        let header = Header {
            version: le16(b, 4),
            min_version: le16(b, 6),
            creator: le16(b, 8),
            creator_version: le16(b, 10),
            flags: le32(b, 12),
            image_type: le16(b, 16),
            density: b[18],
            image_id: le32(b, 20),
            image_version: le16(b, 24),
            start: le32(b, 28),
            end: le32(b, 32),
        };
        let mut at = header.start as usize;
        if at < HEADER_LEN || at > b.len() {
            return Err(Error::malformed(
                "ATX",
                format!("first record at {at} in a file of {}", b.len()),
            ));
        }
        let end = match header.end as usize {
            0 => b.len(),
            e => e.min(b.len()),
        };
        let mut tracks = Vec::new();
        let mut other_records = Vec::new();
        while at + 8 <= end {
            let size = le32(b, at) as usize;
            let kind = le16(b, at + 4);
            if size < 8 {
                break;
            }
            Error::need("ATX", at + size, b.len())?;
            let rec = &b[at..at + size];
            if kind == 0 {
                tracks.push(track(rec, at, size, header.sector_size())?);
            } else {
                other_records.push(kind);
            }
            at += size;
        }
        Ok(Atx {
            header,
            tracks,
            other_records,
        })
    }

    /// Every physical copy of logical sector `n` (1-based), found by its
    /// track (`(n - 1) / sectors_per_track`) and number.
    #[must_use]
    pub fn sector(&self, n: u32) -> Vec<&Sector> {
        if n == 0 {
            return Vec::new();
        }
        let spt = self.header.sectors_per_track();
        let tn = (n - 1) / spt;
        let sn = ((n - 1) % spt + 1) as u8;
        self.tracks
            .iter()
            .filter(|t| u32::from(t.number) == tn)
            .flat_map(|t| t.find(sn))
            .collect()
    }

    /// The duplicated sectors: (track, number, copies).
    #[must_use]
    pub fn duplicates(&self) -> Vec<(u8, u8, usize)> {
        self.tracks
            .iter()
            .flat_map(|t| {
                t.duplicates()
                    .into_iter()
                    .map(move |(n, c)| (t.number, n, c))
            })
            .collect()
    }

    /// The image in canonical layout: the header, then per track its
    /// header, sector list, sector data, weak and extended chunks and the
    /// end chunk.
    #[must_use]
    pub fn encode(&self) -> Vec<u8> {
        let mut body = Vec::new();
        for t in &self.tracks {
            body.extend_from_slice(&encode_track(t, self.header.sector_size()));
        }
        let mut h = self.header.clone();
        h.start = HEADER_LEN as u32;
        h.end = (HEADER_LEN + body.len()) as u32;
        let mut out = h.encode().to_vec();
        out.extend_from_slice(&body);
        out
    }
}

fn chunk(kind: u8, index: u8, aux: u16, data: &[u8]) -> Vec<u8> {
    let mut c = ((8 + data.len()) as u32).to_le_bytes().to_vec();
    c.push(kind);
    c.push(index);
    c.extend_from_slice(&aux.to_le_bytes());
    c.extend_from_slice(data);
    c
}

fn encode_track(t: &Track, len: usize) -> Vec<u8> {
    let list_len = 8 + 8 * t.sectors.len();
    let data_at = TRACK_HEADER_LEN + list_len + 8;
    let mut list = Vec::new();
    let mut data = Vec::new();
    for s in &t.sectors {
        let start = if s.data.is_some() {
            (data_at + data.len()) as u32
        } else {
            0
        };
        list.push(s.number);
        list.push(s.status);
        list.extend_from_slice(&s.position.to_le_bytes());
        list.extend_from_slice(&start.to_le_bytes());
        if let Some(d) = &s.data {
            let mut d = d.clone();
            d.resize(len, 0);
            data.extend_from_slice(&d);
        }
    }
    let mut chunks = chunk(CHUNK_SECTORS, 0, 0, &list);
    chunks.extend_from_slice(&chunk(CHUNK_DATA, 0, 0, &data));
    for (i, s) in t.sectors.iter().enumerate() {
        if let Some(w) = s.weak_offset {
            chunks.extend_from_slice(&chunk(CHUNK_WEAK, i as u8, w, &[]));
        }
        if let Some(x) = s.size_code {
            chunks.extend_from_slice(&chunk(CHUNK_EXTENDED, i as u8, x, &[]));
        }
    }
    chunks.extend_from_slice(&[0; 8]);
    let size = TRACK_HEADER_LEN + chunks.len();
    let mut h = [0u8; TRACK_HEADER_LEN];
    h[..4].copy_from_slice(&(size as u32).to_le_bytes());
    h[8] = t.number;
    h[9] = t.side;
    h[10..12].copy_from_slice(&t.sector_count.to_le_bytes());
    h[12..14].copy_from_slice(&t.rate.to_le_bytes());
    h[16..20].copy_from_slice(&t.flags.to_le_bytes());
    h[20..24].copy_from_slice(&(TRACK_HEADER_LEN as u32).to_le_bytes());
    let mut out = h.to_vec();
    out.extend_from_slice(&chunks);
    out
}
