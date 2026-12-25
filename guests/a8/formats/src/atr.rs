//! ATR disk images (the SIO2PC format) and XFD, the same sectors with no
//! header. An ATR is a 16-byte header followed by every sector in order.
//! On a disk of 256-byte sectors the first three sectors are 128 bytes (the
//! OS boot reads them so); most images store them packed, some pad each one
//! to 256 bytes.

use crate::error::{Error, Result, le16};

/// The two header bytes: `$0296`, the 16-bit sum of "NICKATARI".
pub const MAGIC: [u8; 2] = [0x96, 0x02];
/// The header length.
pub const HEADER_LEN: usize = 16;
/// Header flag bit 4: the image has bad sectors (copy protection).
pub const FLAG_BAD_SECTORS: u8 = 0x10;
/// Header flag bit 5: the disk is write protected.
pub const FLAG_WRITE_PROTECT: u8 = 0x20;

/// The 16-byte ATR header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// The image size, without the header, in 16-byte paragraphs (low and
    /// high words joined).
    pub paragraphs: u32,
    /// The sector size the header names: 128, 256 or 512.
    pub sector_size: u16,
    /// The flags byte (offset 8).
    pub flags: u8,
    /// The first (or typical) bad sector (offsets 9-10).
    pub bad_sector: u16,
    /// The spare bytes (offsets 11-15).
    pub spare: [u8; 5],
}

impl Header {
    /// Read the header of an ATR image.
    ///
    /// # Errors
    ///
    /// The image is shorter than a header, the magic is wrong, or the
    /// sector size is not 128, 256 or 512.
    pub fn parse(b: &[u8]) -> Result<Header> {
        Error::need("ATR", HEADER_LEN, b.len())?;
        if b[..2] != MAGIC {
            return Err(Error::Signature("ATR"));
        }
        let sector_size = le16(b, 4);
        if !matches!(sector_size, 128 | 256 | 512) {
            return Err(Error::malformed(
                "ATR",
                format!("sector size {sector_size} is not 128, 256 or 512"),
            ));
        }
        let mut spare = [0u8; 5];
        spare.copy_from_slice(&b[11..16]);
        Ok(Header {
            paragraphs: u32::from(le16(b, 2)) | (u32::from(le16(b, 6)) << 16),
            sector_size,
            flags: b[8],
            bad_sector: le16(b, 9),
            spare,
        })
    }

    /// The header bytes.
    #[must_use]
    pub fn encode(&self) -> [u8; 16] {
        let mut h = [0u8; 16];
        h[..2].copy_from_slice(&MAGIC);
        h[2..4].copy_from_slice(&((self.paragraphs & 0xFFFF) as u16).to_le_bytes());
        h[4..6].copy_from_slice(&self.sector_size.to_le_bytes());
        h[6..8].copy_from_slice(&((self.paragraphs >> 16) as u16).to_le_bytes());
        h[8] = self.flags;
        h[9..11].copy_from_slice(&self.bad_sector.to_le_bytes());
        h[11..16].copy_from_slice(&self.spare);
        h
    }

    /// The image size, without the header, in bytes.
    #[must_use]
    pub fn data_len(&self) -> u64 {
        u64::from(self.paragraphs) * 16
    }
}

/// How the first three sectors of a 256-byte-sector disk are stored.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BootLayout {
    /// Every sector has the same size (128- and 512-byte disks).
    Uniform,
    /// The three boot sectors are 128 bytes each, packed.
    Packed,
    /// The three boot sectors are padded to 256 bytes each; only their first
    /// 128 bytes are data.
    Padded,
}

/// The named disk densities.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Density {
    /// 720 sectors of 128 bytes (810, 1050).
    Single,
    /// 1040 sectors of 128 bytes (1050 enhanced, "medium").
    Enhanced,
    /// 720 sectors of 256 bytes (XF551, Percom, modified drives).
    Double,
    /// 1440 sectors of 256 bytes: double-sided double density.
    DoubleSided,
    /// Any other size: a hard disk partition or a short image.
    Other,
}

impl Density {
    /// The density of `count` sectors of `size` bytes.
    #[must_use]
    pub fn of(size: u16, count: u32) -> Density {
        match (size, count) {
            (128, 720) => Density::Single,
            (128, 1040) => Density::Enhanced,
            (256, 720) => Density::Double,
            (256, 1440) => Density::DoubleSided,
            _ => Density::Other,
        }
    }

    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Density::Single => "single (SD)",
            Density::Enhanced => "enhanced (ED)",
            Density::Double => "double (DD)",
            Density::DoubleSided => "double-sided double (DS/DD)",
            Density::Other => "other",
        }
    }
}

