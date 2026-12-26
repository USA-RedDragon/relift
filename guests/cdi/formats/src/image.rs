//! Sector layouts of a CD-i image: raw 2352-byte Mode 2 sectors (sync,
//! BCD minute-second-frame header, 8-byte subheader), stripped 2336-byte
//! sectors (subheader and data) and cooked 2048-byte blocks. Framing,
//! subheaders and BCD addresses come from `cdrom-xa`.

use cdrom_xa::sector::{
    COOKED_SECTOR_SIZE, MODE2_2336_SIZE, Msf, RAW_SECTOR_SIZE, SYNC_PATTERN, SectorMode, Subheader,
    verify_mode2_form1_edc_ecc, verify_mode2_form2_edc_allow_zero,
};

use crate::error::{Error, Result};

/// The user data bytes of a block as the file system sees it.
pub const BLOCK: usize = 2048;
/// The block holding the first disc label record.
pub const LABEL_BLOCK: u32 = 16;
const LABEL_ID: &[u8; 6] = b"CD-I \x01";

/// How an image stores its sectors.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SectorLayout {
    /// 2352 bytes: sync, header, subheader, data and error codes.
    Raw2352,
    /// 2336 bytes: subheader, data and error codes.
    Stripped2336,
    /// 2048 bytes: data only.
    Cooked2048,
}

impl SectorLayout {
    /// A short name for reports.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            SectorLayout::Raw2352 => "2352",
            SectorLayout::Stripped2336 => "2336",
            SectorLayout::Cooked2048 => "2048",
        }
    }

    fn mode(self) -> SectorMode {
        match self {
            SectorLayout::Raw2352 => SectorMode::Mode2_2352,
            SectorLayout::Stripped2336 => SectorMode::Mode2_2336,
            SectorLayout::Cooked2048 => SectorMode::Cooked2048,
        }
    }
}

/// An image as a sequence of sectors.
#[derive(Debug, Clone, Copy)]
pub struct Image<'a> {
    bytes: &'a [u8],
    layout: SectorLayout,
}

/// One sector, decoded.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct SectorView<'a> {
    /// The header address of a raw sector.
    pub msf: Option<Msf>,
    /// The subheader of a raw or stripped sector.
    pub subheader: Option<Subheader>,
    /// The data field: 2048 bytes in Form 1 and cooked sectors, 2324 in Form 2.
    pub data: &'a [u8],
}

/// What [`Image::verify`] found.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Verify {
    /// Sectors looked at.
    pub sectors: usize,
    /// Sectors whose sync, mode, address or subheader copy is wrong.
    pub bad_headers: usize,
    /// Sectors whose error detection code is wrong.
    pub bad_edc: usize,
    /// Sectors in Form 2.
    pub form2: usize,
    /// The first sector with a problem.
    pub first_bad: Option<u32>,
}

fn probe(bytes: &[u8], stride: usize, offset: usize) -> bool {
    let at = stride * LABEL_BLOCK as usize + offset;
    bytes
        .get(at..at + 7)
        .is_some_and(|s| matches!(s[0], 1 | 2) && &s[1..] == LABEL_ID)
}

impl<'a> Image<'a> {
    /// Detect the layout of `bytes`: raw when the length is a multiple of
    /// 2352 and the first sector opens with the sync pattern; otherwise
    /// the 2336 or 2048 layout whose block 16 holds a disc label.
    ///
    /// # Errors
    ///
    /// Empty or oddly sized input, a raw image that is not Mode 2, or a
    /// length that fits both small layouts with no label to decide.
    pub fn new(bytes: &'a [u8]) -> Result<Self> {
        if bytes.is_empty() {
            return Err(Error::TooShort(0));
        }
        let n = bytes.len();
        if n.is_multiple_of(RAW_SECTOR_SIZE) && bytes.starts_with(&SYNC_PATTERN) {
            if bytes[15] != 2 {
                return Err(Error::UnsupportedMode(bytes[15]));
            }
            return Ok(Self {
                bytes,
                layout: SectorLayout::Raw2352,
            });
        }
        let s2336 = n.is_multiple_of(MODE2_2336_SIZE);
        let s2048 = n.is_multiple_of(COOKED_SECTOR_SIZE);
        let layout = match (s2336, s2048) {
            (false, false) => return Err(Error::BadImageSize(n)),
            (true, false) => SectorLayout::Stripped2336,
            (false, true) => SectorLayout::Cooked2048,
            (true, true) => {
                match (
                    probe(bytes, MODE2_2336_SIZE, 8),
                    probe(bytes, COOKED_SECTOR_SIZE, 0),
                ) {
                    (true, false) => SectorLayout::Stripped2336,
                    (false, true) => SectorLayout::Cooked2048,
                    _ => return Err(Error::AmbiguousLayout(n)),
                }
            }
        };
        Ok(Self { bytes, layout })
    }

