//! TIFL flash files: operating systems, applications, certificates, licenses.

use crate::check::{le16, le32, name, slice, sum16};
use crate::error::{Error, Result};

/// The signature of a TIFL header.
pub const SIG: &[u8; 8] = b"**TIFL**";
/// The length of a TIFL header.
pub const HEADER_LEN: usize = 78;

/// What the data of a header is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DataType {
    /// 0x23: an operating system.
    Os,
    /// 0x24: an application.
    App,
    /// 0x25: a certificate.
    Certificate,
    /// 0x3E: a license.
    License,
    /// Any other byte.
    Other(u8),
}

impl DataType {
    /// The type of a data type byte.
    #[must_use]
    pub fn of(b: u8) -> DataType {
        match b {
            0x23 => DataType::Os,
            0x24 => DataType::App,
            0x25 => DataType::Certificate,
            0x3E => DataType::License,
            o => DataType::Other(o),
        }
    }

    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            DataType::Os => "os",
            DataType::App => "app",
            DataType::Certificate => "certificate",
            DataType::License => "license",
            DataType::Other(_) => "other",
        }
    }
}

/// The device a header is for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Device {
    /// 0x73: TI-83 Plus and TI-84 Plus.
    Ti83p,
    /// 0x74: TI-73.
    Ti73,
    /// 0x98: TI-89 and TI-89 Titanium.
    Ti89,
    /// 0x88: TI-92 Plus and Voyage 200.
    Ti92p,
    /// Any other byte.
    Other(u8),
}

impl Device {
    /// The device of a device byte.
    #[must_use]
    pub fn of(b: u8) -> Device {
        match b {
            0x73 => Device::Ti83p,
            0x74 => Device::Ti73,
            0x98 => Device::Ti89,
            0x88 => Device::Ti92p,
            o => Device::Other(o),
        }
    }

    /// Whether the device is a 68k calculator.
    #[must_use]
    pub fn is_68k(self) -> bool {
        matches!(self, Device::Ti89 | Device::Ti92p)
    }

    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Device::Ti83p => "ti83p",
            Device::Ti73 => "ti73",
            Device::Ti89 => "ti89",
            Device::Ti92p => "ti92p",
            Device::Other(_) => "unknown",
        }
    }
}

/// One page of a Z80 flash image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Page {
    /// The flash page number from the TI page record.
    pub page: u16,
    /// The offset of the first byte inside the page window.
    pub offset: u16,
    /// The bytes.
    pub bytes: Vec<u8>,
}

/// The data of a header, decoded.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Payload {
    /// Intel-hex text decoded into pages (Z80 devices).
    Pages(Vec<Page>),
    /// Raw bytes (68k devices).
    Raw(Vec<u8>),
}

/// One TIFL header and its data.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// The revision, major then minor, as BCD bytes.
    pub revision: [u8; 2],
    /// The flags byte.
    pub flags: u8,
    /// The object type byte.
    pub object_type: u8,
    /// The date as `dd/mm/yyyy` when the four BCD bytes are valid.
    pub date: Option<String>,
    /// The name: the application name, `basecode` for an OS.
    pub name: String,
    /// The device.
    pub device: Device,
    /// The device byte.
    pub device_byte: u8,
    /// The data type.
    pub data_type: DataType,
    /// The hardware id (68k devices only).
    pub hardware_id: Option<u16>,
    /// The size field.
    pub size: u32,
    /// The decoded data.
    pub payload: Payload,
    /// The checksum after the data, when the file has one, and whether it matches.
    pub checksum: Option<(u16, bool)>,
}

impl Header {
    /// The total byte length of the decoded pages or raw data.
    #[must_use]
    pub fn data_len(&self) -> usize {
        match &self.payload {
            Payload::Pages(p) => p.iter().map(|x| x.bytes.len()).sum(),
            Payload::Raw(r) => r.len(),
        }
    }
}

/// A parsed flash file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FlashFile {
    /// The headers, in file order.
    pub headers: Vec<Header>,
}

fn bcd(b: u8) -> Option<u8> {
    (b >> 4 < 10 && b & 15 < 10).then(|| (b >> 4) * 10 + (b & 15))
}

fn date_of(d: &[u8]) -> Option<String> {
    Some(format!(
        "{:02}/{:02}/{:02}{:02}",
        bcd(d[0])?,
        bcd(d[1])?,
        bcd(d[2])?,
        bcd(d[3])?
    ))
}

/// Whether `bytes` starts a TIFL file.
#[must_use]
pub fn is_flash(bytes: &[u8]) -> bool {
    bytes.starts_with(SIG)
}

