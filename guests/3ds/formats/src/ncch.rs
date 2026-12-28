//! The NCCH container (CXI and CFA). Only decrypted images are read.

use sha2::{Digest, Sha256};

use crate::bytes::{array_at, ascii, slice, u16_at, u32_at, u64_at};
use crate::error::{Error, Result};
use crate::exefs::ExeFs;
use crate::exheader::{self, ExHeader};
use crate::ids::TitleId;
use crate::romfs::RomFs;

/// Bytes of the header, signature included.
pub const HEADER_SIZE: usize = 0x200;

/// The NCCH flag bytes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Flags(pub [u8; 8]);

impl Flags {
    /// The crypto method byte.
    pub fn crypto_method(self) -> u8 {
        self.0[3]
    }

    /// The platform: 1 CTR, 2 snake.
    pub fn platform(self) -> u8 {
        self.0[4]
    }

    /// The form type: 0 unassigned, 1 simple content, 2 executable without
    /// RomFS, 3 executable.
    pub fn form_type(self) -> u8 {
        self.0[5] & 3
    }

    /// The content type: 0 unspecified, 1 system update, 2 manual, 3
    /// download play child, 4 trial, 5 extended system update.
    pub fn content_type(self) -> u8 {
        self.0[5] >> 2
    }

    /// The size of a media unit.
    pub fn unit_size(self) -> u64 {
        0x200u64 << (self.0[6] & 31)
    }

    /// Whether the RomFS is not to be mounted.
    pub fn no_mount_romfs(self) -> bool {
        self.0[7] & 2 != 0
    }

    /// Whether the image is a CXI.
    pub fn is_executable(self) -> bool {
        self.form_type() >= 2
    }
}

/// An offset and size pair, in bytes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Region {
    /// Offset from the start of the NCCH.
    pub offset: u64,
    /// Size.
    pub size: u64,
}

/// The parsed header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// Content size in bytes.
    pub content_size: u64,
    /// Partition ID.
    pub partition_id: u64,
    /// Maker code.
    pub maker_code: String,
    /// Exact maker-code bytes from the header.
    pub maker_code_raw: [u8; 2],
    /// Version.
    pub version: u16,
    /// Program ID.
    pub program_id: TitleId,
    /// Logo region SHA-256.
    pub logo_hash: [u8; 32],
    /// Product code.
    pub product_code: String,
    /// Exact product-code bytes from the header, including any padding.
    pub product_code_raw: [u8; 16],
    /// Extended header SHA-256.
    pub exheader_hash: [u8; 32],
    /// Extended header size.
    pub exheader_size: u32,
    /// Flags.
    pub flags: Flags,
    /// The plain region.
    pub plain: Option<Region>,
    /// The logo region.
    pub logo: Option<Region>,
    /// The ExeFS.
    pub exefs: Option<Region>,
    /// Bytes the ExeFS hash covers.
    pub exefs_hash_size: u64,
    /// The RomFS.
    pub romfs: Option<Region>,
    /// Bytes the RomFS hash covers.
    pub romfs_hash_size: u64,
    /// ExeFS superblock SHA-256.
    pub exefs_hash: [u8; 32],
    /// RomFS superblock SHA-256.
    pub romfs_hash: [u8; 32],
}

/// Which stored hashes match, `None` when the region is absent.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Checks {
    /// Extended header hash.
    pub exheader: Option<bool>,
    /// Logo region hash.
    pub logo: Option<bool>,
    /// ExeFS superblock hash.
    pub exefs: Option<bool>,
    /// RomFS superblock hash.
    pub romfs: Option<bool>,
}

/// A parsed NCCH.
#[derive(Clone, Debug)]
pub struct Ncch<'a> {
    bytes: &'a [u8],
    header: Header,
}

fn region(bytes: &[u8], at: u64, unit: u64) -> Result<Option<Region>> {
    let offset = u64::from(u32_at(bytes, "NCCH header", at)?) * unit;
    let size = u64::from(u32_at(bytes, "NCCH header", at + 4)?) * unit;
    Ok((size != 0).then_some(Region { offset, size }))
}

fn printable(bytes: &[u8]) -> bool {
    bytes
        .iter()
        .take_while(|b| **b != 0)
        .all(|b| b.is_ascii_graphic() || *b == b' ')
}

