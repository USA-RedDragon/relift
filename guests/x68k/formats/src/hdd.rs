//! Hard disk images: HDF (SASI, raw 256-byte sectors) and HDS (SCSI, with the
//! `X68SCSI1` header and the `X68K` partition table).
//!
//! Sources: the public layout of SxSI images as documented by the open
//! `scsitools` project and the layout Fuman68k reads (both MIT; facts only).
//! Records are 1024 bytes; partition numbers are in records.

use crate::error::{Error, Result};

/// Bytes of a record: the unit of the partition table.
pub const RECORD: usize = 1024;
const SCSI_SIGNATURE: &[u8] = b"X68SCSI1";
const TABLE_SIGNATURE: &[u8] = b"X68K";
const TABLE_AT: usize = 0x800;

/// The kind of hard disk image.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// SASI: raw sectors of 256 bytes with no header.
    Hdf,
    /// SCSI: `X68SCSI1` header, records of 1024 bytes.
    Hds,
}

impl Kind {
    /// The name used in reports.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Kind::Hdf => "hdf",
            Kind::Hds => "hds",
        }
    }
}

/// One entry of the partition table.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Partition {
    /// The name, up to 8 bytes, without trailing NULs.
    pub name: Vec<u8>,
    /// The status byte (the top byte of the start word).
    pub status: u8,
    /// First record.
    pub start: usize,
    /// Length in records.
    pub records: usize,
}

impl Partition {
    /// Whether the partition holds a Human68k file system.
    #[must_use]
    pub fn is_human68k(&self) -> bool {
        self.name == b"Human68k"
    }

    /// Byte offset of the partition in the image.
    #[must_use]
    pub fn offset(&self) -> usize {
        self.start * RECORD
    }

    /// Byte length of the partition.
    #[must_use]
    pub fn len(&self) -> usize {
        self.records * RECORD
    }

    /// Whether the partition has no records.
    #[must_use]
    pub fn is_empty(&self) -> bool {
        self.records == 0
    }
}

/// A hard disk image.
#[derive(Clone, Debug)]
pub struct HardDisk<'a> {
    /// SASI or SCSI.
    pub kind: Kind,
    /// Bytes per sector the device reports: 256 for SASI, 512 for SCSI.
    pub sector_size: usize,
    /// Capacity in sectors of `sector_size`.
    pub sectors: usize,
    /// The description string of an HDS header, raw bytes.
    pub description: Vec<u8>,
    /// The partitions of the table.
    pub partitions: Vec<Partition>,
    bytes: &'a [u8],
}

fn be32(b: &[u8], at: usize) -> usize {
    u32::from_be_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]]) as usize
}

impl<'a> HardDisk<'a> {
    /// Read an image: HDS when it starts with `X68SCSI1`, else HDF.
    ///
    /// # Errors
    ///
    /// The input is empty, truncated or its table is inconsistent.
    pub fn parse(bytes: &'a [u8]) -> Result<HardDisk<'a>> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        if bytes.starts_with(SCSI_SIGNATURE) {
            return parse_hds(bytes);
        }
        if !bytes.len().is_multiple_of(256) || bytes.len() < 256 {
            return Err(Error::Malformed(format!(
                "{} bytes is not a whole number of 256-byte sectors",
                bytes.len()
            )));
        }
        let table = bytes
            .get(TABLE_AT..)
            .filter(|t| t.starts_with(TABLE_SIGNATURE));
        let partitions = match table {
            Some(t) => parse_table(t, bytes.len())?,
            None => Vec::new(),
        };
        Ok(HardDisk {
            kind: Kind::Hdf,
            sector_size: 256,
            sectors: bytes.len() / 256,
            description: Vec::new(),
            partitions,
            bytes,
        })
    }

    /// The bytes of a partition.
    ///
    /// # Errors
    ///
    /// The partition lies outside the image.
    pub fn partition_bytes(&self, p: &Partition) -> Result<&'a [u8]> {
        self.bytes
            .get(p.offset()..p.offset() + p.len())
            .ok_or_else(|| Error::Unreadable(format!("partition {}", show(&p.name))))
    }

    /// The first partition that holds Human68k.
    #[must_use]
    pub fn first_human68k(&self) -> Option<&Partition> {
        self.partitions.iter().find(|p| p.is_human68k())
    }

    /// The first boot record, located after the SxSI header on HDS.
    #[must_use]
    pub fn boot_record(&self) -> Option<&'a [u8]> {
        let at = match self.kind {
            Kind::Hdf => 0,
            Kind::Hds => RECORD,
        };
        self.bytes.get(at..at + RECORD)
    }
}

fn show(name: &[u8]) -> String {
    name.iter().map(|&b| char::from(b)).collect()
}

fn parse_hds(bytes: &[u8]) -> Result<HardDisk<'_>> {
    if bytes.len() < 0x1000 {
        return Err(Error::Truncated("HDS header and partition table"));
    }
    let sector_size = usize::from(u16::from_be_bytes([bytes[8], bytes[9]]));
    if sector_size == 0 {
        return Err(Error::Malformed("HDS sector size is 0".into()));
    }
    let sectors_per_record = if &bytes[0x2A..0x2E] == b"SxSI" { 2 } else { 1 };
    let sectors = be32(bytes, 0x0A)
        .checked_add(1)
        .and_then(|count| count.checked_mul(sectors_per_record))
        .filter(|&count| count <= bytes.len() / sector_size)
        .ok_or_else(|| Error::Malformed("HDS capacity reaches past the end of the image".into()))?;
    let desc = &bytes[0x10..0x60];
    let end = desc.iter().position(|&b| b == 0).unwrap_or(desc.len());
    let table = &bytes[TABLE_AT..];
    if !table.starts_with(TABLE_SIGNATURE) {
        return Err(Error::Malformed("HDS has no X68K partition table".into()));
    }
    Ok(HardDisk {
        kind: Kind::Hds,
        sector_size,
        sectors,
        description: desc[..end].to_vec(),
        partitions: parse_table(table, bytes.len())?,
        bytes,
    })
}

fn parse_table(table: &[u8], image_len: usize) -> Result<Vec<Partition>> {
    let mut out = Vec::new();
    let mut at = 0x10;
    while at + 16 <= RECORD.min(table.len()) {
        let e = &table[at..at + 16];
        if e[0] == 0 {
            break;
        }
        let name_end = e[..8].iter().position(|&b| b == 0).unwrap_or(8);
        let start_word = be32(e, 8);
        let p = Partition {
            name: e[..name_end].to_vec(),
            status: u8::try_from(start_word >> 24).unwrap_or(0),
            start: start_word & 0x00FF_FFFF,
            records: be32(e, 12),
        };
        if p.offset() + p.len() > image_len {
            return Err(Error::Malformed(format!(
                "partition {} reaches past the end of the image",
                show(&p.name)
            )));
        }
        out.push(p);
        at += 16;
    }
    Ok(out)
}
