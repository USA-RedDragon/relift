//! Byte sources: a flat byte slice or a parsed disk image read through its
//! sector model, so the FAT reader works on every image format.

use relift_diskimg::{FloppyGeometry, FloppyImage, HddImage, Image};

use crate::error::{Error, Result};

/// Random access to the bytes of a disk.
pub trait Source {
    /// The size of one physical sector in bytes.
    fn sector_size(&self) -> usize;
    /// The number of physical sectors.
    fn sectors(&self) -> u64;
    /// Fills `buf` from byte `offset`; false when the range is outside the disk
    /// or a sector is missing.
    fn read(&self, offset: u64, buf: &mut [u8]) -> bool;

    /// Reads `len` bytes from `offset`.
    ///
    /// # Errors
    ///
    /// [`Error::Truncated`] when the range cannot be read.
    fn bytes(&self, offset: u64, len: usize, what: &'static str) -> Result<Vec<u8>> {
        let limit = self.sectors().saturating_mul(self.sector_size() as u64);
        if offset.saturating_add(len as u64) > limit {
            return Err(Error::Truncated { what });
        }
        let mut v = vec![0u8; len];
        if self.read(offset, &mut v) {
            Ok(v)
        } else {
            Err(Error::Truncated { what })
        }
    }
}

/// A flat run of equal sectors in memory.
#[derive(Debug, Clone, Copy)]
pub struct BytesSource<'a> {
    data: &'a [u8],
    sector_size: usize,
}

impl<'a> BytesSource<'a> {
    /// Wraps `data` as sectors of `sector_size` bytes (at least 1).
    #[must_use]
    pub fn new(data: &'a [u8], sector_size: usize) -> Self {
        Self {
            data,
            sector_size: sector_size.max(1),
        }
    }
}

impl Source for BytesSource<'_> {
    fn sector_size(&self) -> usize {
        self.sector_size
    }

    fn sectors(&self) -> u64 {
        (self.data.len() / self.sector_size) as u64
    }

    fn read(&self, offset: u64, buf: &mut [u8]) -> bool {
        let Ok(start) = usize::try_from(offset) else {
            return false;
        };
        let Some(end) = start.checked_add(buf.len()) else {
            return false;
        };
        match self.data.get(start..end) {
            Some(s) => {
                buf.copy_from_slice(s);
                true
            }
            None => false,
        }
    }
}

/// A parsed disk image, addressed by logical sector.
#[derive(Debug, Clone, Copy)]
pub struct ImageSource<'a> {
    image: &'a Image,
    floppy: Option<FloppyGeometry>,
}

impl<'a> ImageSource<'a> {
    /// Wraps an image.
    ///
    /// # Errors
    ///
    /// [`Error::Image`] when a floppy has no uniform geometry.
    pub fn new(image: &'a Image) -> Result<Self> {
        let floppy = match image {
            Image::Floppy(f) => Some(
                f.physical_geometry()
                    .ok_or_else(|| Error::Image("floppy tracks are not uniform".into()))?,
            ),
            Image::Hdd(_) => None,
        };
        Ok(Self { image, floppy })
    }

    /// The floppy geometry, when the image is a floppy.
    #[must_use]
    pub fn floppy_geometry(&self) -> Option<FloppyGeometry> {
        self.floppy
    }

    fn floppy_sector(f: &FloppyImage, g: &FloppyGeometry, lba: u64) -> Option<Vec<u8>> {
        let spt = u64::from(g.sectors_per_track);
        let heads = u64::from(g.heads);
        let cylinder = lba / (spt * heads);
        let head = (lba / spt) % heads;
        let rank = usize::try_from(lba % spt).ok()?;
        let (c, h, r, n) = f.logical_sector_id(
            g,
            u8::try_from(cylinder).ok()?,
            u8::try_from(head).ok()?,
            rank,
        )?;
        f.find_sector(c, h, r, n).map(|s| s.data.clone())
    }

    fn hdd_sector(h: &HddImage, lba: u64) -> Option<&[u8]> {
        h.read_sector(u32::try_from(lba).ok()?)
    }
}

impl Source for ImageSource<'_> {
    fn sector_size(&self) -> usize {
        match (self.image, &self.floppy) {
            (Image::Floppy(_), Some(g)) => usize::from(g.sector_size),
            (Image::Hdd(h), _) => usize::from(h.geometry.sector_size).max(1),
            _ => 1,
        }
    }

    fn sectors(&self) -> u64 {
        match (self.image, &self.floppy) {
            (Image::Floppy(_), Some(g)) => {
                u64::from(g.cylinders) * u64::from(g.heads) * u64::from(g.sectors_per_track)
            }
            (Image::Hdd(h), _) => u64::from(h.geometry.total_sectors()),
            _ => 0,
        }
    }

    fn read(&self, offset: u64, buf: &mut [u8]) -> bool {
        let ss = self.sector_size() as u64;
        let mut done = 0usize;
        while done < buf.len() {
            let at = offset + done as u64;
            let lba = at / ss;
            let inner = (at % ss) as usize;
            let take = (ss as usize - inner).min(buf.len() - done);
            let ok = match (self.image, &self.floppy) {
                (Image::Floppy(f), Some(g)) => match Self::floppy_sector(f, g, lba) {
                    Some(s) if s.len() >= inner + take => {
                        buf[done..done + take].copy_from_slice(&s[inner..inner + take]);
                        true
                    }
                    _ => false,
                },
                (Image::Hdd(h), _) => match Self::hdd_sector(h, lba) {
                    Some(s) if s.len() >= inner + take => {
                        buf[done..done + take].copy_from_slice(&s[inner..inner + take]);
                        true
                    }
                    _ => false,
                },
                _ => false,
            };
            if !ok {
                return false;
            }
            done += take;
        }
        true
    }
}
