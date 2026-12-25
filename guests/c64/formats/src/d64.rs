//! D64 disk images: the 256-byte sectors of a 1541 disk, track by track
//! (35, 40 or 42 tracks), optionally followed by one error byte per sector.
//! The reader gives sectors, the BAM (track 18 sector 0), the directory
//! chain from 18/1 and the file chains; the writer formats a blank disk and
//! saves files the way the drive does (interleave 10, directory interleave
//! 3), which the tests and the drive's write-back use.

use crate::error::{Error, Result};
use crate::petscii;
use crate::prg::Prg;

/// Bytes per sector.
pub const SECTOR: usize = 256;

/// The directory track.
pub const DIR_TRACK: u8 = 18;

/// The sectors of `track` (1-based) on a 1541 disk, or 0 off the disk.
#[must_use]
pub fn sectors_per_track(track: u8) -> u8 {
    match track {
        1..=17 => 21,
        18..=24 => 19,
        25..=30 => 18,
        31..=42 => 17,
        _ => 0,
    }
}

/// The 1541 speed zone of a track: 3 on the outer tracks, 0 on the inner.
#[must_use]
pub fn speed_zone(track: u8) -> u8 {
    match track {
        1..=17 => 3,
        18..=24 => 2,
        25..=30 => 1,
        _ => 0,
    }
}

/// The disk layout: track count and whether error bytes follow.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Geometry {
    /// 35, 40 or 42.
    pub tracks: u8,
    /// One error byte per sector follows the sectors.
    pub errors: bool,
}

impl Geometry {
    /// The stock 35-track disk without error bytes.
    pub const STANDARD: Geometry = Geometry {
        tracks: 35,
        errors: false,
    };

    /// The total sector count.
    #[must_use]
    pub fn sectors(self) -> usize {
        (1..=self.tracks)
            .map(|t| usize::from(sectors_per_track(t)))
            .sum()
    }

    /// The image size in bytes.
    #[must_use]
    pub fn len(self) -> usize {
        let n = self.sectors();
        n * SECTOR + if self.errors { n } else { 0 }
    }

    /// Whether the geometry has no sectors (never, for a real layout).
    #[must_use]
    pub fn is_empty(self) -> bool {
        self.sectors() == 0
    }

    /// The geometry an image of `len` bytes has.
    #[must_use]
    pub fn from_len(len: usize) -> Option<Geometry> {
        [35u8, 40, 42].into_iter().find_map(|tracks| {
            [false, true].into_iter().find_map(|errors| {
                let g = Geometry { tracks, errors };
                (g.len() == len).then_some(g)
            })
        })
    }

    /// The index of `track`/`sector` among all sectors, when on the disk.
    #[must_use]
    pub fn index(self, track: u8, sector: u8) -> Option<usize> {
        if track == 0 || track > self.tracks || sector >= sectors_per_track(track) {
            return None;
        }
        let before: usize = (1..track).map(|t| usize::from(sectors_per_track(t))).sum();
        Some(before + usize::from(sector))
    }
}

/// The type of a directory entry, from the low bits of its type byte.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum FileType {
    /// Deleted.
    Del,
    /// Sequential.
    Seq,
    /// Program.
    Prg,
    /// User.
    Usr,
    /// Relative (records).
    Rel,
    /// An undefined value 5 to 7.
    Other(u8),
}

impl FileType {
    /// The type of a type byte.
    #[must_use]
    pub fn from_byte(b: u8) -> FileType {
        match b & 0x07 {
            0 => FileType::Del,
            1 => FileType::Seq,
            2 => FileType::Prg,
            3 => FileType::Usr,
            4 => FileType::Rel,
            n => FileType::Other(n),
        }
    }

    /// The type's three-letter name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            FileType::Del => "DEL",
            FileType::Seq => "SEQ",
            FileType::Prg => "PRG",
            FileType::Usr => "USR",
            FileType::Rel => "REL",
            FileType::Other(_) => "???",
        }
    }

    /// The type's value in the type byte.
    #[must_use]
    pub fn code(self) -> u8 {
        match self {
            FileType::Del => 0,
            FileType::Seq => 1,
            FileType::Prg => 2,
            FileType::Usr => 3,
            FileType::Rel => 4,
            FileType::Other(n) => n,
        }
    }
}