/// The boot header the OS reads from sector 1.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct BootHeader {
    /// Byte 0: the boot flags (DFLAGS).
    pub flags: u8,
    /// Byte 1: the sectors to load (DBSECT), 0 meaning 256.
    pub sectors: u8,
    /// Bytes 2-3: where they load (BOOTAD).
    pub load: u16,
    /// Bytes 4-5: the init address, called after the boot (DOSINI).
    pub init: u16,
}

impl BootHeader {
    /// Read a boot header from the first bytes of a boot sector or record.
    #[must_use]
    pub fn parse(b: &[u8]) -> Option<BootHeader> {
        (b.len() >= 6).then(|| BootHeader {
            flags: b[0],
            sectors: b[1],
            load: le16(b, 2),
            init: le16(b, 4),
        })
    }

    /// The sectors the OS loads: `sectors`, with 0 read as 256.
    #[must_use]
    pub fn sector_count(&self) -> u32 {
        if self.sectors == 0 {
            256
        } else {
            u32::from(self.sectors)
        }
    }

    /// The address the OS jumps to after loading: the load address plus 6.
    #[must_use]
    pub fn run(&self) -> u16 {
        self.load.wrapping_add(6)
    }
}

/// A disk image as numbered sectors.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Disk {
    /// The ATR header, or `None` for an XFD.
    pub header: Option<Header>,
    /// The sector size.
    pub sector_size: u16,
    /// How the boot sectors are stored.
    pub layout: BootLayout,
    /// The number of sectors.
    pub count: u32,
    /// Bytes of the file past the last sector, or past what the header
    /// names.
    pub trailing: usize,
    data: Vec<u8>,
}

fn layout_of(size: u16, len: u64) -> Result<(BootLayout, u32)> {
    let s = u64::from(size);
    if size != 256 {
        return Ok((BootLayout::Uniform, (len / s) as u32));
    }
    if len < 384 {
        return Ok((BootLayout::Packed, (len / 128) as u32));
    }
    if len % 256 == 128 {
        return Ok((BootLayout::Packed, (3 + (len - 384) / 256) as u32));
    }
    if len.is_multiple_of(256) {
        return Ok((BootLayout::Padded, (len / 256) as u32));
    }
    Err(Error::UnknownSize {
        format: "ATR",
        len: len as usize,
    })
}

/// The XFD sizes: single, enhanced and double density.
pub const XFD_SIZES: [(usize, u16); 3] = [(92_160, 128), (133_120, 128), (184_320, 256)];

impl Disk {
    /// Read an ATR image.
    ///
    /// # Errors
    ///
    /// The header is bad, the file is shorter than the header says, or the
    /// size does not split into sectors.
    pub fn parse_atr(b: &[u8]) -> Result<Disk> {
        let h = Header::parse(b)?;
        let want = h.data_len();
        let have = (b.len() - HEADER_LEN) as u64;
        if have < want {
            return Err(Error::Short {
                format: "ATR",
                need: HEADER_LEN + want as usize,
                have: b.len(),
            });
        }
        let (layout, count) = layout_of(h.sector_size, want)?;
        let body = &b[HEADER_LEN..HEADER_LEN + want as usize];
        let used = sectors_len(h.sector_size, layout, count);
        Ok(Disk {
            sector_size: h.sector_size,
            header: Some(h),
            layout,
            count,
            trailing: (have - used) as usize,
            data: body[..used as usize].to_vec(),
        })
    }

    /// Read an XFD image: sectors only, the size telling the density.
    ///
    /// # Errors
    ///
    /// The size is not one of [`XFD_SIZES`].
    pub fn parse_xfd(b: &[u8]) -> Result<Disk> {
        let Some(&(_, size)) = XFD_SIZES.iter().find(|(n, _)| *n == b.len()) else {
            return Err(Error::UnknownSize {
                format: "XFD",
                len: b.len(),
            });
        };
        let (layout, count) = layout_of(size, b.len() as u64)?;
        Ok(Disk {
            header: None,
            sector_size: size,
            layout,
            count,
            trailing: 0,
            data: b.to_vec(),
        })
    }

