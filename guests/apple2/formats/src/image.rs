//! Any supported disk image file as one thing: its container, its sector
//! order, its bit-level tracks and its catalog.

use crate::error::{Error, Result};
use crate::sector::{self, Layout, Order, SectorImage};
use crate::track::{Disk, TrackScan};
use crate::twoimg::{DataFormat, TwoImg};
use crate::woz::{CrcStatus, Woz};
use crate::{dos33, nib, order, prodos};

/// The container of an image file.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Container {
    /// `.dsk`, sectors in either order.
    Dsk,
    /// `.do`, DOS order.
    Do,
    /// `.po`, ProDOS order.
    Po,
    /// `.d13`, 13 sectors per track.
    D13,
    /// `.nib`.
    Nib,
    /// WOZ 1.
    Woz1,
    /// WOZ 2 and 2.1.
    Woz2,
    /// 2IMG.
    TwoImg,
}

impl Container {
    /// The name used in output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Container::Dsk => "dsk",
            Container::Do => "do",
            Container::Po => "po",
            Container::D13 => "d13",
            Container::Nib => "nib",
            Container::Woz1 => "woz1",
            Container::Woz2 => "woz2",
            Container::TwoImg => "2mg",
        }
    }
}

/// A directory listing of either file system.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Catalog {
    /// DOS 3.3 or 3.2.
    Dos(dos33::DosCatalog),
    /// ProDOS.
    Prodos(prodos::ProCatalog),
}

/// One line of the track report.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct TrackLine {
    /// The quarter-track position.
    pub quarter: usize,
    /// The scan of its track.
    pub scan: TrackScan,
}

/// A parsed disk image file.
#[derive(Clone, Debug)]
pub struct Image {
    /// The container.
    pub container: Container,
    /// The sector order decision, for sector-image containers.
    pub order: Option<order::Detection>,
    /// The sectors, when the container holds sectors.
    pub sectors: Option<SectorImage>,
    /// The bit-level tracks: nibblized for sector images.
    pub disk: Disk,
    /// The WOZ file, when it is one.
    pub woz: Option<Woz>,
    /// The 2IMG header, when there is one.
    pub twoimg: Option<TwoImg>,
    /// Things worth a warning.
    pub warnings: Vec<String>,
}

fn ext_hint(ext: Option<&str>) -> (Option<Order>, Container) {
    match ext.map(str::to_ascii_lowercase).as_deref() {
        Some("do") => (Some(Order::Dos), Container::Do),
        Some("po") => (Some(Order::Prodos), Container::Po),
        _ => (None, Container::Dsk),
    }
}