/// One directory entry.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DirEntry {
    /// The raw type byte.
    pub type_byte: u8,
    /// The file type.
    pub file_type: FileType,
    /// The file was closed (not a splat file).
    pub closed: bool,
    /// The file is locked.
    pub locked: bool,
    /// The first track and sector of the file.
    pub start: (u8, u8),
    /// The name, without `$A0` padding.
    pub name: Vec<u8>,
    /// The first side sector of a REL file.
    pub side: (u8, u8),
    /// The REL record length.
    pub record_len: u8,
    /// The size in blocks the entry states.
    pub blocks: u16,
    /// Where the entry is: directory track, sector, slot.
    pub at: (u8, u8, u8),
}

/// A D64 image.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct D64 {
    /// The layout.
    pub geometry: Geometry,
    bytes: Vec<u8>,
}

impl D64 {
    /// Read a D64; the size decides the geometry.
    ///
    /// # Errors
    ///
    /// No geometry has the image's size.
    pub fn parse(bytes: &[u8]) -> Result<D64> {
        let geometry = Geometry::from_len(bytes.len()).ok_or(Error::UnknownSize {
            format: "D64",
            len: bytes.len(),
        })?;
        Ok(D64 {
            geometry,
            bytes: bytes.to_vec(),
        })
    }

    /// A blank formatted disk named `name` with id `id`.
    #[must_use]
    pub fn format(geometry: Geometry, name: &[u8], id: [u8; 2]) -> D64 {
        let mut d = D64 {
            geometry,
            bytes: vec![0; geometry.len()],
        };
        if geometry.errors {
            let at = geometry.sectors() * SECTOR;
            d.bytes[at..].fill(1);
        }
        let mut bam = [0u8; SECTOR];
        bam[0] = DIR_TRACK;
        bam[1] = 1;
        bam[2] = b'A';
        for t in 1..=35u8 {
            let n = sectors_per_track(t);
            let free: u32 = (1u32 << n) - 1;
            let e = 4 * usize::from(t);
            bam[e] = n;
            bam[e + 1..e + 4].copy_from_slice(&free.to_le_bytes()[..3]);
        }
        bam[0x90..0xA0].copy_from_slice(&petscii::pad(name, 16, 0xA0));
        bam[0xA0] = 0xA0;
        bam[0xA1] = 0xA0;
        bam[0xA2] = id[0];
        bam[0xA3] = id[1];
        bam[0xA4] = 0xA0;
        bam[0xA5] = b'2';
        bam[0xA6] = b'A';
        bam[0xA7..0xAB].fill(0xA0);
        d.put(DIR_TRACK, 0, &bam);
        let mut dir = [0u8; SECTOR];
        dir[1] = 0xFF;
        d.put(DIR_TRACK, 1, &dir);
        d.allocate(DIR_TRACK, 0);
        d.allocate(DIR_TRACK, 1);
        d
    }

    /// The image bytes.
    #[must_use]
    pub fn bytes(&self) -> &[u8] {
        &self.bytes
    }

    /// One sector.
    ///
    /// # Errors
    ///
    /// The sector is not on the disk.
    pub fn sector(&self, track: u8, sector: u8) -> Result<&[u8]> {
        let i = self
            .geometry
            .index(track, sector)
            .ok_or(Error::BadSector { track, sector })?;
        Ok(&self.bytes[i * SECTOR..(i + 1) * SECTOR])
    }

    /// Write one sector.
    ///
    /// # Panics
    ///
    /// The sector is not on the disk.
    pub fn put(&mut self, track: u8, sector: u8, data: &[u8; SECTOR]) {
        let i = self
            .geometry
            .index(track, sector)
            .expect("the sector is on the disk");
        self.bytes[i * SECTOR..(i + 1) * SECTOR].copy_from_slice(data);
    }

    /// The error byte of a sector (1 means no error), when the image has them.
    #[must_use]
    pub fn error_code(&self, track: u8, sector: u8) -> Option<u8> {
        if !self.geometry.errors {
            return None;
        }
        let i = self.geometry.index(track, sector)?;
        Some(self.bytes[self.geometry.sectors() * SECTOR + i])
    }

    /// The disk name, without padding.
    #[must_use]
    pub fn name(&self) -> Vec<u8> {
        let bam = self.bam();
        petscii::trim(&bam[0x90..0xA0], false)
    }

