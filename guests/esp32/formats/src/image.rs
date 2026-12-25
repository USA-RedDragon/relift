//! The app and bootloader image: `esp_image_header_t`, the segments, the XOR
//! checksum, the optional appended SHA-256 and the `esp_app_desc_t`.

use sha2::{Digest, Sha256};

use crate::error::{Error, Result, cstr, need, u16le, u32le};

/// The first byte of every image.
pub const MAGIC: u8 = 0xE9;
/// Length of the image header.
pub const HEADER_LEN: usize = 24;
/// Length of a segment header.
pub const SEGMENT_HEADER_LEN: usize = 8;
/// Most segments an image may have.
pub const MAX_SEGMENTS: u8 = 16;
/// The seed of the XOR checksum.
pub const CHECKSUM_SEED: u8 = 0xEF;
/// The chip id of the original ESP32.
pub const CHIP_ESP32: u16 = 0;
/// The magic word of `esp_app_desc_t`.
pub const APP_DESC_MAGIC: u32 = 0xABCD_5432;
/// Length of `esp_app_desc_t`.
pub const APP_DESC_LEN: usize = 256;

/// What a segment's load address maps to on the ESP32.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SegClass {
    /// Flash-mapped code, `0x400D0000..0x40400000`.
    Irom,
    /// Flash-mapped read-only data, `0x3F400000..0x3F800000`.
    Drom,
    /// Internal instruction RAM, `0x40070000..0x400C0000`.
    Iram,
    /// Internal data RAM, `0x3FFAE000..0x40000000`.
    Dram,
    /// RTC fast memory, `0x3FF80000..0x3FF82000` and `0x400C0000..0x400C2000`.
    RtcFast,
    /// RTC slow memory, `0x50000000..0x50002000`.
    RtcSlow,
    /// Any other address, such as the padding segments at 0.
    Other,
}

impl SegClass {
    /// The class of load address `a`.
    #[must_use]
    pub fn of(a: u32) -> SegClass {
        match a {
            0x400D_0000..0x4040_0000 => SegClass::Irom,
            0x3F40_0000..0x3F80_0000 => SegClass::Drom,
            0x4007_0000..0x400C_0000 => SegClass::Iram,
            0x3FFA_E000..0x4000_0000 => SegClass::Dram,
            0x3FF8_0000..0x3FF8_2000 | 0x400C_0000..0x400C_2000 => SegClass::RtcFast,
            0x5000_0000..0x5000_2000 => SegClass::RtcSlow,
            _ => SegClass::Other,
        }
    }

    /// A short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            SegClass::Irom => "irom",
            SegClass::Drom => "drom",
            SegClass::Iram => "iram",
            SegClass::Dram => "dram",
            SegClass::RtcFast => "rtc-fast",
            SegClass::RtcSlow => "rtc-slow",
            SegClass::Other => "other",
        }
    }

    /// Whether the cache MMU maps the segment from flash.
    #[must_use]
    pub fn flash_mapped(self) -> bool {
        matches!(self, SegClass::Irom | SegClass::Drom)
    }
}

/// The decoded `esp_image_header_t`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// The segment count.
    pub segment_count: u8,
    /// The SPI flash mode (0 QIO, 1 QOUT, 2 DIO, 3 DOUT, 4 FAST_READ, 5 SLOW_READ).
    pub spi_mode: u8,
    /// The SPI flash clock divider code (low nibble of byte 3).
    pub spi_speed: u8,
    /// The flash size code (high nibble of byte 3): 0 is 1 MB, each step doubles.
    pub spi_size: u8,
    /// The entry address.
    pub entry_addr: u32,
    /// The WP pin, `0xEE` when disabled.
    pub wp_pin: u8,
    /// The drive settings of the SPI flash pins.
    pub spi_pin_drv: [u8; 3],
    /// The chip id: 0 is the ESP32.
    pub chip_id: u16,
    /// The minimal chip revision (old field).
    pub min_chip_rev: u8,
    /// The minimal chip revision, major * 100 + minor.
    pub min_chip_rev_full: u16,
    /// The maximal chip revision, major * 100 + minor.
    pub max_chip_rev_full: u16,
    /// The reserved bytes.
    pub reserved: [u8; 4],
    /// Whether a SHA-256 of the image follows the checksum.
    pub hash_appended: bool,
}

impl Header {
    /// Parse the 24-byte header.
    ///
    /// # Errors
    ///
    /// The data is shorter than the header, the magic is wrong or the
    /// segment count is over 16.
    pub fn parse(d: &[u8]) -> Result<Header> {
        need("image header", d, HEADER_LEN)?;
        if d[0] != MAGIC {
            return Err(Error::BadImageMagic(d[0]));
        }
        if d[1] > MAX_SEGMENTS {
            return Err(Error::TooManySegments(d[1]));
        }
        Ok(Header {
            segment_count: d[1],
            spi_mode: d[2],
            spi_speed: d[3] & 0xF,
            spi_size: d[3] >> 4,
            entry_addr: u32le(d, 4),
            wp_pin: d[8],
            spi_pin_drv: [d[9], d[10], d[11]],
            chip_id: u16le(d, 12),
            min_chip_rev: d[14],
            min_chip_rev_full: u16le(d, 15),
            max_chip_rev_full: u16le(d, 17),
            reserved: [d[19], d[20], d[21], d[22]],
            hash_appended: d[23] == 1,
        })
    }

