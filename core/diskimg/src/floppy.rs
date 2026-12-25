//! The floppy image: a parsed disk, the format it came from and the container
//! metadata that a lossless write needs.

use std::ops::{Deref, DerefMut};

use crate::d88::{self, D88Disk};
use crate::edsk::{self, Edsk, EdskSector};
use crate::error::FloppyError;
use crate::tracks::Tracks;
use crate::{dim, fdi, hdm, img, msa, nfd, st, stx, two_d, xdf};

use crate::nfd::{NfdExtra, NfdRevision};

/// The original format of a loaded floppy image (used for serialization).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[non_exhaustive]
pub enum FloppyFormat {
    /// Standard D88 format (.d88/.d98/.88d/.98d/.d68).
    D88,
    /// Fujitsu FM-7 disk format (.d77); a byte-compatible D88 container.
    D77,
    /// Headerless raw 2HD sector format (.hdm, .tfd).
    Hdm,
    /// T98Next floppy format, R0 revision (.nfd, magic `T98FDDIMAGE.R0`).
    NfdR0,
    /// T98Next floppy format, R1 revision (.nfd, magic `T98FDDIMAGE.R1`).
    NfdR1,
    /// Headerless raw 2D sector format (.2d).
    TwoD,
    /// X68000 DIFC.X container (.dim).
    Dim,
    /// Headerless raw X68000 2HD sector format (.xdf/.2hd).
    Xdf,
    /// Headerless raw IBM PC sector format (.img/.ima).
    Img,
    /// Anex86 FDI format (.fdi) with a geometry header.
    Fdi,
    /// CPCEMU DSK or Extended DSK (.dsk), the Amstrad CPC and ZX Spectrum +3
    /// format.
    Dsk,
    /// Headerless raw Atari ST sector format (.st), laid out by the boot sector.
    St,
    /// Atari ST Magic Shadow Archiver format (.msa), run-length packed tracks.
    Msa,
    /// Atari ST Pasti format (.stx), what the WD1772 returned per track.
    Stx,
}

impl FloppyFormat {
    /// Returns whether the parser of the format fills the track table from one
    /// geometry and stores the sectors of a track in logical order.
    pub const fn has_fixed_layout(self) -> bool {
        match self {
            FloppyFormat::Hdm
            | FloppyFormat::Xdf
            | FloppyFormat::TwoD
            | FloppyFormat::Img
            | FloppyFormat::Dim
            | FloppyFormat::Fdi
            | FloppyFormat::St
            | FloppyFormat::Msa => true,
            FloppyFormat::D88
            | FloppyFormat::D77
            | FloppyFormat::NfdR0
            | FloppyFormat::NfdR1
            | FloppyFormat::Dsk
            | FloppyFormat::Stx => false,
        }
    }

    /// Returns a human-readable format name.
    pub const fn name(self) -> &'static str {
        match self {
            FloppyFormat::D88 => "D88",
            FloppyFormat::D77 => "D77",
            FloppyFormat::Hdm => "HDM",
            FloppyFormat::NfdR0 => "NFD R0",
            FloppyFormat::NfdR1 => "NFD R1",
            FloppyFormat::TwoD => "2D",
            FloppyFormat::Dim => "DIM",
            FloppyFormat::Xdf => "XDF",
            FloppyFormat::Img => "IMG",
            FloppyFormat::Fdi => "FDI",
            FloppyFormat::Dsk => "DSK",
            FloppyFormat::St => "ST",
            FloppyFormat::Msa => "MSA",
            FloppyFormat::Stx => "STX",
        }
    }
}

/// Format-specific metadata preserved so an image can be re-emitted
/// losslessly.
#[derive(Debug, Clone)]
pub enum FormatExtra {
    /// DIM (X68000 DIFC.X) container header, preserved verbatim.
    Dim(Box<[u8; dim::DIM_HEADER_SIZE]>),
    /// NFD (T98-Next) container and per-sector metadata.
    Nfd(Box<NfdExtra>),
    /// FDI (Anex86) header up to its declared size, preserved verbatim.
    Fdi(Box<[u8]>),
    /// The DSK or Extended DSK container as read: its headers, padding and
    /// unformatted slots, which the sector model does not hold.
    Edsk(Box<Edsk>),
    /// MSA header and the stored body of every track.
    Msa(Box<msa::MsaExtra>),
    /// The STX container as read: headers, descriptors, raw WD1772 status,
    /// per-block timing and every byte the sector model does not hold.
    Stx(Box<stx::Stx>),
}

