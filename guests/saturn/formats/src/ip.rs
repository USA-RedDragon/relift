//! The system area: the first 16 sectors of the first data track, which
//! hold the IP.BIN with its system ID header.
//!
//! The security code (`SYS_SEC.OBJ`) and the area code group are only
//! located here, by offset and size; their bytes are neither read into the
//! header nor compared.

use crate::disc::{SectorReader, USER};
use crate::error::{Error, Result};

/// Sectors in the system area.
pub const SYSTEM_SECTORS: usize = 16;
/// Bytes in the system area.
pub const SYSTEM_BYTES: usize = SYSTEM_SECTORS * USER;
/// The hardware id every Saturn disc starts with.
pub const HARDWARE_ID: &[u8; 16] = b"SEGA SEGASATURN ";
/// The size of the system ID header.
pub const HEADER_LEN: usize = 0x100;
/// Where the security code starts.
pub const SECURITY_OFFSET: usize = 0x100;
/// The size of the security code.
pub const SECURITY_SIZE: usize = 0xD00;
/// Where the area code group starts, right after the security code.
pub const AREA_CODE_OFFSET: usize = SECURITY_OFFSET + SECURITY_SIZE;
/// The smallest IP size.
pub const IP_SIZE_MIN: u32 = 0x1000;
/// The largest IP size.
pub const IP_SIZE_MAX: u32 = 0x8000;
/// The address the boot system loads the IP to.
pub const IP_LOAD_ADDRESS: u32 = 0x0600_2000;
/// The area symbols, in the order of the area code bits.
pub const AREA_SYMBOLS: &[u8; 8] = b"JTUBKAEL";

/// A located but unread span of the IP.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Span {
    /// The offset in the IP.
    pub offset: usize,
    /// The length in bytes.
    pub len: usize,
}

/// The system ID header of an IP.BIN.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// The maker id (`SEGA TP`, `SEGA ENTERPRISES`, a licensee code).
    pub maker_id: String,
    /// The product number.
    pub product_number: String,
    /// The version, `V1.000` style.
    pub version: String,
    /// The release date as written, `YYYYMMDD`.
    pub release_date: String,
    /// The device information, `CD-1/1` style.
    pub device_info: String,
    /// The area symbols present, as written.
    pub areas: String,
    /// The peripheral codes.
    pub peripherals: String,
    /// The title.
    pub title: String,
    /// The IP size in bytes.
    pub ip_size: u32,
    /// The master SH-2 stack address.
    pub stack_master: u32,
    /// The slave SH-2 stack address.
    pub stack_slave: u32,
    /// The address the 1st read file is loaded to; 0 loads none.
    pub first_read_address: u32,
    /// The 1st read size; the CD boot ignores it.
    pub first_read_size: u32,
}