    /// The SPI mode's name.
    #[must_use]
    pub fn spi_mode_name(&self) -> &'static str {
        match self.spi_mode {
            0 => "QIO",
            1 => "QOUT",
            2 => "DIO",
            3 => "DOUT",
            4 => "FAST_READ",
            5 => "SLOW_READ",
            _ => "unknown",
        }
    }

    /// The flash size the size code names, in bytes; `None` past 128 MB.
    #[must_use]
    pub fn flash_size(&self) -> Option<u64> {
        (self.spi_size < 8).then(|| (1u64 << 20) << self.spi_size)
    }
}

/// One segment of an image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Segment {
    /// The load address.
    pub load_addr: u32,
    /// The data length.
    pub len: u32,
    /// Offset of the data in the parsed bytes.
    pub data_offset: usize,
    /// Flash offset of the data: the image's base plus `data_offset`.
    pub flash_offset: u32,
    /// The memory the load address maps to.
    pub class: SegClass,
}

/// The decoded `esp_app_desc_t`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AppDesc {
    /// The secure version (anti-rollback).
    pub secure_version: u32,
    /// The app version.
    pub version: String,
    /// The project name.
    pub project_name: String,
    /// The compile time.
    pub time: String,
    /// The compile date.
    pub date: String,
    /// The IDF version.
    pub idf_ver: String,
    /// The SHA-256 of the app's ELF file.
    pub app_elf_sha256: [u8; 32],
}

impl AppDesc {
    /// Parse an `esp_app_desc_t` at the start of `d`; `None` without the magic.
    #[must_use]
    pub fn parse(d: &[u8]) -> Option<AppDesc> {
        if d.len() < 176 || u32le(d, 0) != APP_DESC_MAGIC {
            return None;
        }
        let mut app_elf_sha256 = [0; 32];
        app_elf_sha256.copy_from_slice(&d[144..176]);
        Some(AppDesc {
            secure_version: u32le(d, 4),
            version: cstr(&d[16..48]),
            project_name: cstr(&d[48..80]),
            time: cstr(&d[80..96]),
            date: cstr(&d[96..112]),
            idf_ver: cstr(&d[112..144]),
            app_elf_sha256,
        })
    }
}

/// A parsed image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Image {
    /// The header.
    pub header: Header,
    /// The segments in file order.
    pub segments: Vec<Segment>,
    /// The checksum byte, which matched.
    pub checksum: u8,
    /// Offset of the checksum byte.
    pub checksum_offset: usize,
    /// The appended SHA-256, which matched, when the header says one follows.
    pub sha256: Option<[u8; 32]>,
    /// Length of the image including the checksum and hash.
    pub len: usize,
    /// The app description in the first DROM segment.
    pub app_desc: Option<AppDesc>,
}

impl Image {
    /// Parse an image at the start of `d`, whose first byte sits at flash
    /// offset `base` (0 for a file on its own).
    ///
    /// # Errors
    ///
    /// The header is bad, a segment runs past the end, or the checksum or
    /// appended hash does not match.
    pub fn parse(d: &[u8], base: u32) -> Result<Image> {
        let header = Header::parse(d)?;
        let mut at = HEADER_LEN;
        let mut segments = Vec::with_capacity(header.segment_count.into());
        let mut sum = CHECKSUM_SEED;
        for _ in 0..header.segment_count {
            need("segment header", d, at + SEGMENT_HEADER_LEN)?;
            let load_addr = u32le(d, at);
            let len = u32le(d, at + 4);
            let data_offset = at + SEGMENT_HEADER_LEN;
            let end = data_offset.saturating_add(len as usize);
            need("segment data", d, end)?;
            sum = d[data_offset..end].iter().fold(sum, |a, &b| a ^ b);
            segments.push(Segment {
                load_addr,
                len,
                data_offset,
                flash_offset: base.wrapping_add(data_offset as u32),
                class: SegClass::of(load_addr),
            });
            at = end;
        }
        let checksum_offset = at | 0xF;
        need("checksum", d, checksum_offset + 1)?;
        let checksum = d[checksum_offset];
        if checksum != sum {
            return Err(Error::BadChecksum {
                stored: checksum,
                computed: sum,
            });
        }
        let mut len = checksum_offset + 1;
        let sha256 = if header.hash_appended {
            need("appended SHA-256", d, len + 32)?;
            let digest = Sha256::digest(&d[..len]);
            if digest.as_slice() != &d[len..len + 32] {
                return Err(Error::BadSha256);
            }
            let mut h = [0; 32];
            h.copy_from_slice(&d[len..len + 32]);
            len += 32;
            Some(h)
        } else {
            None
        };
        let app_desc = segments
            .iter()
            .find(|s| s.class == SegClass::Drom)
            .and_then(|s| AppDesc::parse(&d[s.data_offset..s.data_offset + s.len as usize]));
        Ok(Image {
            header,
            segments,
            checksum,
            checksum_offset,
            sha256,
            len,
            app_desc,
        })
    }

    /// Whether the image is an app: it has flash-mapped segments. A
    /// bootloader only loads into internal RAM.
    #[must_use]
    pub fn is_app(&self) -> bool {
        self.segments.iter().any(|s| s.class.flash_mapped())
    }

    /// The data of segment `i` out of the bytes the image was parsed from.
    #[must_use]
    pub fn segment_data<'a>(&self, d: &'a [u8], i: usize) -> &'a [u8] {
        let s = &self.segments[i];
        &d[s.data_offset..s.data_offset + s.len as usize]
    }
}