/// A parsed floppy disk image.
#[derive(Debug, Clone)]
pub struct FloppyImage {
    disk: D88Disk,
    /// Original image format.
    pub format: FloppyFormat,
    extra: Option<FormatExtra>,
}

impl Deref for FloppyImage {
    type Target = D88Disk;
    fn deref(&self) -> &Self::Target {
        &self.disk
    }
}

impl DerefMut for FloppyImage {
    fn deref_mut(&mut self) -> &mut Self::Target {
        &mut self.disk
    }
}

impl FloppyImage {
    /// Creates a `FloppyImage` from a pre-parsed `D88Disk`.
    pub fn from_d88(disk: D88Disk) -> Self {
        Self {
            disk,
            format: FloppyFormat::D88,
            extra: None,
        }
    }

    /// Parses a D88 floppy image from raw bytes.
    pub fn from_d88_bytes(data: &[u8]) -> Result<Self, FloppyError> {
        let disk = D88Disk::from_bytes(data).map_err(FloppyError::D88)?;
        Ok(Self::from_d88(disk))
    }

    /// Parses a D77 floppy image from raw bytes. D77 is the FM-7 disk format and
    /// shares the D88 container layout, so it parses through the same path while
    /// keeping its own format tag.
    pub fn from_d77_bytes(data: &[u8]) -> Result<Self, FloppyError> {
        let disk = D88Disk::from_bytes(data).map_err(FloppyError::D88)?;
        Ok(Self {
            disk,
            format: FloppyFormat::D77,
            extra: None,
        })
    }

    /// Parses an HDM floppy image from raw bytes.
    pub fn from_hdm_bytes(data: &[u8]) -> Result<Self, FloppyError> {
        let disk = hdm::from_bytes(data).map_err(FloppyError::Hdm)?;
        Ok(Self {
            disk,
            format: FloppyFormat::Hdm,
            extra: None,
        })
    }

    /// Parses an NFD floppy image from raw bytes, keeping the container and
    /// per-sector metadata for lossless re-emit.
    pub fn from_nfd_bytes(data: &[u8]) -> Result<Self, FloppyError> {
        let (disk, extra) = nfd::from_bytes(data).map_err(FloppyError::Nfd)?;
        let format = match extra.revision() {
            NfdRevision::R0 => FloppyFormat::NfdR0,
            NfdRevision::R1 => FloppyFormat::NfdR1,
        };
        Ok(Self {
            disk,
            format,
            extra: Some(FormatExtra::Nfd(extra)),
        })
    }

    /// Parses a 2D floppy image from raw bytes.
    pub fn from_2d_bytes(data: &[u8]) -> Result<Self, FloppyError> {
        let disk = two_d::from_bytes(data).map_err(FloppyError::TwoD)?;
        Ok(Self {
            disk,
            format: FloppyFormat::TwoD,
            extra: None,
        })
    }

    /// Parses a DIM floppy image from raw bytes, keeping the container header.
    pub fn from_dim_bytes(data: &[u8]) -> Result<Self, FloppyError> {
        let (disk, header) = dim::from_bytes(data).map_err(FloppyError::Dim)?;
        Ok(Self {
            disk,
            format: FloppyFormat::Dim,
            extra: Some(FormatExtra::Dim(header)),
        })
    }

    /// Parses an FDI floppy image from raw bytes, keeping the header.
    pub fn from_fdi_bytes(data: &[u8]) -> Result<Self, FloppyError> {
        let (disk, header) = fdi::from_bytes(data).map_err(FloppyError::Fdi)?;
        Ok(Self {
            disk,
            format: FloppyFormat::Fdi,
            extra: Some(FormatExtra::Fdi(header)),
        })
    }

