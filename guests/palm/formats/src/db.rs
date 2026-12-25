//! A whole database: the header, the record list (`.pdb`, `.pqa`) or the
//! resource list (`.prc`), the app info and sort info blocks and the entry
//! data. Sizes are not stored in the file: each block runs to the start of
//! the next one, the last to the end of the file.

use std::fmt;

use crate::error::{Error, Result};
use crate::header::{self, Attributes, FourCc, HEADER_LEN, Header, be16, be32};

/// Length of one record list entry.
pub const RECORD_ENTRY_LEN: usize = 8;
/// Length of one resource list entry.
pub const RESOURCE_ENTRY_LEN: usize = 10;
/// The two placeholder bytes writers put after the list.
pub const PLACEHOLDER_LEN: usize = 2;

/// A record's attribute byte: four flags and the category.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub struct RecordAttributes(pub u8);

impl RecordAttributes {
    /// Deleted at the next HotSync.
    pub const DELETE: u8 = 0x80;
    /// Changed since the last HotSync.
    pub const DIRTY: u8 = 0x40;
    /// In use by an application.
    pub const BUSY: u8 = 0x20;
    /// Private.
    pub const SECRET: u8 = 0x10;

    /// Whether flag `bit` is set.
    #[must_use]
    pub fn has(self, bit: u8) -> bool {
        self.0 & bit != 0
    }

    /// The category, the low nibble (0 is Unfiled).
    #[must_use]
    pub fn category(self) -> u8 {
        self.0 & 0x0f
    }

    /// The names of the set flags.
    ///
    /// coverage: palm/attributes rec.delete rec.dirty rec.busy rec.secret rec.category
    #[must_use]
    pub fn names(self) -> Vec<&'static str> {
        [
            (Self::DELETE, "delete"),
            (Self::DIRTY, "dirty"),
            (Self::BUSY, "busy"),
            (Self::SECRET, "secret"),
        ]
        .iter()
        .filter(|(b, _)| self.has(*b))
        .map(|(_, n)| *n)
        .collect()
    }
}

/// One record of a record database.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Record {
    /// The attribute byte.
    pub attributes: RecordAttributes,
    /// The 24-bit unique id.
    pub unique_id: u32,
    /// The record's bytes.
    pub data: Vec<u8>,
}

/// One resource of a resource database.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Resource {
    /// The resource type.
    pub kind: FourCc,
    /// The resource id.
    pub id: u16,
    /// The resource's bytes.
    pub data: Vec<u8>,
}

/// The entries of a database: records or resources, by the resource flag.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Entries {
    /// A record database.
    Records(Vec<Record>),
    /// A resource database.
    Resources(Vec<Resource>),
}

impl Entries {
    /// The number of entries.
    #[must_use]
    pub fn len(&self) -> usize {
        match self {
            Entries::Records(r) => r.len(),
            Entries::Resources(r) => r.len(),
        }
    }

    /// Whether there are none.
    #[must_use]
    pub fn is_empty(&self) -> bool {
        self.len() == 0
    }
}

/// A block of the file, named in errors.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Region {
    /// The app info block.
    AppInfo,
    /// The sort info block.
    SortInfo,
    /// Record `n` of the list.
    Record(u16),
    /// Resource `n` of the list.
    Resource(u16),
}

impl fmt::Display for Region {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Region::AppInfo => write!(f, "app info"),
            Region::SortInfo => write!(f, "sort info"),
            Region::Record(n) => write!(f, "record {n}"),
            Region::Resource(n) => write!(f, "resource {n}"),
        }
    }
}

/// Where a block lies in the file.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Span {
    /// Its offset from the start of the file.
    pub offset: usize,
    /// Its length.
    pub len: usize,
}

/// Where everything lies in the file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Layout {
    /// The end of the list: the header plus the entries.
    pub list_end: usize,
    /// Bytes between the end of the list and the first block (usually the
    /// two placeholder bytes).
    pub gap: usize,
    /// The app info block, when its offset is not 0.
    pub app_info: Option<Span>,
    /// The sort info block, when its offset is not 0.
    pub sort_info: Option<Span>,
    /// Each entry's data, in list order.
    pub entries: Vec<Span>,
}