    /// The layout found.
    #[must_use]
    pub fn layout(&self) -> SectorLayout {
        self.layout
    }

    /// The number of sectors.
    #[must_use]
    pub fn blocks(&self) -> usize {
        self.bytes.len() / self.layout.mode().stride()
    }

    fn raw(&self, n: u32) -> Option<&'a [u8]> {
        let n = usize::try_from(n).ok()?;
        let stride = self.layout.mode().stride();
        self.bytes.get(n.checked_mul(stride)?..)?.get(..stride)
    }

    /// The 2048 data bytes of block `n`, if it is in the image. A Form 2
    /// sector gives the first 2048 of its 2324 bytes: the file system
    /// counts every sector as 2048 bytes.
    #[must_use]
    pub fn block(&self, n: u32) -> Option<&'a [u8]> {
        let s = self.raw(n)?;
        let at = self.layout.mode().user_offset();
        s.get(at..at + BLOCK)
    }

    /// Sector `n` decoded: address, subheader and the data of its form.
    ///
    /// # Errors
    ///
    /// The sector is outside the image, its address is not BCD, or the
    /// two copies of its subheader differ.
    pub fn sector(&self, n: u32) -> Result<SectorView<'a>> {
        let s = self.raw(n).ok_or(Error::SectorOutOfRange(n))?;
        let mode = self.layout.mode();
        let msf = if self.layout == SectorLayout::Raw2352 {
            Some(
                Msf::from_bcd([s[12], s[13], s[14]])
                    .map_err(|_| Error::BadSector(n, "address is not BCD"))?,
            )
        } else {
            None
        };
        let subheader = match mode.subheader_offset() {
            Some(at) => {
                let raw: [u8; 8] = s[at..at + 8].try_into().expect("eight bytes");
                Some(
                    Subheader::from_bytes(&raw)
                        .map_err(|_| Error::BadSector(n, "subheader copies differ"))?,
                )
            }
            None => None,
        };
        let data = cdrom_xa::sector::extract_user_data(s, mode)
            .map_err(|_| Error::BadSector(n, "sync or mode byte"))?;
        Ok(SectorView {
            msf,
            subheader,
            data,
        })
    }

    /// Check every sector: header, subheader copies and, for raw sectors,
    /// the error detection code. An all-zero Form 2 code is accepted.
    #[must_use]
    pub fn verify(&self) -> Verify {
        let mut v = Verify::default();
        for n in 0..self.blocks() {
            let n32 = n as u32;
            v.sectors += 1;
            let mut bad = false;
            match self.sector(n32) {
                Err(_) => {
                    v.bad_headers += 1;
                    bad = true;
                }
                Ok(s) => {
                    let form2 = s.subheader.is_some_and(Subheader::is_form2);
                    v.form2 += usize::from(form2);
                    if s.msf.is_some_and(|m| m.to_lba() != n as i32) {
                        v.bad_headers += 1;
                        bad = true;
                    }
                    if self.layout == SectorLayout::Raw2352 {
                        let raw: &[u8; RAW_SECTOR_SIZE] = self
                            .raw(n32)
                            .and_then(|r| r.try_into().ok())
                            .expect("a raw sector");
                        let ok = if form2 {
                            verify_mode2_form2_edc_allow_zero(raw).is_ok()
                        } else {
                            verify_mode2_form1_edc_ecc(raw).is_ok()
                        };
                        if !ok {
                            v.bad_edc += 1;
                            bad = true;
                        }
                    }
                }
            }
            if bad && v.first_bad.is_none() {
                v.first_bad = Some(n32);
            }
        }
        v
    }
}
