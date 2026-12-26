//! Floppy images: raw XDF/HDM/2HD, DIM and D88 behind one sector view.
//!
//! Sources: the public DIM and D88 layouts as implemented in MAME's
//! `lib/formats/dim_dsk.cpp` and `d88_dsk.cpp` (BSD-3-Clause; facts only) and
//! the 2HD geometry of the machine (77 cylinders, 2 heads, 8 sectors of 1024
//! bytes).

use crate::error::{Error, Result};

/// Bytes of the 2HD raw image: 77 x 2 x 8 x 1024.
pub const XDF_LEN: usize = 77 * 2 * 8 * 1024;

const DIM_HEADER: usize = 0x100;
const DIM_SIGNATURE_AT: usize = 0xAB;
const DIM_SIGNATURE: &[u8] = b"DIFC HEADER";
const DIM_TRACKS: usize = 170;
const D88_HEADER: usize = 0x2B0;
const D88_TRACKS: usize = 164;

/// The file container around the sectors.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Container {
    /// Sectors in cylinder, head, sector order with nothing else (XDF, HDM, 2HD).
    Raw,
    /// A 256-byte header with a type byte and a track map, then the tracks.
    Dim,
    /// A 0x2B0-byte header with a track table, each sector with its own header.
    D88,
}

impl Container {
    /// The short name used in reports.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Container::Raw => "raw",
            Container::Dim => "dim",
            Container::D88 => "d88",
        }
    }
}

/// A physical format of the medium.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Media {
    /// 2HD: 8 sectors of 1024 bytes.
    Hd2,
    /// 2HS: 9 sectors of 1024 bytes numbered 10.. (the first sector of track 0 is 1).
    Hs2,
    /// 2HC: 15 sectors of 512 bytes.
    Hc2,
    /// 2HDE: 9 sectors of 1024 bytes.
    Hde2,
    /// 2HQ: 18 sectors of 512 bytes.
    Hq2,
    /// 26 sectors of 256 bytes.
    Sd26,
    /// 2DD: 9 sectors of 512 bytes.
    Dd2,
}

impl Media {
    /// The name used in reports.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Media::Hd2 => "2HD",
            Media::Hs2 => "2HS",
            Media::Hc2 => "2HC",
            Media::Hde2 => "2HDE",
            Media::Hq2 => "2HQ",
            Media::Sd26 => "26x256",
            Media::Dd2 => "2DD",
        }
    }

    /// Sectors per track and sector size in bytes.
    #[must_use]
    pub fn layout(self) -> (usize, usize) {
        match self {
            Media::Hd2 => (8, 1024),
            Media::Hs2 | Media::Hde2 => (9, 1024),
            Media::Hc2 => (15, 512),
            Media::Hq2 => (18, 512),
            Media::Sd26 => (26, 256),
            Media::Dd2 => (9, 512),
        }
    }

    fn classify(spt: usize, size: usize) -> Option<Media> {
        match (spt, size) {
            (8, 1024) => Some(Media::Hd2),
            (9, 1024) => Some(Media::Hde2),
            (15, 512) => Some(Media::Hc2),
            (18, 512) => Some(Media::Hq2),
            (26, 256) => Some(Media::Sd26),
            (9, 512) => Some(Media::Dd2),
            _ => None,
        }
    }
}

/// Cylinders, heads, sectors per track and sector size of an image.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Geometry {
    /// Cylinders in the logical image, including omitted tracks.
    pub cylinders: usize,
    /// Heads: 1 or 2.
    pub heads: usize,
    /// Logical sectors per track.
    pub sectors_per_track: usize,
    /// The size of the first sector in bytes.
    pub sector_size: usize,
}

/// One sector as the controller sees it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Sector<'a> {
    /// The cylinder of the ID field.
    pub cyl: u8,
    /// The head of the ID field.
    pub head: u8,
    /// The sector number of the ID field.
    pub id: u8,
    /// The size code of the ID field: the size is 128 << code.
    pub size_code: u8,
    /// The sector carries a deleted-data mark.
    pub deleted: bool,
    /// The controller status stored with the sector (D88), else 0.
    pub status: u8,
    /// The data bytes.
    pub data: &'a [u8],
}

/// A floppy image read into sectors.
#[derive(Clone, Debug)]
pub struct Floppy<'a> {
    /// The container.
    pub container: Container,
    /// The medium, when its layout is one this crate names.
    pub media: Option<Media>,
    /// The label stored in a D88 header, raw bytes.
    pub label: Vec<u8>,
    /// The write-protect flag of a D88 header.
    pub write_protect: bool,
    /// The type byte of a DIM header.
    pub dim_type: Option<u8>,
    geometry: Geometry,
    sectors: Vec<Sector<'a>>,
}

