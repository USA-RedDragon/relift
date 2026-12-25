//! Sector images and the Disk II nibblizer.

use crate::error::{Error, Result};
use crate::gcr;
use crate::track::{BitWriter, DataError, Disk, Track};

/// Bytes of a 16-sector 5.25 inch disk image.
pub const LEN_16: usize = 35 * 16 * 256;
/// Bytes of a 13-sector 5.25 inch disk image.
pub const LEN_13: usize = 35 * 13 * 256;
/// Tracks of a standard disk.
pub const TRACKS: usize = 35;

const DOS_LOGICAL_TO_PHYS: [u8; 16] = [0, 13, 11, 9, 7, 5, 3, 1, 14, 12, 10, 8, 6, 4, 2, 15];
const PRODOS_LOGICAL_TO_PHYS: [u8; 16] = [0, 2, 4, 6, 8, 10, 12, 14, 1, 3, 5, 7, 9, 11, 13, 15];

/// How the sectors of an image file are ordered inside a track.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Order {
    /// DOS 3.3 logical order (`.dsk`, `.do`).
    Dos,
    /// ProDOS logical order (`.po`).
    Prodos,
    /// Physical order (`.d13`).
    Physical,
}

impl Order {
    /// The name used on command lines and in output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Order::Dos => "dos",
            Order::Prodos => "prodos",
            Order::Physical => "physical",
        }
    }

    /// The order named `s` (`dos` or `prodos`).
    ///
    /// # Errors
    ///
    /// The name is not known.
    pub fn parse(s: &str) -> Result<Order> {
        match s {
            "dos" | "do" => Ok(Order::Dos),
            "prodos" | "po" => Ok(Order::Prodos),
            _ => Err(Error::UnknownOrder(s.to_string())),
        }
    }

    fn table(self) -> [u8; 16] {
        match self {
            Order::Dos => DOS_LOGICAL_TO_PHYS,
            Order::Prodos => PRODOS_LOGICAL_TO_PHYS,
            Order::Physical => core::array::from_fn(|i| i as u8),
        }
    }
}

/// The sectors of a disk, in file order.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SectorImage {
    /// Sectors per track, 13 or 16.
    pub per_track: usize,
    /// The order of sectors within a track of `data`.
    pub order: Order,
    /// The image bytes, 35 tracks.
    pub data: Vec<u8>,
}

impl SectorImage {
    /// An image of `data` in `order`.
    ///
    /// # Errors
    ///
    /// The size is not that of a 13- or 16-sector disk, or the order does
    /// not fit the sector count.
    pub fn new(data: Vec<u8>, order: Order) -> Result<SectorImage> {
        let per_track = match (data.len(), order) {
            (LEN_16, Order::Dos | Order::Prodos) => 16,
            (LEN_13, Order::Physical) => 13,
            (n, _) => return Err(Error::UnknownFormat(n)),
        };
        Ok(SectorImage {
            per_track,
            order,
            data,
        })
    }

    /// A zero-filled 16-sector image.
    #[must_use]
    pub fn blank(order: Order) -> SectorImage {
        SectorImage {
            per_track: if order == Order::Physical { 13 } else { 16 },
            order,
            data: vec![
                0;
                if order == Order::Physical {
                    LEN_13
                } else {
                    LEN_16
                }
            ],
        }
    }

    fn file_index(&self, phys: usize) -> usize {
        if self.per_track == 13 {
            return phys;
        }
        let t = self.order.table();
        t.iter().position(|&p| usize::from(p) == phys).unwrap_or(0)
    }

    /// The bytes of physical sector `phys` of `track`.
    #[must_use]
    pub fn physical(&self, track: usize, phys: usize) -> &[u8] {
        let at = (track * self.per_track + self.file_index(phys)) * 256;
        &self.data[at..at + 256]
    }

    /// Set the bytes of physical sector `phys` of `track`.
    ///
    /// # Panics
    ///
    /// `bytes` is not 256 bytes or the sector is outside the disk.
    pub fn set_physical(&mut self, track: usize, phys: usize, bytes: &[u8]) {
        let at = (track * self.per_track + self.file_index(phys)) * 256;
        self.data[at..at + 256].copy_from_slice(bytes);
    }

    /// The bytes of DOS logical sector `sector` of `track`, the address a
    /// DOS 3.3 volume uses.
    #[must_use]
    pub fn dos_sector(&self, track: usize, sector: usize) -> &[u8] {
        let phys = if self.per_track == 13 {
            sector
        } else {
            usize::from(DOS_LOGICAL_TO_PHYS[sector & 15])
        };
        self.physical(track, phys)
    }

    /// Set DOS logical sector `sector` of `track`.
    ///
    /// # Panics
    ///
    /// `bytes` is not 256 bytes or the sector is outside the disk.
    pub fn set_dos_sector(&mut self, track: usize, sector: usize, bytes: &[u8]) {
        let phys = if self.per_track == 13 {
            sector
        } else {
            usize::from(DOS_LOGICAL_TO_PHYS[sector & 15])
        };
        self.set_physical(track, phys, bytes);
    }