    /// Parses an XDF floppy image from raw bytes.
    pub fn from_xdf_bytes(data: &[u8]) -> Result<Self, FloppyError> {
        let disk = xdf::from_bytes(data).map_err(FloppyError::Xdf)?;
        Ok(Self {
            disk,
            format: FloppyFormat::Xdf,
            extra: None,
        })
    }

    /// Parses a raw IMG floppy image from raw bytes.
    pub fn from_img_bytes(data: &[u8]) -> Result<Self, FloppyError> {
        let disk = img::from_bytes(data).map_err(FloppyError::Img)?;
        Ok(Self {
            disk,
            format: FloppyFormat::Img,
            extra: None,
        })
    }

    /// Parses an Atari ST `.st` image from raw bytes.
    pub fn from_st_bytes(data: &[u8]) -> Result<Self, FloppyError> {
        let disk = st::from_bytes(data).map_err(FloppyError::St)?;
        Ok(Self {
            disk,
            format: FloppyFormat::St,
            extra: None,
        })
    }

    /// Parses an Atari ST `.msa` image from raw bytes.
    pub fn from_msa_bytes(data: &[u8]) -> Result<Self, FloppyError> {
        let (disk, extra) = msa::from_bytes(data).map_err(FloppyError::Msa)?;
        Ok(Self {
            disk,
            format: FloppyFormat::Msa,
            extra: Some(FormatExtra::Msa(Box::new(extra))),
        })
    }

    /// Parses an Atari ST Pasti `.stx` image into the sector model, keeping
    /// the container for the write-back.
    pub fn from_stx_bytes(data: &[u8]) -> Result<Self, FloppyError> {
        let container = stx::Stx::from_bytes(data).map_err(FloppyError::Stx)?;
        Ok(Self {
            disk: container.to_disk(),
            format: FloppyFormat::Stx,
            extra: Some(FormatExtra::Stx(Box::new(container))),
        })
    }

    /// The STX container as read, when this is an STX image.
    pub fn stx(&self) -> Option<&stx::Stx> {
        match &self.extra {
            Some(FormatExtra::Stx(c)) => Some(c),
            _ => None,
        }
    }

    /// Returns the MSA metadata, when this is an MSA image.
    pub fn msa_extra(&self) -> Option<&msa::MsaExtra> {
        match &self.extra {
            Some(FormatExtra::Msa(extra)) => Some(extra),
            _ => None,
        }
    }

    /// Parses `data` as `format`.
    pub fn parse_as(format: FloppyFormat, data: &[u8]) -> Result<Self, FloppyError> {
        match format {
            FloppyFormat::D88 => Self::from_d88_bytes(data),
            FloppyFormat::D77 => Self::from_d77_bytes(data),
            FloppyFormat::Hdm => Self::from_hdm_bytes(data),
            FloppyFormat::NfdR0 | FloppyFormat::NfdR1 => Self::from_nfd_bytes(data),
            FloppyFormat::TwoD => Self::from_2d_bytes(data),
            FloppyFormat::Dim => Self::from_dim_bytes(data),
            FloppyFormat::Xdf => Self::from_xdf_bytes(data),
            FloppyFormat::Img => Self::from_img_bytes(data),
            FloppyFormat::Fdi => Self::from_fdi_bytes(data),
            FloppyFormat::Dsk => Self::from_dsk_bytes(data),
            FloppyFormat::St => Self::from_st_bytes(data),
            FloppyFormat::Msa => Self::from_msa_bytes(data),
            FloppyFormat::Stx => Self::from_stx_bytes(data),
        }
    }

    /// Parses a DSK or Extended DSK image into the sector model, keeping
    /// the container for the write-back.
    pub fn from_dsk_bytes(data: &[u8]) -> Result<Self, FloppyError> {
        let container = Edsk::from_bytes(data).map_err(FloppyError::Edsk)?;
        let disk = Tracks::from_edsk(&container)
            .and_then(|t| t.to_d88(""))
            .map_err(FloppyError::Tracks)?;
        Ok(Self {
            disk,
            format: FloppyFormat::Dsk,
            extra: Some(FormatExtra::Edsk(Box::new(container))),
        })
    }