fn be32(b: &[u8], at: usize) -> u32 {
    u32::from_be_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

fn text(b: &[u8]) -> Result<String> {
    if let Some(&c) = b.iter().find(|&&c| !(0x20..0x7F).contains(&c) && c != 0) {
        return Err(Error::BadField {
            field: "text field",
            reason: format!("byte {c:#04X} is not printable ASCII"),
        });
    }
    let s: String = b.iter().filter(|&&c| c != 0).map(|&c| c as char).collect();
    Ok(s.trim_end().to_owned())
}

fn in_ram(a: u32) -> bool {
    (0x0020_0000..0x0030_0000).contains(&a) || (0x0600_0000..0x0610_0000).contains(&a)
}

impl Header {
    /// Parse the system ID at the start of `ip`.
    ///
    /// # Errors
    ///
    /// The bytes are too few, do not start with [`HARDWARE_ID`], hold
    /// non-ASCII text, an area symbol outside `JTUBKAEL`, or an IP size
    /// outside `0x1000..=0x8000` or not a multiple of 4.
    pub fn parse(ip: &[u8]) -> Result<Header> {
        if ip.len() < HEADER_LEN {
            return Err(Error::Truncated {
                what: "the system ID",
                needed: HEADER_LEN,
                have: ip.len(),
            });
        }
        if &ip[..16] != HARDWARE_ID {
            return Err(Error::BadHardwareId(
                "not a Saturn disc: the system area does not start with `SEGA SEGASATURN `",
            ));
        }
        let areas = text(&ip[0x40..0x4A])?.replace(' ', "");
        if let Some(c) = areas.bytes().find(|c| !AREA_SYMBOLS.contains(c)) {
            return Err(Error::BadField {
                field: "area symbols",
                reason: format!("`{}` is not one of J T U B K A E L", c as char),
            });
        }
        let ip_size = be32(ip, 0xE0);
        if !(IP_SIZE_MIN..=IP_SIZE_MAX).contains(&ip_size) || !ip_size.is_multiple_of(4) {
            return Err(Error::BadField {
                field: "IP size",
                reason: format!(
                    "{ip_size:#X} is not a multiple of 4 in {IP_SIZE_MIN:#X}..={IP_SIZE_MAX:#X}"
                ),
            });
        }
        Ok(Header {
            maker_id: text(&ip[0x10..0x20])?,
            product_number: text(&ip[0x20..0x2A])?,
            version: text(&ip[0x2A..0x30])?,
            release_date: text(&ip[0x30..0x38])?,
            device_info: text(&ip[0x38..0x40])?,
            areas,
            peripherals: text(&ip[0x50..0x60])?,
            title: text(&ip[0x60..0xD0])?,
            ip_size,
            stack_master: be32(ip, 0xE8),
            stack_slave: be32(ip, 0xEC),
            first_read_address: be32(ip, 0xF0),
            first_read_size: be32(ip, 0xF4),
        })
    }

    /// Read the system area from the first data track of `disc` and parse
    /// its header.
    ///
    /// # Errors
    ///
    /// There is no data track, a sector cannot be read, or the header is
    /// invalid.
    pub fn read(disc: &dyn SectorReader) -> Result<Header> {
        Header::parse(&system_area(disc)?)
    }

    /// The security code span; the bytes are not read.
    pub fn security_code(&self) -> Span {
        Span {
            offset: SECURITY_OFFSET,
            len: SECURITY_SIZE,
        }
    }

    /// The span from the area code group to the end of the IP. The
    /// application initial program follows the area codes inside it.
    pub fn area_code_group(&self) -> Span {
        let end = (self.ip_size as usize).max(AREA_CODE_OFFSET);
        Span {
            offset: AREA_CODE_OFFSET,
            len: end - AREA_CODE_OFFSET,
        }
    }

    /// The address of a byte of the IP once the boot system has loaded it.
    pub fn load_address(&self, offset: usize) -> u32 {
        IP_LOAD_ADDRESS + offset as u32
    }

    /// The area symbols as bits, bit 0 = `J`, in `JTUBKAEL` order.
    pub fn area_mask(&self) -> u8 {
        self.areas
            .bytes()
            .filter_map(|c| AREA_SYMBOLS.iter().position(|&s| s == c))
            .fold(0, |m, i| m | 1 << i)
    }

    /// Findings that do not stop an import: addresses outside work RAM, an
    /// unaligned stack, no area, an IP too small for the security code.
    pub fn warnings(&self) -> Vec<String> {
        let mut w = Vec::new();
        if self.first_read_address != 0 && !in_ram(self.first_read_address) {
            w.push(format!(
                "1st read address {:#010X} is not in work RAM",
                self.first_read_address
            ));
        }
        for (name, v) in [("master", self.stack_master), ("slave", self.stack_slave)] {
            if v != 0 && (v % 4 != 0 || !in_ram(v.wrapping_sub(1))) {
                w.push(format!(
                    "{name} stack {v:#010X} is unaligned or outside work RAM"
                ));
            }
        }
        if self.areas.is_empty() {
            w.push("no area symbol".to_owned());
        }
        if (self.ip_size as usize) < AREA_CODE_OFFSET {
            w.push("the IP is too small to hold the security code".to_owned());
        }
        w
    }
}

/// Read the 16 sectors of the system area from the first data track.
///
/// # Errors
///
/// There is no data track, or a sector cannot be read.
pub fn system_area(disc: &dyn SectorReader) -> Result<Vec<u8>> {
    let start = disc
        .tracks()
        .iter()
        .find(|t| t.kind.is_data())
        .ok_or_else(|| Error::Unsupported("the disc has no data track".to_owned()))?
        .start_lba;
    let mut out = vec![0u8; SYSTEM_BYTES];
    for (i, chunk) in out.as_chunks_mut::<USER>().0.iter_mut().enumerate() {
        let mut buf = [0u8; USER];
        disc.read_user(start + i as u32, &mut buf)?;
        *chunk = buf;
    }
    Ok(out)
}