impl<'a> Ncch<'a> {
    /// Parse a decrypted NCCH.
    ///
    /// # Errors
    ///
    /// [`Error::Encrypted`] when the NoCrypto flag is clear,
    /// [`Error::LooksEncrypted`] when it is set but a region reads as
    /// ciphertext, and the usual range errors otherwise.
    pub fn parse(bytes: &'a [u8]) -> Result<Self> {
        if slice(bytes, "NCCH magic", 0x100, 4)? != b"NCCH" {
            return Err(Error::BadMagic("NCCH"));
        }
        let flags = Flags(array_at(bytes, "NCCH flags", 0x188)?);
        if flags.0[7] & 4 == 0 {
            return Err(Error::Encrypted);
        }
        let unit = flags.unit_size();
        let maker_code_raw = array_at(bytes, "NCCH maker code", 0x110)?;
        let product_code_raw = array_at(bytes, "NCCH product code", 0x150)?;
        let header = Header {
            content_size: u64::from(u32_at(bytes, "NCCH header", 0x104)?) * unit,
            partition_id: u64_at(bytes, "NCCH header", 0x108)?,
            maker_code: ascii(&maker_code_raw),
            maker_code_raw,
            version: u16_at(bytes, "NCCH header", 0x112)?,
            program_id: TitleId(u64_at(bytes, "NCCH header", 0x118)?),
            logo_hash: array_at(bytes, "NCCH header", 0x130)?,
            product_code: ascii(&product_code_raw),
            product_code_raw,
            exheader_hash: array_at(bytes, "NCCH header", 0x160)?,
            exheader_size: u32_at(bytes, "NCCH header", 0x180)?,
            flags,
            plain: region(bytes, 0x190, unit)?,
            logo: region(bytes, 0x198, unit)?,
            exefs: region(bytes, 0x1A0, unit)?,
            exefs_hash_size: u64::from(u32_at(bytes, "NCCH header", 0x1A8)?) * unit,
            romfs: region(bytes, 0x1B0, unit)?,
            romfs_hash_size: u64::from(u32_at(bytes, "NCCH header", 0x1B8)?) * unit,
            exefs_hash: array_at(bytes, "NCCH header", 0x1C0)?,
            romfs_hash: array_at(bytes, "NCCH header", 0x1E0)?,
        };
        let n = Ncch { bytes, header };
        n.check_plaintext()?;
        Ok(n)
    }

    fn check_plaintext(&self) -> Result<()> {
        let h = &self.header;
        if h.exheader_size != 0 {
            let name = slice(self.bytes, "extended header", HEADER_SIZE as u64, 8)?;
            if !printable(name) {
                return Err(Error::LooksEncrypted("extended header"));
            }
        }
        if let Some(r) = h.exefs {
            let first = slice(self.bytes, "ExeFS header", r.offset, 8)?;
            if !printable(first) {
                return Err(Error::LooksEncrypted("ExeFS"));
            }
        }
        if let Some(r) = h.romfs {
            let magic = slice(self.bytes, "RomFS header", r.offset, 4)?;
            if magic != b"IVFC"
                && u32::from_le_bytes([magic[0], magic[1], magic[2], magic[3]]) != 0x28
            {
                return Err(Error::LooksEncrypted("RomFS"));
            }
        }
        Ok(())
    }

    /// The header.
    pub fn header(&self) -> &Header {
        &self.header
    }

    fn slice_of(&self, what: &'static str, r: Region) -> Result<&'a [u8]> {
        slice(self.bytes, what, r.offset, r.size)
    }

    /// The raw extended header bytes, when there are any.
    ///
    /// # Errors
    ///
    /// The region lies outside the image.
    pub fn exheader_bytes(&self) -> Result<Option<&'a [u8]>> {
        if self.header.exheader_size == 0 {
            return Ok(None);
        }
        let len = u64::from(self.header.exheader_size) * 2;
        let len = len.min(exheader::FULL_SIZE as u64);
        Ok(Some(slice(
            self.bytes,
            "extended header",
            HEADER_SIZE as u64,
            len,
        )?))
    }

    /// The parsed extended header, when there is one.
    ///
    /// # Errors
    ///
    /// The region lies outside the image or does not parse.
    pub fn exheader(&self) -> Result<Option<ExHeader>> {
        self.exheader_bytes()?.map(ExHeader::parse).transpose()
    }

