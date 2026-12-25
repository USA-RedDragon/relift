//! A raw flash dump: the second-stage bootloader at `0x1000`, the
//! partition table at `0x8000`, the app partitions and the app that boots.

use crate::error::{Error, Result, need};
use crate::image::{self, Image};
use crate::otadata::OtaData;
use crate::partition::{self, Table};

/// The flash offset of the second-stage bootloader on the ESP32.
pub const BOOTLOADER_OFFSET: usize = 0x1000;

/// Which app the bootloader starts, by the rules of
/// `bootloader_utility_get_selected_boot_partition`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Boot {
    /// The factory app: no otadata, no OTA apps, or both entries invalid.
    Factory,
    /// OTA slot `slot`, chosen by the entry of otadata sector `sector`.
    Ota {
        /// The OTA slot.
        slot: u32,
        /// The otadata sector whose entry won.
        sector: usize,
    },
    /// No factory app and blank otadata: OTA slot 0.
    FirstOta,
    /// No entry is valid and there is no factory app: the bootloader tries
    /// every app partition in order.
    Scan,
}

impl Boot {
    /// A short description.
    #[must_use]
    pub fn describe(self) -> String {
        match self {
            Boot::Factory => "factory".to_string(),
            Boot::Ota { slot, sector } => format!("ota_{slot} (otadata sector {sector})"),
            Boot::FirstOta => "ota_0 (no factory, blank otadata)".to_string(),
            Boot::Scan => "first loadable app (no valid otadata, no factory)".to_string(),
        }
    }
}

/// An app partition and what it holds.
#[derive(Debug, PartialEq, Eq)]
pub struct App {
    /// Index of the partition in the table.
    pub partition: usize,
    /// The image, `None` for an erased partition, or why it does not read.
    pub image: Option<Result<Image>>,
}

/// A parsed flash dump.
#[derive(Debug, PartialEq, Eq)]
pub struct Flash {
    /// The flash size in bytes.
    pub size: usize,
    /// The bootloader image, `None` when that area is erased.
    pub bootloader: Option<Image>,
    /// The partition table.
    pub table: Table,
    /// The otadata, when the table has a readable otadata partition.
    pub otadata: Option<OtaData>,
    /// The app partitions in table order.
    pub apps: Vec<App>,
    /// The boot choice.
    pub boot: Boot,
    /// Index into `apps` of the app that boots, when it reads.
    pub boot_app: Option<usize>,
}

fn erased(d: &[u8]) -> bool {
    d.iter().all(|&b| b == 0xFF)
}

fn region(d: &[u8], offset: u32, size: u32) -> Result<&[u8]> {
    let start = offset as usize;
    let end = start.saturating_add(size as usize);
    need("partition", d, end)?;
    Ok(&d[start..end])
}

/// Parse an image at the start of a region; erased is `None`, and data
/// without the magic is not a plain image.
fn image_at(d: &[u8], base: u32, what: &str) -> Option<Result<Image>> {
    match d.first() {
        None => None,
        Some(&image::MAGIC) => Some(Image::parse(d, base)),
        Some(_) if erased(&d[..d.len().min(4096)]) => None,
        Some(_) => Some(Err(Error::NotPlain(format!(
            "{what} at 0x{base:X} has no image magic"
        )))),
    }
}

impl Flash {
    /// Parse a whole flash dump.
    ///
    /// # Errors
    ///
    /// The dump is too short, the bootloader or partition table area holds
    /// data that is not a plain image or table (flash encryption), or the
    /// bootloader or table is malformed.
    pub fn parse(d: &[u8]) -> Result<Flash> {
        need("flash dump", d, partition::OFFSET + 0x1000)?;
        let bootloader = match image_at(
            &d[BOOTLOADER_OFFSET..partition::OFFSET],
            BOOTLOADER_OFFSET as u32,
            "bootloader",
        ) {
            None => None,
            Some(r) => Some(r?),
        };
        let pt = &d[partition::OFFSET..partition::OFFSET + 0x1000];
        if pt[..2] != partition::MAGIC.to_le_bytes() {
            return Err(Error::NotPlain(
                "no partition table magic at 0x8000".to_string(),
            ));
        }
        let table = Table::parse(pt)?;
        let otadata = table
            .otadata()
            .and_then(|p| region(d, p.offset, p.size).ok())
            .and_then(|r| OtaData::parse(r).ok());
        let mut apps = Vec::new();
        for (i, p) in table.partitions.iter().enumerate() {
            if p.ptype != partition::TYPE_APP {
                continue;
            }
            let image = match region(d, p.offset, p.size) {
                Ok(r) => image_at(r, p.offset, "app"),
                Err(e) => Some(Err(e)),
            };
            apps.push(App {
                partition: i,
                image,
            });
        }
        let boot = choose(&table, otadata.as_ref());
        let pick = |want: &dyn Fn(&partition::Partition) -> bool| {
            apps.iter().position(|a| {
                want(&table.partitions[a.partition]) && matches!(a.image, Some(Ok(_)))
            })
        };
        let boot_app = match boot {
            Boot::Factory => pick(&|p| p.is_factory()),
            Boot::Ota { slot, .. } => pick(&|p| p.ota_slot().map(u32::from) == Some(slot)),
            Boot::FirstOta => pick(&|p| p.ota_slot() == Some(0)),
            Boot::Scan => pick(&|_| true),
        };
        Ok(Flash {
            size: d.len(),
            bootloader,
            table,
            otadata,
            apps,
            boot,
            boot_app,
        })
    }

    /// The image that boots.
    #[must_use]
    pub fn boot_image(&self) -> Option<&Image> {
        match &self.apps[self.boot_app?].image {
            Some(Ok(i)) => Some(i),
            _ => None,
        }
    }
}

/// The bootloader's choice, without anti-rollback.
#[must_use]
pub fn choose(table: &Table, ota: Option<&OtaData>) -> Boot {
    let count = table.ota_count();
    let factory = table.factory().is_some();
    let Some(ota) = ota else {
        return if factory {
            Boot::Factory
        } else {
            Boot::FirstOta
        };
    };
    if ota.both_invalid() || count == 0 {
        return if factory {
            Boot::Factory
        } else {
            Boot::FirstOta
        };
    }
    match (ota.active(), ota.slot(count)) {
        (Some(sector), Some(slot)) => Boot::Ota { slot, sector },
        _ if factory => Boot::Factory,
        _ => Boot::Scan,
    }
}