impl<'a> Floppy<'a> {
    /// Read an image by its content: DIM by its signature, D88 by a
    /// consistent header, a raw image by its size.
    ///
    /// # Errors
    ///
    /// The input is empty, truncated, inconsistent or of an unknown size.
    pub fn parse(bytes: &'a [u8]) -> Result<Floppy<'a>> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        if bytes.len() >= DIM_SIGNATURE_AT + DIM_SIGNATURE.len()
            && &bytes[DIM_SIGNATURE_AT..DIM_SIGNATURE_AT + DIM_SIGNATURE.len()] == DIM_SIGNATURE
        {
            return parse_dim(bytes);
        }
        if looks_like_d88(bytes) {
            return parse_d88(bytes);
        }
        parse_raw(bytes)
    }

    /// The geometry of the image.
    #[must_use]
    pub fn geometry(&self) -> Geometry {
        self.geometry
    }

    /// Every sector in the order the image stores them.
    #[must_use]
    pub fn sectors(&self) -> &[Sector<'a>] {
        &self.sectors
    }

    /// The data of the sector with this ID field, as a controller finds it.
    #[must_use]
    pub fn read(&self, cyl: u8, head: u8, id: u8) -> Option<&'a [u8]> {
        self.sectors
            .iter()
            .find(|s| s.cyl == cyl && s.head == head && s.id == id)
            .map(|s| s.data)
    }

    /// The sectors of one track in storage order.
    pub fn track(&self, cyl: u8, head: u8) -> impl Iterator<Item = &Sector<'a>> {
        self.sectors
            .iter()
            .filter(move |s| s.cyl == cyl && s.head == head)
    }

    /// The data of logical sector `lba`: tracks in cylinder, head order, the
    /// sectors numbered from 1 (or with the 2HS IDs). Missing IDs do not
    /// shift later sectors.
    #[must_use]
    pub fn logical(&self, lba: usize) -> Option<&'a [u8]> {
        let g = self.geometry();
        if g.sectors_per_track == 0 || g.heads == 0 {
            return None;
        }
        let per_cyl = g.sectors_per_track * g.heads;
        let cylinder = lba / per_cyl;
        if cylinder >= g.cylinders {
            return None;
        }
        let cyl = u8::try_from(cylinder).ok()?;
        let head = u8::try_from((lba % per_cyl) / g.sectors_per_track).ok()?;
        let at = lba % g.sectors_per_track;
        self.read(cyl, head, sector_id(self.media, cyl, at)?)
    }

    /// All logical sectors one after the other, the layout a file system
    /// reads. A missing sector is an error.
    ///
    /// # Errors
    ///
    /// A track of the geometry lacks a sector.
    pub fn linear(&self) -> Result<Vec<u8>> {
        let g = self.geometry();
        let total = g.cylinders * g.heads * g.sectors_per_track;
        let mut out = Vec::with_capacity(total * g.sector_size);
        for lba in 0..total {
            let d = self
                .logical(lba)
                .filter(|d| d.len() == g.sector_size)
                .ok_or_else(|| Error::Unreadable(format!("logical sector {lba}")))?;
            out.extend_from_slice(d);
        }
        Ok(out)
    }
}

fn parse_raw(bytes: &[u8]) -> Result<Floppy<'_>> {
    let (media, cylinders) = match bytes.len() {
        XDF_LEN => (Media::Hd2, 77),
        1_419_264 => (Media::Hde2, 77),
        1_182_720 => (Media::Hc2, 77),
        1_228_800 => (Media::Hc2, 80),
        1_474_560 => (Media::Hq2, 80),
        737_280 => (Media::Dd2, 80),
        n => return Err(Error::UnknownSize(n)),
    };
    let (spt, size) = media.layout();
    let mut sectors = Vec::with_capacity(cylinders * 2 * spt);
    let mut at = 0;
    for cyl in 0..cylinders {
        for head in 0..2 {
            for i in 0..spt {
                sectors.push(Sector {
                    cyl: u8::try_from(cyl).unwrap_or(0),
                    head,
                    id: u8::try_from(i + 1).unwrap_or(0),
                    size_code: size_code(size),
                    deleted: false,
                    status: 0,
                    data: &bytes[at..at + size],
                });
                at += size;
            }
        }
    }
    Ok(Floppy {
        container: Container::Raw,
        media: Some(media),
        label: Vec::new(),
        write_protect: false,
        dim_type: None,
        geometry: Geometry {
            cylinders,
            heads: 2,
            sectors_per_track: spt,
            sector_size: size,
        },
        sectors,
    })
}

fn size_code(size: usize) -> u8 {
    match size {
        128 => 0,
        256 => 1,
        512 => 2,
        1024 => 3,
        2048 => 4,
        4096 => 5,
        _ => 0,
    }
}

fn sector_id(media: Option<Media>, cyl: u8, at: usize) -> Option<u8> {
    let first = if media == Some(Media::Hs2) && !(at == 0 && cyl == 0) {
        10
    } else {
        1
    };
    u8::try_from(at + first).ok()
}