    /// The two-byte disk id.
    #[must_use]
    pub fn id(&self) -> [u8; 2] {
        let bam = self.bam();
        [bam[0xA2], bam[0xA3]]
    }

    fn bam(&self) -> &[u8] {
        let i = self.geometry.index(DIR_TRACK, 0).unwrap_or(0);
        &self.bytes[i * SECTOR..(i + 1) * SECTOR]
    }

    /// Whether the BAM marks a sector free (tracks 1 to 35).
    #[must_use]
    pub fn is_free(&self, track: u8, sector: u8) -> bool {
        if !(1..=35).contains(&track) || sector >= sectors_per_track(track) {
            return false;
        }
        let e = 4 * usize::from(track);
        let bam = self.bam();
        bam[e + 1 + usize::from(sector / 8)] & (1 << (sector % 8)) != 0
    }

    /// The free blocks the BAM counts, the directory track left out.
    #[must_use]
    pub fn blocks_free(&self) -> u16 {
        let bam = self.bam();
        (1..=35u8)
            .filter(|&t| t != DIR_TRACK)
            .map(|t| u16::from(bam[4 * usize::from(t)]))
            .sum()
    }

    fn allocate(&mut self, track: u8, sector: u8) {
        let i = self.geometry.index(DIR_TRACK, 0).unwrap_or(0) * SECTOR;
        let e = i + 4 * usize::from(track);
        let bit = 1 << (sector % 8);
        let b = &mut self.bytes[e + 1 + usize::from(sector / 8)];
        if *b & bit != 0 {
            *b &= !bit;
            self.bytes[e] -= 1;
        }
    }

    /// Follow a sector chain from `start`; the sectors in order.
    ///
    /// # Errors
    ///
    /// A link leaves the disk or the chain loops.
    pub fn chain(&self, start: (u8, u8)) -> Result<Vec<(u8, u8)>> {
        let mut seen = vec![false; self.geometry.sectors()];
        let mut out = Vec::new();
        let (mut t, mut s) = start;
        loop {
            let i = self.geometry.index(t, s).ok_or(Error::BadSector {
                track: t,
                sector: s,
            })?;
            if seen[i] {
                return Err(Error::ChainLoop {
                    track: t,
                    sector: s,
                });
            }
            seen[i] = true;
            out.push((t, s));
            let d = self.sector(t, s)?;
            if d[0] == 0 {
                return Ok(out);
            }
            (t, s) = (d[0], d[1]);
        }
    }

    /// The bytes of the file whose chain starts at `start`.
    ///
    /// # Errors
    ///
    /// The chain is broken.
    pub fn read_chain(&self, start: (u8, u8)) -> Result<Vec<u8>> {
        let mut out = Vec::new();
        for (t, s) in self.chain(start)? {
            let d = self.sector(t, s)?;
            if d[0] == 0 {
                let last = usize::from(d[1]).max(1);
                out.extend_from_slice(&d[2..=last]);
            } else {
                out.extend_from_slice(&d[2..]);
            }
        }
        Ok(out)
    }

    /// The directory, deleted slots left out, in chain order from 18/1.
    ///
    /// # Errors
    ///
    /// The directory chain is broken.
    pub fn directory(&self) -> Result<Vec<DirEntry>> {
        let mut out = Vec::new();
        for (t, s) in self.chain((DIR_TRACK, 1))? {
            let d = self.sector(t, s)?;
            for slot in 0..8u8 {
                let e = &d[usize::from(slot) * 32..usize::from(slot) * 32 + 32];
                if e[2] == 0 {
                    continue;
                }
                out.push(DirEntry {
                    type_byte: e[2],
                    file_type: FileType::from_byte(e[2]),
                    closed: e[2] & 0x80 != 0,
                    locked: e[2] & 0x40 != 0,
                    start: (e[3], e[4]),
                    name: petscii::trim(&e[5..21], false),
                    side: (e[0x15], e[0x16]),
                    record_len: e[0x17],
                    blocks: u16::from_le_bytes([e[0x1E], e[0x1F]]),
                    at: (t, s, slot),
                });
            }
        }
        Ok(out)
    }

    /// The bytes of a directory entry's file.
    ///
    /// # Errors
    ///
    /// The file's chain is broken.
    pub fn read(&self, entry: &DirEntry) -> Result<Vec<u8>> {
        self.read_chain(entry.start)
    }