    /// ProDOS block `block` (512 bytes), or `None` past the disk.
    #[must_use]
    pub fn block(&self, block: usize) -> Option<Vec<u8>> {
        if self.per_track != 16 || block >= 280 {
            return None;
        }
        let (t, s) = (block / 8, (block % 8) * 2);
        let mut v = Vec::with_capacity(512);
        for k in 0..2 {
            let phys = usize::from(PRODOS_LOGICAL_TO_PHYS[s + k]);
            v.extend_from_slice(self.physical(t, phys));
        }
        Some(v)
    }

    /// Set ProDOS block `block`.
    ///
    /// # Panics
    ///
    /// `bytes` is not 512 bytes or the block is past the disk.
    pub fn set_block(&mut self, block: usize, bytes: &[u8]) {
        assert!(self.per_track == 16 && block < 280 && bytes.len() == 512);
        let (t, s) = (block / 8, (block % 8) * 2);
        for k in 0..2 {
            let phys = usize::from(PRODOS_LOGICAL_TO_PHYS[s + k]);
            self.set_physical(t, phys, &bytes[k * 256..k * 256 + 256]);
        }
    }

    /// The same disk in another order.
    #[must_use]
    pub fn reordered(&self, order: Order) -> SectorImage {
        let mut out = SectorImage {
            per_track: self.per_track,
            order,
            data: vec![0; self.data.len()],
        };
        for t in 0..TRACKS {
            for p in 0..self.per_track {
                out.set_physical(t, p, self.physical(t, p));
            }
        }
        out
    }
}

/// How a track is laid out when nibblized.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Layout {
    /// The volume number in address fields.
    pub volume: u8,
    /// Self-sync bytes before the first sector.
    pub gap1: usize,
    /// Self-sync bytes between address and data fields.
    pub gap2: usize,
    /// Self-sync bytes after a data field.
    pub gap3: usize,
}

impl Default for Layout {
    fn default() -> Layout {
        Layout {
            volume: 254,
            gap1: 48,
            gap2: 6,
            gap3: 20,
        }
    }
}

impl Layout {
    fn for_13(self) -> Layout {
        Layout {
            gap2: 10,
            gap3: 25,
            ..self
        }
    }
}

fn address_field(w: &mut BitWriter, five: bool, volume: u8, track: u8, sector: u8) {
    w.bytes(&[0xD5, 0xAA, if five { 0xB5 } else { 0x96 }]);
    for v in [volume, track, sector, volume ^ track ^ sector] {
        w.bytes(&gcr::encode_4and4(v));
    }
    w.bytes(&[0xDE, 0xAA, 0xEB]);
}

/// The nibblized track `track` of `img`.
#[must_use]
pub fn nibblize_track(img: &SectorImage, track: usize, layout: Layout) -> Track {
    let five = img.per_track == 13;
    let layout = if five { layout.for_13() } else { layout };
    let mut w = BitWriter::default();
    w.sync(layout.gap1);
    for s in 0..img.per_track {
        address_field(&mut w, five, layout.volume, track as u8, s as u8);
        w.sync(layout.gap2);
        let mut sec = [0u8; 256];
        sec.copy_from_slice(img.physical(track, s));
        w.bytes(&[0xD5, 0xAA, 0xAD]);
        if five {
            w.bytes(&gcr::encode_53(&sec));
        } else {
            w.bytes(&gcr::encode_62(&sec));
        }
        w.bytes(&[0xDE, 0xAA, 0xEB]);
        w.sync(layout.gap3);
    }
    w.finish()
}

/// The whole image as a disk of 35 whole tracks.
#[must_use]
pub fn nibblize(img: &SectorImage, layout: Layout) -> Disk {
    Disk::from_whole_tracks(
        (0..TRACKS)
            .map(|t| nibblize_track(img, t, layout))
            .collect(),
    )
}

/// A sector image read back from the whole tracks of a disk.
///
/// # Errors
///
/// A track is missing, or a sector of it is missing or does not decode.
pub fn denibblize(disk: &Disk, per_track: usize, order: Order) -> Result<SectorImage> {
    let mut img = SectorImage {
        per_track,
        order,
        data: vec![0; TRACKS * per_track * 256],
    };
    for t in 0..TRACKS {
        let track = disk
            .quarter(4 * t)
            .ok_or_else(|| Error::Malformed(format!("track {t} has no data")))?;
        let scan = track.scan();
        for s in 0..per_track {
            let f = scan
                .sectors
                .iter()
                .find(|f| usize::from(f.sector) == s)
                .ok_or_else(|| Error::Malformed(format!("track {t} has no sector {s}")))?;
            match &f.data {
                Ok(d) => img.set_physical(t, s, d),
                Err(DataError::NoData) => {
                    return Err(Error::Malformed(format!(
                        "track {t} sector {s} has no data field"
                    )));
                }
                Err(DataError::Gcr(e)) => {
                    return Err(Error::Malformed(format!(
                        "track {t} sector {s} data field: {e:?}"
                    )));
                }
            }
        }
    }
    Ok(img)
}
