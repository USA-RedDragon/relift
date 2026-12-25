//! Microdrive cartridges in the QLay image layout: 255 records of 686
//! bytes, one per sector in tape order. Each record holds the sector
//! header (flag 0xff, sector number, medium name, random word), the block
//! header (file and block number) and 512 data bytes, each part with its
//! own checksum (0x0f0f plus the byte sum, low byte first). The map sector
//! (file 0xf8, block 0) gives every sector's file and block; file 0 is the
//! directory, whose entry `n` (at byte `64 * n`) describes file `n`.

use crate::error::{Error, Result};
use crate::header::{FileHeader, HEADER_LEN};

/// The bytes of one sector record.
pub const RECORD_LEN: usize = 686;
/// The sector records of an image.
pub const RECORDS: usize = 255;
/// The length of an image.
pub const IMAGE_LEN: usize = RECORD_LEN * RECORDS;
/// The data bytes of a sector.
pub const SECTOR_LEN: usize = 512;

/// The file number of the map in the map and in block headers.
pub const FILE_MAP: u8 = 0xf8;
/// The file number of a free sector.
pub const FILE_FREE: u8 = 0xfd;
/// The file number of a bad sector.
pub const FILE_BAD: u8 = 0xfe;
/// The file number of a sector the cartridge does not have.
pub const FILE_NONE: u8 = 0xff;

/// The offset of the sector header in a record.
pub const OFF_HEADER: usize = 12;
/// The offset of the block header in a record.
pub const OFF_BLOCK: usize = 40;
/// The offset of the data in a record.
pub const OFF_DATA: usize = 52;

/// The checksum the microdrive driver writes after a run of bytes.
#[must_use]
pub fn checksum(bytes: &[u8]) -> u16 {
    bytes
        .iter()
        .fold(0x0f0fu16, |s, &b| s.wrapping_add(u16::from(b)))
}

fn sum_ok(bytes: &[u8], at: usize) -> bool {
    u16::from_le_bytes([bytes[at], bytes[at + 1]]) == checksum(&bytes[..at])
}

/// One sector as read from a record.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Sector {
    /// The record index in the image (tape order).
    pub record: usize,
    /// The sector number from its header.
    pub number: u8,
    /// The file and block of its block header, when that and the data
    /// checksums hold.
    pub block: Option<(u8, u8)>,
    /// The data bytes, when the data checksum holds.
    pub data: Option<Vec<u8>>,
}

/// A directory entry with its file number.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The file number (the entry's index in the directory).
    pub file: u16,
    /// The header the directory stores for it.
    pub header: FileHeader,
}

/// A microdrive cartridge image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Mdv {
    /// The medium name, ten bytes, space padded.
    pub name: [u8; 10],
    /// The medium's random word.
    pub random: u16,
    /// The sectors whose header reads, by record.
    pub sectors: Vec<Sector>,
    /// Records with no preamble (unformatted).
    pub unformatted: usize,
    /// Records whose sector header checksum fails.
    pub bad_headers: usize,
    /// The 256 map entries (file, block) by sector number.
    pub map: Vec<(u8, u8)>,
}