fn parse_dim(bytes: &[u8]) -> Result<Floppy<'_>> {
    if bytes.len() < DIM_HEADER {
        return Err(Error::Truncated("DIM header"));
    }
    let kind = bytes[0];
    let media = match kind {
        0 => Media::Hd2,
        1 => Media::Hs2,
        2 => Media::Hc2,
        3 => Media::Hde2,
        9 => Media::Hq2,
        17 => Media::Sd26,
        n => return Err(Error::Unsupported(format!("DIM type {n}"))),
    };
    let (spt, size) = media.layout();
    let mut sectors = Vec::new();
    let mut at = DIM_HEADER;
    for t in 0..DIM_TRACKS {
        if bytes[1 + t] == 0 {
            continue;
        }
        let cyl = u8::try_from(t / 2).unwrap_or(0);
        let head = u8::try_from(t % 2).unwrap_or(0);
        for i in 0..spt {
            let end = at + size;
            let data = bytes
                .get(at..end)
                .ok_or(Error::Truncated("DIM track data"))?;
            sectors.push(Sector {
                cyl,
                head,
                id: sector_id(Some(media), cyl, i).unwrap_or(0),
                size_code: size_code(size),
                deleted: false,
                status: 0,
                data,
            });
            at = end;
        }
    }
    if sectors.is_empty() {
        return Err(Error::Malformed("DIM image with no tracks present".into()));
    }
    Ok(Floppy {
        container: Container::Dim,
        media: Some(media),
        label: Vec::new(),
        write_protect: false,
        dim_type: Some(kind),
        geometry: Geometry {
            cylinders: 77,
            heads: 2,
            sectors_per_track: spt,
            sector_size: size,
        },
        sectors,
    })
}

fn le32(b: &[u8], at: usize) -> usize {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]]) as usize
}

fn le16(b: &[u8], at: usize) -> usize {
    usize::from(u16::from_le_bytes([b[at], b[at + 1]]))
}

fn looks_like_d88(bytes: &[u8]) -> bool {
    if bytes.len() < D88_HEADER + 16 {
        return false;
    }
    let size = le32(bytes, 0x1C);
    if size < D88_HEADER + 16 || size > bytes.len() {
        return false;
    }
    let mut first = None;
    for t in 0..D88_TRACKS {
        let off = le32(bytes, 0x20 + t * 4);
        if off == 0 {
            continue;
        }
        if off < D88_HEADER || off > size - 16 {
            return false;
        }
        first.get_or_insert(off);
    }
    first.is_some()
}

fn parse_d88(bytes: &[u8]) -> Result<Floppy<'_>> {
    let size = le32(bytes, 0x1C);
    let bytes = &bytes[..size];
    let label_end = bytes[..0x11].iter().position(|&b| b == 0).unwrap_or(0x11);
    let mut sectors = Vec::new();
    let mut sectors_per_track = 0;
    for t in 0..D88_TRACKS {
        let off = le32(bytes, 0x20 + t * 4);
        if off == 0 {
            continue;
        }
        let count = le16(bytes, off + 4);
        sectors_per_track = sectors_per_track.max(count);
        let mut at = off;
        for _ in 0..count {
            let hdr = bytes
                .get(at..at + 16)
                .ok_or(Error::Truncated("D88 sector header"))?;
            let len = le16(hdr, 14);
            let data = bytes
                .get(at + 16..at + 16 + len)
                .ok_or(Error::Truncated("D88 sector data"))?;
            sectors.push(Sector {
                cyl: hdr[0],
                head: hdr[1],
                id: hdr[2],
                size_code: hdr[3],
                deleted: hdr[7] == 0x10,
                status: hdr[8],
                data,
            });
            at += 16 + len;
        }
    }
    let first = sectors
        .first()
        .ok_or_else(|| Error::Malformed("D88 image with no sectors".into()))?;
    let sector_size = 128usize << (first.size_code & 7);
    let high_ids = sector_size == 1024 && sectors.iter().any(|s| (10..=18).contains(&s.id));
    let media = if high_ids && sectors_per_track == 9 {
        Some(Media::Hs2)
    } else {
        Media::classify(sectors_per_track, sector_size)
    };
    let (heads, cylinders) = match (bytes[0x1B], media) {
        (0x30, _) => (1, 42),
        (0x40, _) => (1, 82),
        (_, Some(Media::Dd2 | Media::Hq2)) => (2, 80),
        (_, Some(_)) => (2, 77),
        (0x00, None) => (2, 42),
        _ => (2, 82),
    };
    Ok(Floppy {
        container: Container::D88,
        media,
        label: bytes[..label_end].to_vec(),
        write_protect: bytes[0x1A] != 0,
        dim_type: None,
        geometry: Geometry {
            cylinders,
            heads,
            sectors_per_track,
            sector_size,
        },
        sectors,
    })
}