/// Parse a flash file.
///
/// # Errors
///
/// The signature is wrong, a header or its data is truncated, or the hex text
/// has a bad record.
pub fn parse(bytes: &[u8]) -> Result<FlashFile> {
    if bytes.is_empty() {
        return Err(Error::Empty);
    }
    if !is_flash(bytes) {
        return Err(Error::UnknownSignature);
    }
    let mut at = 0;
    let mut headers = Vec::new();
    while at < bytes.len() {
        let (h, next) = header(bytes, at)?;
        headers.push(h);
        at = next;
    }
    Ok(FlashFile { headers })
}

/// coverage: ticalc/formats flash.header flash.multi flash.checksum flash.device.ti83p flash.device.ti73 flash.device.ti89 flash.device.ti92p flash.type.os flash.type.app flash.type.cert flash.type.license flash.hwid
fn header(bytes: &[u8], at: usize) -> Result<(Header, usize)> {
    let h = slice(bytes, at, HEADER_LEN, "a flash header")?;
    if &h[..8] != SIG {
        return Err(Error::Malformed(
            "a flash header without the TIFL signature".into(),
        ));
    }
    let name_len = usize::from(h[16]).min(8);
    let device_byte = h[48];
    let device = Device::of(device_byte);
    let size = le32(h, 74, "the flash size")?;
    let data = slice(bytes, at + HEADER_LEN, size as usize, "the flash data")?;
    let payload = if device.is_68k() || DataType::of(h[49]) == DataType::License {
        Payload::Raw(data.to_vec())
    } else {
        Payload::Pages(hex_pages(data)?)
    };
    let mut next = at + HEADER_LEN + size as usize;
    let mut checksum = None;
    let rest = &bytes[next..];
    if !rest.is_empty() && !rest.starts_with(SIG) {
        if rest.len() == 2 || rest[2..].starts_with(SIG) {
            let stored = le16(rest, 0, "the flash checksum")?;
            checksum = Some((stored, stored == sum16(data)));
            next += 2;
        } else {
            return Err(Error::Malformed("bytes follow the flash data".into()));
        }
    }
    Ok((
        Header {
            revision: [h[8], h[9]],
            flags: h[10],
            object_type: h[11],
            date: date_of(&h[12..16]),
            name: name(&h[17..17 + name_len]),
            device,
            device_byte,
            data_type: DataType::of(h[49]),
            hardware_id: device
                .is_68k()
                .then(|| le16(h, 72, "the hardware id"))
                .transpose()?,
            size,
            payload,
            checksum,
        },
        next,
    ))
}

fn hex_byte(b: &[u8]) -> Option<u8> {
    let v = |c: u8| match c {
        b'0'..=b'9' => Some(c - b'0'),
        b'A'..=b'F' => Some(c - b'A' + 10),
        b'a'..=b'f' => Some(c - b'a' + 10),
        _ => None,
    };
    Some(v(*b.first()?)? << 4 | v(*b.get(1)?)?)
}

/// coverage: ticalc/formats flash.hex.data flash.hex.page flash.hex.end flash.hex.checksum
fn hex_pages(data: &[u8]) -> Result<Vec<Page>> {
    let mut pages: Vec<Page> = Vec::new();
    let mut page = 0u16;
    let mut ended = false;
    for (i, raw) in data.split(|c| *c == b'\n').enumerate() {
        let line = i + 1;
        let raw = raw.strip_suffix(b"\r").unwrap_or(raw);
        if raw.is_empty() {
            continue;
        }
        let rec = raw.strip_prefix(b":").ok_or(Error::BadHex { line })?;
        if rec.len() % 2 != 0 || rec.len() < 10 {
            return Err(Error::BadHex { line });
        }
        let b: Vec<u8> = rec
            .chunks(2)
            .map(hex_byte)
            .collect::<Option<_>>()
            .ok_or(Error::BadHex { line })?;
        let count = usize::from(b[0]);
        if b.len() != count + 5 {
            return Err(Error::BadHex { line });
        }
        let sum = b.iter().fold(0u8, |a, x| a.wrapping_add(*x));
        if sum != 0 {
            return Err(Error::BadRecord { line });
        }
        let addr = u16::from_be_bytes([b[1], b[2]]);
        match b[3] {
            0x00 => {
                let bytes = b[4..4 + count].to_vec();
                match pages.last_mut() {
                    Some(p)
                        if p.page == page
                            && usize::from(p.offset) + p.bytes.len() == usize::from(addr) =>
                    {
                        p.bytes.extend(bytes);
                    }
                    _ => pages.push(Page {
                        page,
                        offset: addr,
                        bytes,
                    }),
                }
            }
            0x01 => ended = true,
            0x02 if count == 2 => page = u16::from_be_bytes([b[4], b[5]]),
            _ => return Err(Error::BadHex { line }),
        }
        if ended {
            break;
        }
    }
    Ok(pages)
}