    /// The DSK or Extended DSK container as read, when this is a DSK image.
    pub fn edsk(&self) -> Option<&Edsk> {
        match &self.extra {
            Some(FormatExtra::Edsk(e)) => Some(e),
            _ => None,
        }
    }

    fn dsk(&self) -> Option<Edsk> {
        let mut out = self.edsk()?.clone();
        let sides = usize::from(out.sides);
        for (slot, track) in out.tracks.iter_mut().enumerate() {
            let index = (slot / sides) * 2 + slot % sides;
            let sectors = self.disk.track_sectors(index);
            if track.header.is_none() {
                if !sectors.is_empty() {
                    return None;
                }
                continue;
            }
            let old = std::mem::take(&mut track.sectors);
            track.sectors = sectors
                .iter()
                .enumerate()
                .map(|(i, s)| {
                    let extra = s.extra.as_deref();
                    let mut data = s.data.clone();
                    if let Some(e) = extra {
                        for copy in &e.weak_copies {
                            data.extend_from_slice(copy);
                        }
                    }
                    EdskSector {
                        c: s.cylinder,
                        h: s.head,
                        r: s.record,
                        n: s.size_code,
                        st1: extra.and_then(|e| e.st1).unwrap_or(0),
                        st2: extra.and_then(|e| e.st2).unwrap_or(0),
                        length_field: old
                            .get(i)
                            .filter(|o| o.data.len() == data.len())
                            .map_or(u16::try_from(data.len()).unwrap_or(u16::MAX), |o| {
                                o.length_field
                            }),
                        data,
                    }
                })
                .collect();
        }
        Some(out)
    }

    /// Returns a human-readable format name.
    pub fn format_name(&self) -> &'static str {
        self.format.name()
    }

    /// Returns the underlying disk.
    pub fn disk(&self) -> &D88Disk {
        &self.disk
    }

    /// Returns the NFD metadata, when this is an NFD image.
    pub fn nfd_extra(&self) -> Option<&NfdExtra> {
        match &self.extra {
            Some(FormatExtra::Nfd(extra)) => Some(extra),
            _ => None,
        }
    }

    /// Serializes the image back to its source on-disk format.
    pub fn to_bytes(&self) -> Vec<u8> {
        match self.format {
            FloppyFormat::D88 | FloppyFormat::D77 => self.disk.to_bytes(),
            FloppyFormat::Hdm => hdm::to_bytes(&self.disk),
            FloppyFormat::NfdR0 => nfd::to_bytes_r0(&self.disk, self.nfd_extra()),
            FloppyFormat::NfdR1 => nfd::to_bytes_r1(&self.disk, self.nfd_extra()),
            FloppyFormat::TwoD => two_d::to_bytes(&self.disk),
            FloppyFormat::Dim => dim::to_bytes(&self.disk, self.dim_header()),
            FloppyFormat::Xdf => xdf::to_bytes(&self.disk),
            FloppyFormat::Img => img::to_bytes(&self.disk),
            FloppyFormat::Fdi => fdi::to_bytes(&self.disk, self.fdi_header()),
            FloppyFormat::Dsk => self.dsk().map_or_else(Vec::new, |e| e.to_bytes()),
            FloppyFormat::St => st::to_bytes(&self.disk),
            FloppyFormat::Msa => msa::to_bytes(&self.disk, self.msa_extra()),
            FloppyFormat::Stx => self
                .stx()
                .and_then(|c| c.with_disk(&self.disk).ok())
                .map_or_else(Vec::new, |c| c.to_bytes()),
        }
    }

    /// Returns why the image cannot be written back to its format without
    /// loss, or `None` when it can.
    pub fn lossless_reemit_error(&self) -> Option<&'static str> {
        let fits = |ok: bool, text: &'static str| if ok { None } else { Some(text) };
        match self.format {
            FloppyFormat::D88 | FloppyFormat::D77 => None,
            FloppyFormat::Hdm => fits(
                hdm::is_representable(&self.disk),
                "HDM cannot represent the current track layout",
            ),
            FloppyFormat::NfdR0 => nfd::r0_reemit_error(&self.disk),
            FloppyFormat::NfdR1 => nfd::r1_reemit_error(&self.disk, self.nfd_extra()),
            FloppyFormat::TwoD => fits(
                two_d::is_representable(&self.disk),
                "2D cannot represent the current track layout",
            ),
            FloppyFormat::Dim => fits(
                dim::is_representable(&self.disk, self.dim_header()),
                "DIM cannot represent the current track layout",
            ),
            FloppyFormat::Xdf => fits(
                xdf::is_representable(&self.disk),
                "XDF cannot represent the current track layout",
            ),
            FloppyFormat::Img => fits(
                img::is_representable(&self.disk),
                "IMG cannot represent the current track layout",
            ),
            FloppyFormat::Fdi => fits(
                fdi::is_representable(&self.disk, self.fdi_header()),
                "FDI cannot represent the current track layout",
            ),
            FloppyFormat::Dsk => match self.dsk() {
                Some(e) => e.reemit_error(),
                None => Some("a DSK image has a sector on a slot its container leaves unformatted"),
            },
            FloppyFormat::St => fits(
                st::is_representable(&self.disk),
                "ST cannot represent the current track layout",
            ),
            FloppyFormat::Msa => fits(
                msa::is_representable(&self.disk, self.msa_extra()),
                "MSA cannot represent the current track layout",
            ),
            FloppyFormat::Stx => match self.stx() {
                Some(c) => c.with_disk(&self.disk).err(),
                None => Some("an STX image has no container"),
            },
        }
    }

    fn dim_header(&self) -> &[u8; dim::DIM_HEADER_SIZE] {
        const DEFAULT_DIM_HEADER: [u8; dim::DIM_HEADER_SIZE] = dim::blank_header();
        match &self.extra {
            Some(FormatExtra::Dim(header)) => header,
            _ => &DEFAULT_DIM_HEADER,
        }
    }

    fn fdi_header(&self) -> &[u8] {
        const DEFAULT_FDI_HEADER: [u8; fdi::FDI_STANDARD_HEADER_SIZE] = fdi::standard_2hd_header();
        if let Some(FormatExtra::Fdi(header)) = &self.extra {
            header
        } else {
            &DEFAULT_FDI_HEADER
        }
    }
}

