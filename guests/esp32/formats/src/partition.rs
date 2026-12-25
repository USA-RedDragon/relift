//! The partition table: 32-byte `esp_partition_info_t` entries, the
//! optional MD5 entry, and the end marker.

use md5::{Digest, Md5};

use crate::error::{Error, Result, cstr, u16le, u32le};

/// The flash offset of the partition table on the ESP32 by default.
pub const OFFSET: usize = 0x8000;
/// The magic of an entry.
pub const MAGIC: u16 = 0x50AA;
/// The magic of the MD5 entry.
pub const MAGIC_MD5: u16 = 0xEBEB;
/// The magic of the end marker.
pub const MAGIC_END: u16 = 0xFFFF;
/// Length of one entry.
pub const ENTRY_LEN: usize = 32;
/// Most bytes of entries the table may hold.
pub const MAX_LEN: usize = 0xC00;
/// Type of an app partition.
pub const TYPE_APP: u8 = 0x00;
/// Type of a data partition.
pub const TYPE_DATA: u8 = 0x01;
/// App subtype of the factory app.
pub const SUBTYPE_FACTORY: u8 = 0x00;
/// App subtype of OTA slot 0; slot n is this plus n.
pub const SUBTYPE_OTA_0: u8 = 0x10;
/// Data subtype of the otadata partition.
pub const SUBTYPE_DATA_OTA: u8 = 0x00;
/// The encrypted flag.
pub const FLAG_ENCRYPTED: u32 = 1;
/// The read-only flag.
pub const FLAG_READONLY: u32 = 2;

/// One partition.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Partition {
    /// The type byte.
    pub ptype: u8,
    /// The subtype byte.
    pub subtype: u8,
    /// The flash offset.
    pub offset: u32,
    /// The size in bytes.
    pub size: u32,
    /// The label.
    pub label: String,
    /// The flags word.
    pub flags: u32,
}

impl Partition {
    /// The type's name.
    #[must_use]
    pub fn type_name(&self) -> &'static str {
        match self.ptype {
            0x00 => "app",
            0x01 => "data",
            0x02 => "bootloader",
            0x03 => "partition_table",
            _ => "custom",
        }
    }

    /// The subtype's name, as `gen_esp32part.py` writes it.
    #[must_use]
    pub fn subtype_name(&self) -> String {
        let s = self.subtype;
        let fixed = match (self.ptype, s) {
            (0x00, 0x00) => "factory",
            (0x00, 0x20) => "test",
            (0x00, 0x10..=0x1F) => return format!("ota_{}", s - SUBTYPE_OTA_0),
            (0x00, 0x30..=0x31) => return format!("tee_{}", s - 0x30),
            (0x01, 0x00) => "ota",
            (0x01, 0x01) => "phy",
            (0x01, 0x02) => "nvs",
            (0x01, 0x03) => "coredump",
            (0x01, 0x04) => "nvs_keys",
            (0x01, 0x05) => "efuse",
            (0x01, 0x06) => "undefined",
            (0x01, 0x80) => "esphttpd",
            (0x01, 0x81) => "fat",
            (0x01, 0x82) => "spiffs",
            (0x01, 0x83) => "littlefs",
            (0x01, 0x90) => "tee_ota",
            (0x02 | 0x03, 0x00) => "primary",
            (0x02 | 0x03, 0x01) => "ota",
            (0x02, 0x02) => "recovery",
            _ => return format!("0x{s:02x}"),
        };
        fixed.to_string()
    }

    /// The OTA slot of an `ota_N` app partition.
    #[must_use]
    pub fn ota_slot(&self) -> Option<u8> {
        (self.ptype == TYPE_APP && (0x10..=0x1F).contains(&self.subtype))
            .then(|| self.subtype - SUBTYPE_OTA_0)
    }

    /// Whether this is the factory app.
    #[must_use]
    pub fn is_factory(&self) -> bool {
        self.ptype == TYPE_APP && self.subtype == SUBTYPE_FACTORY
    }

    /// Whether this is the otadata partition.
    #[must_use]
    pub fn is_otadata(&self) -> bool {
        self.ptype == TYPE_DATA && self.subtype == SUBTYPE_DATA_OTA
    }

    /// Whether the encrypted flag is set.
    #[must_use]
    pub fn encrypted(&self) -> bool {
        self.flags & FLAG_ENCRYPTED != 0
    }
}

/// A parsed partition table.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Table {
    /// The partitions in table order.
    pub partitions: Vec<Partition>,
    /// Whether an MD5 entry was there (it matched).
    pub md5_checked: bool,
}

impl Table {
    /// Parse a table at the start of `d`, up to its end marker.
    ///
    /// # Errors
    ///
    /// An entry has neither magic, the MD5 entry does not match, or the end
    /// marker is missing in the first `0xC00` bytes.
    pub fn parse(d: &[u8]) -> Result<Table> {
        let mut partitions = Vec::new();
        let mut md5_checked = false;
        let mut at = 0;
        while at + ENTRY_LEN <= d.len().min(MAX_LEN) {
            let e = &d[at..at + ENTRY_LEN];
            match u16le(e, 0) {
                MAGIC => partitions.push(Partition {
                    ptype: e[2],
                    subtype: e[3],
                    offset: u32le(e, 4),
                    size: u32le(e, 8),
                    label: cstr(&e[12..28]),
                    flags: u32le(e, 28),
                }),
                MAGIC_MD5 => {
                    if Md5::digest(&d[..at]).as_slice() != &e[16..32] {
                        return Err(Error::BadPartitionMd5);
                    }
                    md5_checked = true;
                }
                MAGIC_END => {
                    return Ok(Table {
                        partitions,
                        md5_checked,
                    });
                }
                magic => {
                    return Err(Error::BadPartitionMagic {
                        index: at / ENTRY_LEN,
                        magic,
                    });
                }
            }
            at += ENTRY_LEN;
        }
        Err(Error::PartitionTableUnterminated)
    }

    /// The factory app.
    #[must_use]
    pub fn factory(&self) -> Option<&Partition> {
        self.partitions.iter().find(|p| p.is_factory())
    }

    /// The otadata partition.
    #[must_use]
    pub fn otadata(&self) -> Option<&Partition> {
        self.partitions.iter().find(|p| p.is_otadata())
    }

    /// The app partition of OTA slot `n`.
    #[must_use]
    pub fn ota(&self, n: u8) -> Option<&Partition> {
        self.partitions.iter().find(|p| p.ota_slot() == Some(n))
    }

    /// How many OTA app partitions there are.
    #[must_use]
    pub fn ota_count(&self) -> u32 {
        self.partitions
            .iter()
            .filter(|p| p.ota_slot().is_some())
            .count() as u32
    }
}