    /// A blank disk of `count` sectors of `size` bytes; `layout` only
    /// matters for 256-byte sectors.
    #[must_use]
    pub fn blank(size: u16, count: u32, layout: BootLayout) -> Disk {
        let layout = match (size, layout) {
            (256, BootLayout::Uniform) => BootLayout::Padded,
            (256, l) => l,
            _ => BootLayout::Uniform,
        };
        let len = sectors_len(size, layout, count) as usize;
        Disk {
            header: None,
            sector_size: size,
            layout,
            count,
            trailing: 0,
            data: vec![0; len],
        }
    }

    /// The density name of the geometry.
    #[must_use]
    pub fn density(&self) -> Density {
        Density::of(self.sector_size, self.count)
    }

    /// Whether the header marks the disk write protected.
    #[must_use]
    pub fn write_protected(&self) -> bool {
        self.header
            .as_ref()
            .is_some_and(|h| h.flags & FLAG_WRITE_PROTECT != 0)
    }

    /// The data size of sector `n` (1-based): 128 for the boot sectors of a
    /// 256-byte disk.
    #[must_use]
    pub fn sector_len(&self, n: u32) -> usize {
        if self.sector_size == 256 && n <= 3 {
            128
        } else {
            usize::from(self.sector_size)
        }
    }

    fn offset(&self, n: u32) -> usize {
        let s = usize::from(self.sector_size);
        let i = (n - 1) as usize;
        match self.layout {
            BootLayout::Packed if n <= 3 => i * 128,
            BootLayout::Packed => 384 + (i - 3) * s,
            _ => i * s,
        }
    }

    /// Sector `n` (1-based).
    ///
    /// # Errors
    ///
    /// `n` is 0 or past the last sector.
    pub fn sector(&self, n: u32) -> Result<&[u8]> {
        self.check(n)?;
        let at = self.offset(n);
        Ok(&self.data[at..at + self.sector_len(n)])
    }

    /// Replace sector `n` with `bytes`, padding a short slice with zeros.
    ///
    /// # Errors
    ///
    /// `n` is not on the disk or `bytes` is longer than the sector.
    pub fn write_sector(&mut self, n: u32, bytes: &[u8]) -> Result<()> {
        self.check(n)?;
        let len = self.sector_len(n);
        if bytes.len() > len {
            return Err(Error::malformed(
                "ATR",
                format!("{} bytes do not fit sector {n} of {len}", bytes.len()),
            ));
        }
        let at = self.offset(n);
        self.data[at..at + len].fill(0);
        self.data[at..at + bytes.len()].copy_from_slice(bytes);
        Ok(())
    }

    fn check(&self, n: u32) -> Result<()> {
        if n == 0 || n > self.count {
            return Err(Error::BadSector {
                sector: n,
                count: self.count,
            });
        }
        Ok(())
    }

    /// The boot header of sector 1.
    #[must_use]
    pub fn boot(&self) -> Option<BootHeader> {
        self.sector(1).ok().and_then(BootHeader::parse)
    }

    /// The bytes the OS boot loads: the first `boot().sectors` sectors, each
    /// at its data size, or as many as the disk has.
    #[must_use]
    pub fn boot_image(&self) -> Vec<u8> {
        let Some(b) = self.boot() else {
            return Vec::new();
        };
        let mut out = Vec::new();
        for n in 1..=b.sector_count().min(self.count) {
            if let Ok(s) = self.sector(n) {
                out.extend_from_slice(s);
            }
        }
        out
    }

    /// The image as an ATR file, with the header's flags kept.
    #[must_use]
    pub fn encode_atr(&self) -> Vec<u8> {
        let len = self.data.len() as u32;
        let h = Header {
            paragraphs: len / 16,
            sector_size: self.sector_size,
            flags: self.header.as_ref().map_or(0, |h| h.flags),
            bad_sector: self.header.as_ref().map_or(0, |h| h.bad_sector),
            spare: self.header.as_ref().map_or([0; 5], |h| h.spare),
        };
        let mut out = h.encode().to_vec();
        out.extend_from_slice(&self.data);
        out
    }

    /// The sectors as an XFD file.
    #[must_use]
    pub fn encode_xfd(&self) -> Vec<u8> {
        self.data.clone()
    }
}

fn sectors_len(size: u16, layout: BootLayout, count: u32) -> u64 {
    let s = u64::from(size);
    let c = u64::from(count);
    match layout {
        BootLayout::Packed if c <= 3 => c * 128,
        BootLayout::Packed => 384 + (c - 3) * s,
        _ => c * s,
    }
}