/// The file extensions of the floppy disk images in lowercase without the dot.
pub const FLOPPY_EXTENSIONS: &[&str] = &[
    "d88", "d98", "88d", "98d", "d77", "d68", "hdm", "tfd", "nfd", "fdi", "2d", "dim", "xdf",
    "2hd", "img", "ima", "dsk", "st", "msa", "stx",
];

fn format_of_extension(extension: &str) -> Option<FloppyFormat> {
    match extension {
        "d88" | "d98" | "88d" | "98d" | "d68" => Some(FloppyFormat::D88),
        "d77" => Some(FloppyFormat::D77),
        "hdm" | "tfd" => Some(FloppyFormat::Hdm),
        "nfd" => Some(FloppyFormat::NfdR0),
        "fdi" => Some(FloppyFormat::Fdi),
        "2d" => Some(FloppyFormat::TwoD),
        "dim" => Some(FloppyFormat::Dim),
        "xdf" | "2hd" => Some(FloppyFormat::Xdf),
        "img" | "ima" => Some(FloppyFormat::Img),
        "dsk" => Some(FloppyFormat::Dsk),
        "st" => Some(FloppyFormat::St),
        "msa" => Some(FloppyFormat::Msa),
        "stx" => Some(FloppyFormat::Stx),
        _ => None,
    }
}

