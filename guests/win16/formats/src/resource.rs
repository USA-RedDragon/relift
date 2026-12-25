//! The resource table: resource types, each with its resources' file
//! places, flags and ids, then the resource name strings.

use crate::error::{Error, Result};
use crate::le16;

/// A type or resource id: a number (stored with the high bit set) or a name.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum ResId {
    /// An integer id.
    Number(u16),
    /// A name, upper case as the resource compiler writes it.
    Name(Vec<u8>),
}

impl ResId {
    /// The id as text: the number in decimal, or the name.
    #[must_use]
    pub fn text(&self) -> String {
        match self {
            ResId::Number(n) => n.to_string(),
            ResId::Name(n) => String::from_utf8_lossy(n).into_owned(),
        }
    }
}

/// The predefined resource types of Windows 3.x.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ResourceType {
    /// 1: one cursor image.
    Cursor,
    /// 2: a device-independent bitmap.
    Bitmap,
    /// 3: one icon image.
    Icon,
    /// 4: a menu template.
    Menu,
    /// 5: a dialog box template.
    Dialog,
    /// 6: a block of 16 strings.
    String,
    /// 7: the font directory.
    FontDir,
    /// 8: a font.
    Font,
    /// 9: an accelerator table.
    Accelerator,
    /// 10: raw data.
    RcData,
    /// 12: a cursor directory.
    GroupCursor,
    /// 14: an icon directory.
    GroupIcon,
    /// 15: the Windows 3.0 name table.
    NameTable,
    /// 16: version information.
    Version,
}

impl ResourceType {
    /// The type of a numeric type id.
    ///
    /// coverage: win16/resources 1 2 3 4 5 6 7 8 9 10 12 14 15 16
    #[must_use]
    pub fn from_id(id: u16) -> Option<ResourceType> {
        Some(match id {
            1 => ResourceType::Cursor,
            2 => ResourceType::Bitmap,
            3 => ResourceType::Icon,
            4 => ResourceType::Menu,
            5 => ResourceType::Dialog,
            6 => ResourceType::String,
            7 => ResourceType::FontDir,
            8 => ResourceType::Font,
            9 => ResourceType::Accelerator,
            10 => ResourceType::RcData,
            12 => ResourceType::GroupCursor,
            14 => ResourceType::GroupIcon,
            15 => ResourceType::NameTable,
            16 => ResourceType::Version,
            _ => return None,
        })
    }
}

/// A resource's flags word.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ResourceFlags(pub u16);

impl ResourceFlags {
    /// May move in memory.
    pub const MOVEABLE: u16 = 0x0010;
    /// Shared (pure).
    pub const PURE: u16 = 0x0020;
    /// Loaded with the module.
    pub const PRELOAD: u16 = 0x0040;
    /// May be discarded.
    pub const DISCARDABLE: u16 = 0x1000;

    /// Whether every bit of `mask` is set.
    #[must_use]
    pub fn has(self, mask: u16) -> bool {
        self.0 & mask == mask
    }
}

/// One resource.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Resource {
    /// Its type.
    pub kind: ResId,
    /// Its id.
    pub id: ResId,
    /// Flags.
    pub flags: ResourceFlags,
    /// Its bytes.
    pub data: Vec<u8>,
}

impl Resource {
    /// The predefined type, when the type id is one.
    #[must_use]
    pub fn predefined(&self) -> Option<ResourceType> {
        match self.kind {
            ResId::Number(n) => ResourceType::from_id(n),
            ResId::Name(_) => None,
        }
    }
}

/// The table: its sector shift and every resource in table order.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ResourceTable {
    /// The shift of resource offsets and lengths.
    pub shift: u16,
    /// The resources.
    pub resources: Vec<Resource>,
}

impl ResourceTable {
    /// The first resource of type `kind` with id `id`.
    #[must_use]
    pub fn find(&self, kind: &ResId, id: &ResId) -> Option<&Resource> {
        self.resources
            .iter()
            .find(|r| &r.kind == kind && &r.id == id)
    }
}

fn id_at(table: &[u8], v: u16) -> Result<ResId> {
    if v & 0x8000 != 0 {
        return Ok(ResId::Number(v & 0x7fff));
    }
    let at = usize::from(v);
    let n = usize::from(*table.get(at).ok_or(Error::BadResource("name"))?);
    table
        .get(at + 1..at + 1 + n)
        .map(|s| ResId::Name(s.to_vec()))
        .ok_or(Error::BadResource("name"))
}

/// Read the table that starts at `table` (a slice from the table's start
/// to the next table) out of `file`.
///
/// coverage: win16/formats res.shift res.type-id res.count res.offset res.length res.flags res.id res.names res.moveable res.pure res.preload res.discardable
pub fn parse(file: &[u8], table: &[u8]) -> Result<ResourceTable> {
    if table.len() < 2 {
        return Ok(ResourceTable::default());
    }
    let shift = le16(table, 0);
    if shift > 24 {
        return Err(Error::BadResource("shift"));
    }
    let mut at = 2;
    let mut resources = Vec::new();
    loop {
        if at + 2 > table.len() {
            return Err(Error::BadResource("type"));
        }
        let type_id = le16(table, at);
        if type_id == 0 {
            break;
        }
        if at + 8 > table.len() {
            return Err(Error::BadResource("type"));
        }
        let kind = id_at(table, type_id)?;
        let count = usize::from(le16(table, at + 2));
        at += 8;
        for _ in 0..count {
            let e = table.get(at..at + 12).ok_or(Error::BadResource("entry"))?;
            let start = usize::from(le16(e, 0)) << shift;
            let len = usize::from(le16(e, 2)) << shift;
            let data = file
                .get(start..start + len)
                .ok_or(Error::BadResource("data"))?
                .to_vec();
            resources.push(Resource {
                kind: kind.clone(),
                id: id_at(table, le16(e, 6))?,
                flags: ResourceFlags(le16(e, 4)),
                data,
            });
            at += 12;
        }
    }
    Ok(ResourceTable { shift, resources })
}