    /// The first PRG of the directory, as `LOAD"*",8,1` picks it.
    ///
    /// # Errors
    ///
    /// The disk has no PRG or its chain is broken.
    pub fn first_prg(&self) -> Result<(DirEntry, Prg)> {
        let e = self
            .directory()?
            .into_iter()
            .find(|e| e.file_type == FileType::Prg && e.closed)
            .ok_or_else(|| Error::NotFound("a PRG file".to_string()))?;
        let prg = Prg::parse(&self.read(&e)?)?;
        Ok((e, prg))
    }

    /// Save `data` as a closed file of `file_type` named `name`, the way the
    /// drive allocates: from the track next to the directory outwards, with
    /// interleave 10 within a track.
    ///
    /// # Errors
    ///
    /// The disk or the directory is full.
    pub fn save(&mut self, name: &[u8], file_type: FileType, data: &[u8]) -> Result<()> {
        let blocks = data.len().div_ceil(254).max(1);
        let mut sectors = Vec::with_capacity(blocks);
        let mut track = DIR_TRACK - 1;
        let mut sector = 0u8;
        let order: Vec<u8> = (1..DIR_TRACK)
            .rev()
            .zip(DIR_TRACK + 1..=35)
            .flat_map(|(a, b)| [a, b])
            .collect();
        let mut ti = 0;
        while sectors.len() < blocks {
            if let Some(s) = self.next_free(track, sector) {
                self.allocate(track, s);
                sectors.push((track, s));
                sector = (s + 10) % sectors_per_track(track);
                continue;
            }
            ti += 1;
            let Some(&t) = order.get(ti) else {
                return Err(Error::malformed("D64", "the disk is full"));
            };
            track = t;
            sector = 0;
        }
        for (i, &(t, s)) in sectors.iter().enumerate() {
            let mut buf = [0u8; SECTOR];
            let chunk = &data[(i * 254).min(data.len())..((i + 1) * 254).min(data.len())];
            buf[2..2 + chunk.len()].copy_from_slice(chunk);
            if let Some(&(nt, ns)) = sectors.get(i + 1) {
                buf[0] = nt;
                buf[1] = ns;
            } else {
                buf[1] = (chunk.len() + 1) as u8;
            }
            self.put(t, s, &buf);
        }
        let mut entry = [0u8; 32];
        entry[2] = 0x80 | file_type.code();
        entry[3] = sectors[0].0;
        entry[4] = sectors[0].1;
        entry[5..21].copy_from_slice(&petscii::pad(name, 16, 0xA0));
        entry[0x1E..0x20].copy_from_slice(&(blocks as u16).to_le_bytes());
        self.add_entry(&entry)
    }

    fn next_free(&self, track: u8, from: u8) -> Option<u8> {
        let n = sectors_per_track(track);
        (0..n)
            .map(|k| (from + k) % n)
            .find(|&s| self.is_free(track, s))
    }

    fn add_entry(&mut self, entry: &[u8; 32]) -> Result<()> {
        let chain = self.chain((DIR_TRACK, 1))?;
        for &(t, s) in &chain {
            let mut d: [u8; SECTOR] = self.sector(t, s)?.try_into().unwrap_or([0; SECTOR]);
            for slot in 0..8 {
                if d[slot * 32 + 2] == 0 {
                    d[slot * 32 + 2..slot * 32 + 32].copy_from_slice(&entry[2..]);
                    self.put(t, s, &d);
                    return Ok(());
                }
            }
        }
        let &(lt, ls) = chain.last().unwrap_or(&(DIR_TRACK, 1));
        let n = sectors_per_track(DIR_TRACK);
        let next = (0..n)
            .map(|k| (ls + 3 + k) % n)
            .find(|&s| self.is_free(DIR_TRACK, s))
            .ok_or_else(|| Error::malformed("D64", "the directory is full"))?;
        self.allocate(DIR_TRACK, next);
        let mut last: [u8; SECTOR] = self.sector(lt, ls)?.try_into().unwrap_or([0; SECTOR]);
        last[0] = DIR_TRACK;
        last[1] = next;
        self.put(lt, ls, &last);
        let mut d = [0u8; SECTOR];
        d[1] = 0xFF;
        d[2..32].copy_from_slice(&entry[2..]);
        self.put(DIR_TRACK, next, &d);
        Ok(())
    }
}
