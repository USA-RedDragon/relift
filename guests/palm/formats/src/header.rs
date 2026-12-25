//! The 78-byte database header, its attribute flags and four-character codes.

use std::fmt;

use crate::date::PalmDate;
use crate::error::{Error, Result};

/// Length of the header.
pub const HEADER_LEN: usize = 78;
/// Length of the name field.
pub const NAME_LEN: usize = 32;

/// A four-character code: a database type or creator, or a resource type.
#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Default)]
pub struct FourCc(pub [u8; 4]);

impl FourCc {
    /// The code of four ASCII characters.
    #[must_use]
    pub const fn new(b: &[u8; 4]) -> FourCc {
        FourCc(*b)
    }

    /// The code as a big-endian number.
    #[must_use]
    pub fn value(self) -> u32 {
        u32::from_be_bytes(self.0)
    }
}

impl fmt::Display for FourCc {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        if self.0.iter().all(|b| (0x20..0x7f).contains(b)) {
            for &b in &self.0 {
                write!(f, "{}", char::from(b))?;
            }
            Ok(())
        } else {
            write!(f, "{:#010x}", self.value())
        }
    }
}

impl fmt::Debug for FourCc {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "'{self}'")
    }
}

/// The database attribute flags (`dmHdrAttr*`).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub struct Attributes(pub u16);

impl Attributes {
    /// A resource database (`.prc`).
    pub const RESOURCE_DB: u16 = 0x0001;
    /// Read-only.
    pub const READ_ONLY: u16 = 0x0002;
    /// The app info block changed.
    pub const APP_INFO_DIRTY: u16 = 0x0004;
    /// Back up at the next HotSync.
    pub const BACKUP: u16 = 0x0008;
    /// A newer version may be installed over this one.
    pub const OK_TO_INSTALL_NEWER: u16 = 0x0010;
    /// Reset the device after installing.
    pub const RESET_AFTER_INSTALL: u16 = 0x0020;
    /// Not to be beamed or copied.
    pub const COPY_PREVENTION: u16 = 0x0040;
    /// A file stream database.
    pub const STREAM: u16 = 0x0080;
    /// Hidden from the launcher.
    pub const HIDDEN: u16 = 0x0100;
    /// A data database the launcher can open with its creator.
    pub const LAUNCHABLE_DATA: u16 = 0x0200;
    /// Deleted when closed.
    pub const RECYCLABLE: u16 = 0x0400;
    /// Beamed together with its application.
    pub const BUNDLE: u16 = 0x0800;
    /// Open; cleared when the file is installed.
    pub const OPEN: u16 = 0x8000;

    /// Every named flag, in bit order.
    ///
    /// coverage: palm/attributes db.resource db.read-only db.app-info-dirty db.backup db.ok-to-install-newer db.reset-after-install db.copy-prevention db.stream db.hidden db.launchable-data db.recyclable db.bundle db.open
    pub const NAMED: [(u16, &'static str); 13] = [
        (Self::RESOURCE_DB, "resource"),
        (Self::READ_ONLY, "read-only"),
        (Self::APP_INFO_DIRTY, "app-info-dirty"),
        (Self::BACKUP, "backup"),
        (Self::OK_TO_INSTALL_NEWER, "ok-to-install-newer"),
        (Self::RESET_AFTER_INSTALL, "reset-after-install"),
        (Self::COPY_PREVENTION, "copy-prevention"),
        (Self::STREAM, "stream"),
        (Self::HIDDEN, "hidden"),
        (Self::LAUNCHABLE_DATA, "launchable-data"),
        (Self::RECYCLABLE, "recyclable"),
        (Self::BUNDLE, "bundle"),
        (Self::OPEN, "open"),
    ];

    /// Whether flag `bit` is set.
    #[must_use]
    pub fn has(self, bit: u16) -> bool {
        self.0 & bit != 0
    }

    /// The names of the set flags, in bit order.
    #[must_use]
    pub fn names(self) -> Vec<&'static str> {
        Self::NAMED
            .iter()
            .filter(|(b, _)| self.has(*b))
            .map(|(_, n)| *n)
            .collect()
    }

    /// Set bits no flag names (0x1000, 0x2000, 0x4000).
    #[must_use]
    pub fn unknown(self) -> u16 {
        self.0 & !Self::NAMED.iter().fold(0, |a, (b, _)| a | b)
    }
}