    /// The plain region.
    ///
    /// # Errors
    ///
    /// The region lies outside the image.
    pub fn plain_region(&self) -> Result<Option<&'a [u8]>> {
        self.header
            .plain
            .map(|r| self.slice_of("plain region", r))
            .transpose()
    }

    /// The logo region.
    ///
    /// # Errors
    ///
    /// The region lies outside the image.
    pub fn logo(&self) -> Result<Option<&'a [u8]>> {
        self.header
            .logo
            .map(|r| self.slice_of("logo region", r))
            .transpose()
    }

    /// The ExeFS.
    ///
    /// # Errors
    ///
    /// The region lies outside the image or does not parse.
    pub fn exefs(&self) -> Result<Option<ExeFs<'a>>> {
        self.header
            .exefs
            .map(|r| ExeFs::parse(self.slice_of("ExeFS", r)?))
            .transpose()
    }

    /// The RomFS.
    ///
    /// # Errors
    ///
    /// The region lies outside the image or does not parse.
    pub fn romfs(&self) -> Result<Option<RomFs<'a>>> {
        self.header
            .romfs
            .map(|r| RomFs::parse(self.slice_of("RomFS", r)?))
            .transpose()
    }

    /// Compare the three RomFS digest layers when this NCCH contains an IVFC tree.
    ///
    /// # Errors
    /// A checksum table or hashed block lies outside the RomFS or has inconsistent bounds.
    pub fn romfs_checks(&self) -> Result<Option<[bool; 3]>> {
        self.header.romfs.map_or(Ok(None), |region| {
            crate::romfs::ivfc_checks(self.slice_of("RomFS", region)?)
        })
    }

    /// The `.code` of the ExeFS, decompressed when the extended header says
    /// it is compressed.
    ///
    /// # Errors
    ///
    /// There is no ExeFS or `.code`, or the stream does not decode.
    pub fn code(&self) -> Result<Vec<u8>> {
        let compressed = self
            .exheader()?
            .map(|e| e.system.compress_code)
            .unwrap_or(false);
        let fs = self.exefs()?.ok_or(Error::Malformed("NCCH has no ExeFS"))?;
        fs.code(compressed)
    }

    fn check_fs_hash(
        &self,
        label: &'static str,
        region: Option<Region>,
        size: u64,
        expected: [u8; 32],
    ) -> Result<Option<bool>> {
        if size == 0 {
            return Ok(None);
        }
        let region = region
            .filter(|r| size <= r.size)
            .ok_or(Error::Malformed(label))?;
        let covered = slice(self.bytes, label, region.offset, size)?;
        Ok(Some(<[u8; 32]>::from(Sha256::digest(covered)) == expected))
    }

    /// Compare each stored checksum independently. A zero span is not checked.
    pub fn region_checks(&self) -> [(&'static str, Result<Option<bool>>); 4] {
        let h = &self.header;
        let exheader = self.check_fs_hash(
            "extended header hash region",
            Some(Region {
                offset: HEADER_SIZE as u64,
                size: exheader::SIZE as u64,
            }),
            u64::from(h.exheader_size),
            h.exheader_hash,
        );
        let logo = self
            .logo()
            .map(|b| b.map(|bytes| <[u8; 32]>::from(Sha256::digest(bytes)) == h.logo_hash));
        let exefs = self.check_fs_hash(
            "ExeFS hash region",
            h.exefs,
            h.exefs_hash_size,
            h.exefs_hash,
        );
        let romfs = self.check_fs_hash(
            "RomFS hash region",
            h.romfs,
            h.romfs_hash_size,
            h.romfs_hash,
        );
        [
            ("extended header", exheader),
            ("logo", logo),
            ("ExeFS", exefs),
            ("RomFS", romfs),
        ]
    }

    /// Compare the stored SHA-256 values with the data.
    ///
    /// # Errors
    ///
    /// A declared hash span lies outside its region or the image.
    pub fn checks(&self) -> Result<Checks> {
        let [(_, exheader), (_, logo), (_, exefs), (_, romfs)] = self.region_checks();
        Ok(Checks {
            exheader: exheader?,
            logo: logo?,
            exefs: exefs?,
            romfs: romfs?,
        })
    }
}