impl Mdv {
    /// Read an image.
    ///
    /// coverage: ql/formats mdv.image mdv.preamble mdv.header mdv.block mdv.checksum mdv.map
    ///
    /// # Errors
    ///
    /// Wrong length, no readable sector, no map, or a map entry naming a
    /// sector that is not there.
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        if bytes.len() != IMAGE_LEN {
            return Err(Error::BadSize {
                what: "microdrive image (174930 bytes)",
                len: bytes.len(),
            });
        }
        let mut sectors = Vec::new();
        let mut unformatted = 0;
        let mut bad_headers = 0;
        let mut name = None;
        for (record, r) in bytes.as_chunks::<RECORD_LEN>().0.iter().enumerate() {
            if r[10] != 0xff || r[11] != 0xff {
                unformatted += 1;
                continue;
            }
            let h = &r[OFF_HEADER..OFF_HEADER + 16];
            if h[0] != 0xff || !sum_ok(h, 14) {
                bad_headers += 1;
                continue;
            }
            if name.is_none() {
                let mut n = [0u8; 10];
                n.copy_from_slice(&h[2..12]);
                name = Some((n, u16::from_be_bytes([h[12], h[13]])));
            }
            let bh = &r[OFF_BLOCK..OFF_BLOCK + 4];
            let block_ok = r[38] == 0xff && r[39] == 0xff && sum_ok(bh, 2);
            let d = &r[OFF_DATA..OFF_DATA + SECTOR_LEN + 2];
            let data_ok = r[50] == 0xff && r[51] == 0xff && sum_ok(d, SECTOR_LEN);
            sectors.push(Sector {
                record,
                number: h[1],
                block: (block_ok && data_ok).then_some((bh[0], bh[1])),
                data: (block_ok && data_ok).then(|| d[..SECTOR_LEN].to_vec()),
            });
        }
        let (name, random) = name.ok_or(Error::Unformatted)?;
        let map_sector = sectors
            .iter()
            .find(|s| s.block == Some((FILE_MAP, 0)))
            .ok_or(Error::NoMap)?;
        let raw = map_sector.data.as_ref().ok_or(Error::NoMap)?;
        let map: Vec<(u8, u8)> = raw
            .as_chunks::<2>()
            .0
            .iter()
            .map(|p| (p[0], p[1]))
            .collect();
        let mdv = Mdv {
            name,
            random,
            sectors,
            unformatted,
            bad_headers,
            map,
        };
        mdv.check_map()?;
        Ok(mdv)
    }

    fn check_map(&self) -> Result<()> {
        for (n, &(f, b)) in self.map.iter().enumerate().take(255) {
            if f >= FILE_FREE {
                continue;
            }
            let s = self.sector(n as u8).ok_or_else(|| {
                Error::BadMap(format!(
                    "sector {n} holds file {f} block {b} but does not read"
                ))
            })?;
            if s.block != Some((f, b)) {
                return Err(Error::BadMap(format!(
                    "sector {n}: the map says file {f} block {b}, its block header {:?}",
                    s.block
                )));
            }
        }
        Ok(())
    }

    /// The medium name with trailing spaces removed.
    #[must_use]
    pub fn name_text(&self) -> String {
        String::from_utf8_lossy(&self.name).trim_end().to_string()
    }

    /// The sector with this number.
    #[must_use]
    pub fn sector(&self, number: u8) -> Option<&Sector> {
        self.sectors.iter().find(|s| s.number == number)
    }

    /// Sectors the map marks free.
    #[must_use]
    pub fn free_sectors(&self) -> usize {
        self.map
            .iter()
            .take(255)
            .filter(|&&(f, _)| f == FILE_FREE)
            .count()
    }

    /// Sectors the map gives to files, the map included.
    #[must_use]
    pub fn used_sectors(&self) -> usize {
        self.map
            .iter()
            .take(255)
            .filter(|&&(f, _)| f < FILE_FREE)
            .count()
    }

    /// The bytes of file `file`, its 64-byte header included, cut to the
    /// length in that header.
    ///
    /// coverage: ql/formats mdv.file
    ///
    /// # Errors
    ///
    /// A block missing between the first and the last, or a length past
    /// the blocks.
    pub fn file_bytes(&self, file: u8) -> Result<Vec<u8>> {
        let mut blocks: Vec<(u8, u8)> = self
            .map
            .iter()
            .enumerate()
            .take(255)
            .filter(|&(_, &(f, _))| f == file)
            .map(|(n, &(_, b))| (b, n as u8))
            .collect();
        if blocks.is_empty() {
            return Err(Error::BadFile {
                file: u16::from(file),
                why: "no sector in the map".into(),
            });
        }
        blocks.sort_unstable();
        let mut out = Vec::with_capacity(blocks.len() * SECTOR_LEN);
        for (i, &(b, n)) in blocks.iter().enumerate() {
            if usize::from(b) != i {
                return Err(Error::BadFile {
                    file: u16::from(file),
                    why: format!("block {i} missing"),
                });
            }
            let s = self
                .sector(n)
                .and_then(|s| s.data.as_ref())
                .ok_or_else(|| Error::BadFile {
                    file: u16::from(file),
                    why: format!("sector {n} does not read"),
                })?;
            out.extend_from_slice(s);
        }
        let len = FileHeader::parse(&out)?.length as usize;
        if len > out.len() {
            return Err(Error::BadFile {
                file: u16::from(file),
                why: format!("length {len} past its {} bytes of blocks", out.len()),
            });
        }
        out.truncate(len);
        Ok(out)
    }

    /// The directory entries in use.
    ///
    /// coverage: ql/formats mdv.directory
    ///
    /// # Errors
    ///
    /// The directory file does not read.
    pub fn entries(&self) -> Result<Vec<Entry>> {
        let dir = self.file_bytes(0)?;
        directory(&dir)
    }

    /// The data of the file named `name` (ASCII case ignored), without
    /// its header, and its entry.
    ///
    /// # Errors
    ///
    /// No such file, or it does not read.
    pub fn read(&self, name: &str) -> Result<(Entry, Vec<u8>)> {
        let e = find(&self.entries()?, name)?;
        let file = u8::try_from(e.file).map_err(|_| Error::NotFound(name.into()))?;
        let b = self.file_bytes(file)?;
        Ok((e, b[HEADER_LEN.min(b.len())..].to_vec()))
    }
}

pub(crate) fn directory(dir: &[u8]) -> Result<Vec<Entry>> {
    let mut out = Vec::new();
    for (i, e) in dir.as_chunks::<HEADER_LEN>().0.iter().enumerate().skip(1) {
        let header = FileHeader::parse(e)?;
        if header.length == 0 && header.name.is_empty() {
            continue;
        }
        out.push(Entry {
            file: i as u16,
            header,
        });
    }
    Ok(out)
}

pub(crate) fn find(entries: &[Entry], name: &str) -> Result<Entry> {
    entries
        .iter()
        .find(|e| e.header.name.eq_ignore_ascii_case(name.as_bytes()))
        .cloned()
        .ok_or_else(|| Error::NotFound(name.into()))
}
