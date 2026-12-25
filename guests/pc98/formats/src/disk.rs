//! A loaded PC-98 disk: the image from `relift-diskimg`, its boot sector,
//! the hard disk partitions and the FAT volumes on it.

use relift_diskimg::{FloppyGeometry, HddGeometry, Image, load_image};

use crate::boot::BootSector;
use crate::error::{Error, Result};
use crate::fat::{Fat, known_bpb};
use crate::partition::{Partition, PartitionTable};
use crate::source::{ImageSource, Source};

/// The class of a floppy by geometry.
#[must_use]
pub fn floppy_class(g: &FloppyGeometry) -> &'static str {
    match (g.cylinders, g.heads, g.sectors_per_track, g.sector_size) {
        (77, 2, 8, 1024) => "2HD 1.2M (1024-byte sectors)",
        (80, 2, 8, 512) => "2DD 640K (512-byte sectors)",
        (80, 2, 9, 512) => "2DD 720K (512-byte sectors)",
        (80, 2, 18, 512) => "2HD 1.44M (512-byte sectors)",
        (_, _, _, 256) => "256-byte sectors",
        _ => "other geometry",
    }
}

/// A disk image with the PC-98 layers over it.
#[derive(Debug)]
pub struct Disk {
    image: Image,
}

impl Disk {
    /// Parses `bytes` as a disk image of the format `extension` and the content tell.
    ///
    /// # Errors
    ///
    /// [`Error::Image`] when the image does not parse.
    pub fn load(bytes: &[u8], extension: Option<&str>) -> Result<Self> {
        Ok(Self {
            image: load_image(bytes, extension)?,
        })
    }

    /// The image.
    #[must_use]
    pub fn image(&self) -> &Image {
        &self.image
    }

    /// The byte source over the image.
    ///
    /// # Errors
    ///
    /// [`Error::Image`] for a floppy without a uniform geometry.
    pub fn source(&self) -> Result<ImageSource<'_>> {
        ImageSource::new(&self.image)
    }

    /// The format name.
    #[must_use]
    pub fn format_name(&self) -> &'static str {
        match &self.image {
            Image::Floppy(f) => f.format_name(),
            Image::Hdd(h) => h.format_name(),
        }
    }

    /// The floppy geometry.
    #[must_use]
    pub fn floppy_geometry(&self) -> Option<FloppyGeometry> {
        match &self.image {
            Image::Floppy(f) => f.physical_geometry(),
            Image::Hdd(_) => None,
        }
    }

    /// The hard disk geometry.
    #[must_use]
    pub fn hdd_geometry(&self) -> Option<HddGeometry> {
        match &self.image {
            Image::Hdd(h) => Some(h.geometry),
            Image::Floppy(_) => None,
        }
    }

    /// The boot sector: sector 0 of the disk.
    ///
    /// # Errors
    ///
    /// [`Error::Truncated`] or [`Error::Image`].
    pub fn boot_sector(&self) -> Result<BootSector> {
        let src = self.source()?;
        let n = src.sector_size();
        BootSector::parse(&src.bytes(0, n, "boot sector")?)
    }

    /// The partition table of a hard disk.
    ///
    /// # Errors
    ///
    /// [`Error::NoPartition`] for a floppy or an empty table.
    pub fn partitions(&self) -> Result<PartitionTable> {
        match &self.image {
            Image::Hdd(_) => PartitionTable::read(&self.source()?),
            Image::Floppy(_) => Err(Error::NoPartition),
        }
    }

    /// The byte offset of a partition's boot sector.
    ///
    /// # Errors
    ///
    /// [`Error::BadPartition`] when the address is outside the disk.
    pub fn partition_base(&self, p: &Partition) -> Result<u64> {
        let g = self.hdd_geometry().ok_or(Error::NoPartition)?;
        let (start, _) = p.span(&g)?;
        Ok(u64::from(start) * u64::from(g.sector_size))
    }

    /// Opens the FAT volume of a floppy or of partition `index` of a hard disk.
    ///
    /// # Errors
    ///
    /// The error of [`Fat::open`], or [`Error::NoPartition`] for a missing slot.
    pub fn open_volume<'a>(
        &self,
        src: &'a ImageSource<'a>,
        partition: Option<usize>,
    ) -> Result<Fat<'a>> {
        match (&self.image, partition) {
            (Image::Floppy(_), _) => {
                let fallback = src.floppy_geometry().as_ref().and_then(known_bpb);
                Fat::open(src, 0, fallback)
            }
            (Image::Hdd(_), idx) => {
                let table = self.partitions()?;
                let p = match idx {
                    Some(i) => table.partitions.iter().find(|p| p.index == i),
                    None => table.partitions.iter().find(|p| {
                        p.system_id() != 0
                            && Fat::open(src, self.partition_base(p).unwrap_or(0), None).is_ok()
                    }),
                }
                .ok_or(Error::NoPartition)?;
                Fat::open(src, self.partition_base(p)?, None)
            }
        }
    }
}