/// What a database is, from its type, creator and resource flag.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// A resource database of type `appl`: an application.
    Application,
    /// Type `libr`: a shared library.
    Library,
    /// Type `panl`: a preferences panel.
    Panel,
    /// Type `ovly`: a localisation overlay.
    Overlay,
    /// Any other resource database.
    Resources,
    /// Type `pqa ` with creator `clpr`: a web clipping.
    Pqa,
    /// Any other record database.
    Records,
}

impl Kind {
    /// A short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Kind::Application => "application",
            Kind::Library => "library",
            Kind::Panel => "panel",
            Kind::Overlay => "overlay",
            Kind::Resources => "resources",
            Kind::Pqa => "pqa",
            Kind::Records => "records",
        }
    }
}

/// The type of an application.
pub const APPL: FourCc = FourCc::new(b"appl");
/// The type of a shared library.
pub const LIBR: FourCc = FourCc::new(b"libr");
/// The type of a preferences panel.
pub const PANL: FourCc = FourCc::new(b"panl");
/// The type of an overlay.
pub const OVLY: FourCc = FourCc::new(b"ovly");
/// The type of a web clipping.
pub const PQA: FourCc = FourCc::new(b"pqa ");
/// The creator of a web clipping (the viewer).
pub const CLPR: FourCc = FourCc::new(b"clpr");

/// A parsed database.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Database {
    /// The header, without the layout fields.
    pub header: Header,
    /// The app info block.
    pub app_info: Option<Vec<u8>>,
    /// The sort info block.
    pub sort_info: Option<Vec<u8>>,
    /// The records or resources.
    pub entries: Entries,
}

struct Entry {
    region: Region,
    offset: u32,
    attributes: u8,
    unique_id: u32,
    kind: FourCc,
    id: u16,
}

/// The record or resource list after the header.
///
/// coverage: palm/formats list.record list.resource
fn list(b: &[u8], raw: &header::Raw) -> Result<(Vec<Entry>, usize)> {
    let resource = raw.header.attributes.has(Attributes::RESOURCE_DB);
    let size = if resource {
        RESOURCE_ENTRY_LEN
    } else {
        RECORD_ENTRY_LEN
    };
    let need = HEADER_LEN + usize::from(raw.count) * size;
    if need > b.len() {
        return Err(Error::ListTruncated {
            count: raw.count,
            need,
            len: b.len(),
        });
    }
    let entries = (0..raw.count)
        .map(|i| {
            let at = HEADER_LEN + usize::from(i) * size;
            if resource {
                Entry {
                    region: Region::Resource(i),
                    kind: FourCc([b[at], b[at + 1], b[at + 2], b[at + 3]]),
                    id: be16(b, at + 4),
                    offset: be32(b, at + 6),
                    attributes: 0,
                    unique_id: 0,
                }
            } else {
                Entry {
                    region: Region::Record(i),
                    offset: be32(b, at),
                    attributes: b[at + 4],
                    unique_id: u32::from_be_bytes([0, b[at + 5], b[at + 6], b[at + 7]]),
                    kind: FourCc::default(),
                    id: 0,
                }
            }
        })
        .collect();
    Ok((entries, need))
}

/// Each block's span: from its offset to the next block's, the last to the end.
///
/// coverage: palm/formats list.sizes list.placeholder appinfo.block sortinfo.block
fn spans(b: &[u8], starts: &[(Region, u32)], list_end: usize) -> Result<Vec<Span>> {
    let mut previous = 0u32;
    for &(region, offset) in starts {
        let o = offset as usize;
        if o < list_end {
            return Err(Error::InHeader { region, offset });
        }
        if o > b.len() {
            return Err(Error::OutOfRange {
                region,
                offset,
                len: b.len(),
            });
        }
        if offset < previous {
            return Err(Error::Overlap {
                region,
                offset,
                previous,
            });
        }
        previous = offset;
    }
    Ok(starts
        .iter()
        .enumerate()
        .map(|(i, &(_, o))| {
            let end = starts.get(i + 1).map_or(b.len(), |&(_, n)| n as usize);
            Span {
                offset: o as usize,
                len: end - o as usize,
            }
        })
        .collect())
}