/// Detects the format of a floppy image from its bytes and an optional file
/// extension hint (lowercase or not, without the dot).
///
/// A known extension decides between formats of the same size (`.2d` and
/// `.img` at 327,680 bytes, `.hdm` and `.xdf` at 1,261,568 bytes), and a
/// container signature (NFD, DIM, DSK, STX, an MSA image that parses)
/// always wins over the extension. Without a known extension the bytes
/// decide: an NFD or DIM signature, a consistent D88
/// header, a consistent FDI header, then the exact size of a raw layout; a
/// 327,680-byte image reads as 2D and a 1,261,568-byte image as HDM.
pub fn detect_floppy_format(
    data: &[u8],
    extension: Option<&str>,
) -> Result<FloppyFormat, FloppyError> {
    if data.len() >= 15 && &data[..15] == b"T98FDDIMAGE.R0\0" {
        return Ok(FloppyFormat::NfdR0);
    }
    if data.len() >= 15 && &data[..15] == b"T98FDDIMAGE.R1\0" {
        return Ok(FloppyFormat::NfdR1);
    }
    if dim::has_magic(data) && data.len() >= dim::DIM_HEADER_SIZE {
        return Ok(FloppyFormat::Dim);
    }
    if edsk::has_magic(data) {
        return Ok(FloppyFormat::Dsk);
    }
    if msa::has_magic(data) && msa::from_bytes(data).is_ok() {
        return Ok(FloppyFormat::Msa);
    }
    if stx::has_magic(data) {
        return Ok(FloppyFormat::Stx);
    }
    let hint = extension
        .map(str::to_ascii_lowercase)
        .and_then(|extension| format_of_extension(&extension));
    if let Some(format) = hint {
        return Ok(format);
    }
    if d88::split_disks(data).is_ok_and(|disks| !disks.is_empty()) {
        return Ok(FloppyFormat::D88);
    }
    if fdi::from_bytes(data).is_ok() {
        return Ok(FloppyFormat::Fdi);
    }
    if data.len() == hdm::HDM_FILE_SIZE {
        return Ok(FloppyFormat::Hdm);
    }
    if data.len() == two_d::TWO_D_FILE_SIZE {
        return Ok(FloppyFormat::TwoD);
    }
    if img::detect_geometry(data.len()).is_some() {
        return Ok(FloppyFormat::Img);
    }
    Err(FloppyError::UnrecognizedFormat)
}

/// Loads a floppy image, detecting the format with [`detect_floppy_format`].
/// A buffer of concatenated D88 images loads its first disk; use
/// [`load_floppy_images`] for all of them.
pub fn load_floppy_image(data: &[u8], extension: Option<&str>) -> Result<FloppyImage, FloppyError> {
    let format = detect_floppy_format(data, extension)?;
    match format {
        FloppyFormat::D88 | FloppyFormat::D77 => {
            let first = d88::split_disks(data)
                .map_err(FloppyError::D88)?
                .into_iter()
                .next()
                .ok_or(FloppyError::D88(d88::D88Error::TooSmall))?;
            FloppyImage::parse_as(format, first)
        }
        _ => FloppyImage::parse_as(format, data),
    }
}

/// Loads every disk of a floppy image file. A buffer of concatenated D88
/// images gives one image per disk; every other format gives one image.
pub fn load_floppy_images(
    data: &[u8],
    extension: Option<&str>,
) -> Result<Vec<FloppyImage>, FloppyError> {
    let format = detect_floppy_format(data, extension)?;
    match format {
        FloppyFormat::D88 | FloppyFormat::D77 => d88::split_disks(data)
            .map_err(FloppyError::D88)?
            .into_iter()
            .map(|disk| FloppyImage::parse_as(format, disk))
            .collect(),
        _ => FloppyImage::parse_as(format, data).map(|image| vec![image]),
    }
}

/// The type of a blank floppy disk image.
#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum FddType {
    /// 2HD 1.2 MB: 77 cylinders, 2 heads, 8 sectors of 1024 bytes.
    Hd2,
    /// 2HD 1.44 MB: 80 cylinders, 2 heads, 18 sectors of 512 bytes.
    Hd2Fmt144,
    /// 2DD 640 KB: 80 cylinders, 2 heads, 16 sectors of 256 bytes.
    Dd2,
    /// 2DD 720 KB: 80 cylinders, 2 heads, 9 sectors of 512 bytes.
    Dd2Fmt720,
    /// 2D 320 KB: 40 cylinders, 2 heads, 16 sectors of 256 bytes.
    D2,
}