impl Image {
    /// Parse an image file. `ext` is the file extension without the dot, if
    /// any; `forced` overrides the sector order of 16-sector images.
    ///
    /// # Errors
    ///
    /// The file is no known container, or a container structure is damaged.
    pub fn parse(bytes: &[u8], ext: Option<&str>, forced: Option<Order>) -> Result<Image> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        if bytes.starts_with(b"WOZ1") || bytes.starts_with(b"WOZ2") {
            return Image::from_woz(bytes);
        }
        if TwoImg::is_2img(bytes) {
            return Image::from_2img(bytes, forced);
        }
        let (hint, container) = ext_hint(ext);
        match bytes.len() {
            nib::LEN => Ok(Image {
                container: Container::Nib,
                order: None,
                sectors: None,
                disk: nib::parse(bytes)?,
                woz: None,
                twoimg: None,
                warnings: Vec::new(),
            }),
            sector::LEN_13 => {
                let img = SectorImage::new(bytes.to_vec(), Order::Physical)?;
                Ok(Image::from_sectors(img, Container::D13, None))
            }
            sector::LEN_16 => {
                let det = match (forced, hint) {
                    (Some(o), _) => order::chosen(bytes, o, "override"),
                    (None, Some(o)) => order::chosen(bytes, o, "extension"),
                    (None, None) => order::detect(bytes, Order::Dos),
                };
                let img = SectorImage::new(bytes.to_vec(), det.order)?;
                Ok(Image::from_sectors(img, container, Some(det)))
            }
            n => Err(Error::UnknownFormat(n)),
        }
    }

    fn from_sectors(
        img: SectorImage,
        container: Container,
        det: Option<order::Detection>,
    ) -> Image {
        let mut warnings = Vec::new();
        if let Some(d) = &det {
            warnings.extend(
                d.reasons
                    .iter()
                    .filter(|r| r.starts_with("warning"))
                    .cloned(),
            );
        }
        Image {
            container,
            order: det,
            disk: sector::nibblize(&img, Layout::default()),
            sectors: Some(img),
            woz: None,
            twoimg: None,
            warnings,
        }
    }

    fn from_woz(bytes: &[u8]) -> Result<Image> {
        let w = Woz::parse_lenient(bytes)?;
        let mut warnings = Vec::new();
        match w.crc {
            CrcStatus::Ok => {}
            CrcStatus::Unset => warnings.push("the WOZ header holds no CRC".into()),
            CrcStatus::Mismatch { stored, computed } => warnings.push(format!(
                "WOZ CRC mismatch: header {stored:08X}, file {computed:08X}"
            )),
        }
        if w.flux_map.is_some() {
            warnings.push("FLUX chunk present: flux tracks are listed, not read".into());
        }
        Ok(Image {
            container: if w.container == 1 {
                Container::Woz1
            } else {
                Container::Woz2
            },
            order: None,
            sectors: None,
            disk: w.disk(),
            woz: Some(w),
            twoimg: None,
            warnings,
        })
    }

    fn from_2img(bytes: &[u8], forced: Option<Order>) -> Result<Image> {
        let h = TwoImg::parse(bytes)?;
        let data = h.data(bytes);
        let mut warnings = Vec::new();
        let (sectors, order, disk) = match h.format {
            DataFormat::Nib => (None, None, nib::parse(data)?),
            DataFormat::Dos | DataFormat::Prodos => {
                let header_order = if h.format == DataFormat::Dos {
                    Order::Dos
                } else {
                    Order::Prodos
                };
                if h.format == DataFormat::Prodos && h.blocks as usize * 512 != data.len() {
                    return Err(Error::Malformed(format!(
                        "2IMG says {} blocks but holds {} data bytes",
                        h.blocks,
                        data.len()
                    )));
                }
                if data.len() == sector::LEN_16 {
                    let det = match forced {
                        Some(o) => order::chosen(data, o, "override"),
                        None => order::chosen(data, header_order, "header"),
                    };
                    let img = SectorImage::new(data.to_vec(), det.order)?;
                    let disk = sector::nibblize(&img, Layout::default());
                    (Some(img), Some(det), disk)
                } else {
                    warnings.push(format!(
                        "{} data bytes: only 140 KiB 5.25 inch images are read",
                        data.len()
                    ));
                    (None, None, Disk::empty())
                }
            }
        };
        Ok(Image {
            container: Container::TwoImg,
            order,
            sectors,
            disk,
            woz: None,
            twoimg: Some(h),
            warnings,
        })
    }

    /// The sectors of the image, read back from its tracks when the
    /// container holds none.
    ///
    /// # Errors
    ///
    /// The tracks do not hold all sectors of a standard disk.
    pub fn sector_image(&self) -> Result<SectorImage> {
        if let Some(s) = &self.sectors {
            return Ok(s.clone());
        }
        let five = self
            .disk
            .quarter(0)
            .is_some_and(|t| t.scan().sectors.iter().any(|s| s.five_and_three));
        if five {
            sector::denibblize(&self.disk, 13, Order::Physical)
        } else {
            sector::denibblize(&self.disk, 16, Order::Dos)
        }
    }

    /// The directory of the volume.
    ///
    /// # Errors
    ///
    /// No DOS 3.3 or ProDOS volume is found, or its directory is damaged.
    pub fn catalog(&self) -> Result<Catalog> {
        let img = self.sector_image()?;
        let d = dos33::probe(&img).score;
        let p = if img.per_track == 16 {
            prodos::probe(&img).0
        } else {
            0
        };
        match (d >= 6, p >= 5) {
            (true, false) => dos33::catalog(&img).map(Catalog::Dos),
            (false, true) => prodos::catalog(&img).map(Catalog::Prodos),
            (true, true) if d >= p => dos33::catalog(&img).map(Catalog::Dos),
            (true, true) => prodos::catalog(&img).map(Catalog::Prodos),
            (false, false) => Err(Error::NoFileSystem),
        }
    }

    /// Scan every quarter track that has data.
    #[must_use]
    pub fn track_report(&self) -> Vec<TrackLine> {
        self.disk
            .mapped()
            .map(|(quarter, t)| TrackLine {
                quarter,
                scan: t.scan(),
            })
            .collect()
    }
}