/// The header fields that are not file layout. The app info and sort info
/// offsets and the entry count are layout: [`crate::Layout`] holds them, and
/// [`crate::synth`] writes them from the blocks.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// The name field as stored: NUL-terminated Latin-1, padded.
    pub name: [u8; NAME_LEN],
    /// The attribute flags.
    pub attributes: Attributes,
    /// The application-defined version.
    pub version: u16,
    /// When the database was created.
    pub created: PalmDate,
    /// When it was last changed.
    pub modified: PalmDate,
    /// When it was last backed up.
    pub backed_up: PalmDate,
    /// The modification number.
    pub modification_number: u32,
    /// The database type (`appl`, `libr`, `panl`, `ovly`, `pqa `, a data type).
    pub kind: FourCc,
    /// The creator code.
    pub creator: FourCc,
    /// The seed the OS uses for new record unique ids.
    pub unique_id_seed: u32,
}

impl Header {
    /// A header with `name`, cut to 31 bytes and NUL-padded, and every other
    /// field zero.
    #[must_use]
    pub fn named(name: &str, kind: FourCc, creator: FourCc) -> Header {
        let mut n = [0u8; NAME_LEN];
        for (d, c) in n.iter_mut().take(NAME_LEN - 1).zip(name.chars()) {
            *d = u8::try_from(u32::from(c)).unwrap_or(b'?');
        }
        Header {
            name: n,
            attributes: Attributes::default(),
            version: 0,
            created: PalmDate(0),
            modified: PalmDate(0),
            backed_up: PalmDate(0),
            modification_number: 0,
            kind,
            creator,
            unique_id_seed: 0,
        }
    }

    /// The name, decoded from Latin-1 up to the NUL.
    #[must_use]
    pub fn name_text(&self) -> String {
        latin1(&self.name)
    }
}

/// Bytes up to the first NUL, decoded as Latin-1.
#[must_use]
pub fn latin1(b: &[u8]) -> String {
    b.iter()
        .take_while(|&&c| c != 0)
        .map(|&c| char::from(c))
        .collect()
}

/// The raw fields of the header, layout included.
pub(crate) struct Raw {
    pub header: Header,
    pub app_info: u32,
    pub sort_info: u32,
    pub count: u16,
}

pub(crate) fn be16(b: &[u8], at: usize) -> u16 {
    u16::from_be_bytes([b[at], b[at + 1]])
}

pub(crate) fn be32(b: &[u8], at: usize) -> u32 {
    u32::from_be_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

fn four(b: &[u8], at: usize) -> FourCc {
    FourCc([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

/// Read the header fields; the name must hold a NUL and `nextRecordListID` be 0.
///
/// coverage: palm/formats header.name header.attributes header.version header.creation-date header.modification-date header.backup-date header.modification-number header.app-info header.sort-info header.type header.creator header.unique-id-seed header.next-record-list header.num-records
pub(crate) fn parse(b: &[u8]) -> Result<Raw> {
    if b.len() < HEADER_LEN {
        return Err(Error::TooShort(b.len()));
    }
    let mut name = [0u8; NAME_LEN];
    name.copy_from_slice(&b[..NAME_LEN]);
    if !name.contains(&0) {
        return Err(Error::NameNotTerminated);
    }
    let next = be32(b, 72);
    if next != 0 {
        return Err(Error::NextRecordList(next));
    }
    Ok(Raw {
        header: Header {
            name,
            attributes: Attributes(be16(b, 32)),
            version: be16(b, 34),
            created: PalmDate(be32(b, 36)),
            modified: PalmDate(be32(b, 40)),
            backed_up: PalmDate(be32(b, 44)),
            modification_number: be32(b, 48),
            kind: four(b, 60),
            creator: four(b, 64),
            unique_id_seed: be32(b, 68),
        },
        app_info: be32(b, 52),
        sort_info: be32(b, 56),
        count: be16(b, 76),
    })
}

pub(crate) fn write(
    out: &mut Vec<u8>,
    h: &Header,
    attributes: u16,
    app_info: u32,
    sort_info: u32,
    count: u16,
) {
    out.extend_from_slice(&h.name);
    out.extend_from_slice(&attributes.to_be_bytes());
    out.extend_from_slice(&h.version.to_be_bytes());
    out.extend_from_slice(&h.created.0.to_be_bytes());
    out.extend_from_slice(&h.modified.0.to_be_bytes());
    out.extend_from_slice(&h.backed_up.0.to_be_bytes());
    out.extend_from_slice(&h.modification_number.to_be_bytes());
    out.extend_from_slice(&app_info.to_be_bytes());
    out.extend_from_slice(&sort_info.to_be_bytes());
    out.extend_from_slice(&h.kind.0);
    out.extend_from_slice(&h.creator.0);
    out.extend_from_slice(&h.unique_id_seed.to_be_bytes());
    out.extend_from_slice(&0u32.to_be_bytes());
    out.extend_from_slice(&count.to_be_bytes());
}