impl Database {
    /// Where the header, list and blocks of `b` lie.
    ///
    /// # Errors
    ///
    /// The header is short or malformed, the list runs past the end, or a
    /// block starts in the header, past the end or before the block in
    /// front of it.
    pub fn layout(b: &[u8]) -> Result<Layout> {
        let raw = header::parse(b)?;
        let (entries, list_end) = list(b, &raw)?;
        Self::layout_of(b, &raw, &entries, list_end)
    }

    fn layout_of(
        b: &[u8],
        raw: &header::Raw,
        entries: &[Entry],
        list_end: usize,
    ) -> Result<Layout> {
        let mut starts = Vec::new();
        if raw.app_info != 0 {
            starts.push((Region::AppInfo, raw.app_info));
        }
        if raw.sort_info != 0 {
            starts.push((Region::SortInfo, raw.sort_info));
        }
        starts.extend(entries.iter().map(|e| (e.region, e.offset)));
        let s = spans(b, &starts, list_end)?;
        let mut it = s.into_iter();
        let app_info = (raw.app_info != 0).then(|| it.next()).flatten();
        let sort_info = (raw.sort_info != 0).then(|| it.next()).flatten();
        let entries: Vec<Span> = it.collect();
        let first = app_info
            .or(sort_info)
            .or(entries.first().copied())
            .map_or(b.len(), |s| s.offset);
        Ok(Layout {
            list_end,
            gap: first - list_end,
            app_info,
            sort_info,
            entries,
        })
    }

    /// Parse a whole database file.
    ///
    /// # Errors
    ///
    /// As [`Database::layout`].
    pub fn parse(b: &[u8]) -> Result<Database> {
        let raw = header::parse(b)?;
        let (list, list_end) = list(b, &raw)?;
        let layout = Self::layout_of(b, &raw, &list, list_end)?;
        let slice = |s: Span| b[s.offset..s.offset + s.len].to_vec();
        let resource = raw.header.attributes.has(Attributes::RESOURCE_DB);
        let entries = if resource {
            Entries::Resources(
                list.iter()
                    .zip(&layout.entries)
                    .map(|(e, s)| Resource {
                        kind: e.kind,
                        id: e.id,
                        data: slice(*s),
                    })
                    .collect(),
            )
        } else {
            Entries::Records(
                list.iter()
                    .zip(&layout.entries)
                    .map(|(e, s)| Record {
                        attributes: RecordAttributes(e.attributes),
                        unique_id: e.unique_id,
                        data: slice(*s),
                    })
                    .collect(),
            )
        };
        Ok(Database {
            header: raw.header,
            app_info: layout.app_info.map(slice),
            sort_info: layout.sort_info.map(slice),
            entries,
        })
    }

    /// What the database is.
    ///
    /// coverage: palm/formats kind.appl kind.libr kind.panl kind.ovly kind.pqa
    #[must_use]
    pub fn kind(&self) -> Kind {
        let h = &self.header;
        if h.attributes.has(Attributes::RESOURCE_DB) {
            match h.kind {
                APPL => Kind::Application,
                LIBR => Kind::Library,
                PANL => Kind::Panel,
                OVLY => Kind::Overlay,
                _ => Kind::Resources,
            }
        } else if h.kind == PQA && h.creator == CLPR {
            Kind::Pqa
        } else {
            Kind::Records
        }
    }

    /// The records, empty for a resource database.
    #[must_use]
    pub fn records(&self) -> &[Record] {
        match &self.entries {
            Entries::Records(r) => r,
            Entries::Resources(_) => &[],
        }
    }

    /// The resources, empty for a record database.
    #[must_use]
    pub fn resources(&self) -> &[Resource] {
        match &self.entries {
            Entries::Resources(r) => r,
            Entries::Records(_) => &[],
        }
    }

    /// The first resource of type `kind` and id `id`.
    #[must_use]
    pub fn resource(&self, kind: FourCc, id: u16) -> Option<&Resource> {
        self.resources()
            .iter()
            .find(|r| r.kind == kind && r.id == id)
    }
}
