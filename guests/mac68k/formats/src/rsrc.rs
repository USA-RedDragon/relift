//! The resource fork: the map of types, signed ids, names and attributes
//! over the resource data, per Inside Macintosh I-128 and More Macintosh
//! Toolbox 1-121. Ids are signed 16-bit values and every attribute bit is
//! kept, including the compressed bit and the extended resource header.

use crate::error::{Error, Result};
use crate::util::{be16, be32, tag};

/// The signature that starts the header of a compressed resource's data.
pub const EXTENDED_MAGIC: u32 = 0xA89F_6572;

/// The attribute byte of a resource reference.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Attrs(pub u8);

impl Attrs {
    /// Bit 7, reserved by the system (`resSysRef`).
    pub fn sys_ref(self) -> bool {
        self.0 & 0x80 != 0
    }
    /// Load into the system heap (`resSysHeap`).
    pub fn sys_heap(self) -> bool {
        self.0 & 0x40 != 0
    }
    /// May be purged (`resPurgeable`).
    pub fn purgeable(self) -> bool {
        self.0 & 0x20 != 0
    }
    /// Locked in memory once loaded (`resLocked`).
    pub fn locked(self) -> bool {
        self.0 & 0x10 != 0
    }
    /// Write protected (`resProtected`).
    pub fn protected(self) -> bool {
        self.0 & 0x08 != 0
    }
    /// Loaded when the file opens (`resPreload`).
    pub fn preload(self) -> bool {
        self.0 & 0x04 != 0
    }
    /// Changed since it was read (`resChanged`).
    pub fn changed(self) -> bool {
        self.0 & 0x02 != 0
    }
    /// The data is stored compressed (`resCompressed`, bit 0).
    pub fn compressed(self) -> bool {
        self.0 & 0x01 != 0
    }

    /// The set attributes as short names, in bit order from bit 7.
    pub fn names(self) -> Vec<&'static str> {
        let table = [
            (self.sys_ref(), "sysRef"),
            (self.sys_heap(), "sysHeap"),
            (self.purgeable(), "purgeable"),
            (self.locked(), "locked"),
            (self.protected(), "protected"),
            (self.preload(), "preload"),
            (self.changed(), "changed"),
            (self.compressed(), "compressed"),
        ];
        table
            .iter()
            .filter(|(on, _)| *on)
            .map(|(_, n)| *n)
            .collect()
    }
}

/// The header that precedes the data of a compressed resource.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ExtendedHeader {
    /// The header length in bytes.
    pub header_len: u16,
    /// The header version: 8 or 9.
    pub version: u8,
    /// The header's attribute byte.
    pub flags: u8,
    /// The size of the data once decompressed.
    pub unpacked_len: u32,
    /// The `dcmp` resource id of a version 8 header.
    pub dcmp_id: Option<i16>,
}

/// One resource of a fork.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Resource {
    /// The four-character type.
    pub kind: [u8; 4],
    /// The signed id.
    pub id: i16,
    /// The name as Mac Roman bytes, if the resource has one.
    pub name: Option<Vec<u8>>,
    /// The attribute byte.
    pub attrs: Attrs,
    start: usize,
    len: usize,
}

impl Resource {
    /// The type as text.
    pub fn kind_str(&self) -> String {
        crate::util::code_str(self.kind)
    }

    /// The name as text.
    pub fn name_str(&self) -> Option<String> {
        self.name
            .as_ref()
            .map(|n| fs_mac::mac_roman::mac_roman_to_utf8(n))
    }

    /// The size of the stored data in bytes.
    pub fn len(&self) -> usize {
        self.len
    }

    /// Whether the stored data is empty.
    pub fn is_empty(&self) -> bool {
        self.len == 0
    }
}

/// A parsed resource fork over its bytes.
#[derive(Debug, Clone)]
pub struct Fork<'a> {
    bytes: &'a [u8],
    /// The map's attribute word (read only, changed, compact).
    pub map_attrs: u16,
    /// Every resource in the order of the map.
    pub resources: Vec<Resource>,
}

impl<'a> Fork<'a> {
    /// Parse the fork's header, map, type list, reference lists and names.
    ///
    /// # Errors
    ///
    /// The fork is empty, truncated or its offsets point outside it.
    pub fn parse(bytes: &'a [u8]) -> Result<Self> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        let data_off = be32(bytes, 0, "resource header")? as usize;
        let map_off = be32(bytes, 4, "resource header")? as usize;
        let data_len = be32(bytes, 8, "resource header")? as usize;
        let map_len = be32(bytes, 12, "resource header")? as usize;
        let data_end = data_off
            .checked_add(data_len)
            .filter(|e| *e <= bytes.len())
            .ok_or_else(|| Error::Malformed("resource data runs past the fork".into()))?;
        let map_end = map_off
            .checked_add(map_len)
            .filter(|e| *e <= bytes.len() && map_len >= 28)
            .ok_or_else(|| Error::Malformed("resource map runs past the fork".into()))?;
        if data_off < 16 || map_off < 16 || (data_off < map_end && map_off < data_end) {
            return Err(Error::Malformed("overlapping resource fork areas".into()));
        }
        let data = &bytes[data_off..data_end];
        let map = &bytes[map_off..map_end];
        let map_attrs = be16(map, 22, "resource map")?;
        let type_off = be16(map, 24, "resource map")? as usize;
        let name_off = be16(map, 26, "resource map")? as usize;
        let count = be16(map, type_off, "type list")?;
        let count = if count == u16::MAX {
            0
        } else {
            usize::from(count) + 1
        };
        let type_end = type_off + 2 + count * 8;
        if type_off < 28 || name_off < type_end || name_off > map.len() {
            return Err(Error::Malformed("invalid resource map list offsets".into()));
        }
        let mut lists = Vec::with_capacity(count);
        for t in 0..count {
            let e = type_off + 2 + t * 8;
            let kind = tag(map, e, "type list")?;
            let n = be16(map, e + 4, "type list")? as usize + 1;
            let start = type_off + be16(map, e + 6, "type list")? as usize;
            let end = start + n * 12;
            if start < type_end || end > name_off {
                return Err(Error::Malformed(
                    "invalid resource reference list range".into(),
                ));
            }
            lists.push((kind, start..end));
        }
        let mut ranges: Vec<_> = lists.iter().map(|(_, r)| r.clone()).collect();
        ranges.sort_unstable_by_key(|r| r.start);
        if ranges.windows(2).any(|pair| pair[0].end > pair[1].start) {
            return Err(Error::Malformed(
                "overlapping resource reference lists".into(),
            ));
        }
        let mut resources = Vec::new();
        for (kind, refs) in lists {
            for at in refs.step_by(12) {
                let id = be16(map, at, "reference list")? as i16;
                let nm = be16(map, at + 2, "reference list")?;
                let word = be32(map, at + 4, "reference list")?;
                let attrs = Attrs((word >> 24) as u8);
                let rel = (word & 0x00FF_FFFF) as usize;
                let name = if nm == 0xFFFF {
                    None
                } else {
                    let p = name_off + nm as usize;
                    let l = *map.get(p).ok_or(Error::Truncated("resource name"))? as usize;
                    Some(
                        map.get(p + 1..p + 1 + l)
                            .ok_or(Error::Truncated("resource name"))?
                            .to_vec(),
                    )
                };
                let len = be32(data, rel, "resource data")? as usize;
                let start = rel + 4;
                if start.checked_add(len).is_none_or(|e| e > data.len()) {
                    return Err(Error::Malformed(format!(
                        "resource {} {id} runs past the data area",
                        crate::util::code_str(kind)
                    )));
                }
                resources.push(Resource {
                    kind,
                    id,
                    name,
                    attrs,
                    start: data_off + start,
                    len,
                });
            }
        }
        Ok(Fork {
            bytes,
            map_attrs,
            resources,
        })
    }

    /// The types present with their counts, in map order.
    pub fn types(&self) -> Vec<([u8; 4], usize)> {
        let mut out: Vec<([u8; 4], usize)> = Vec::new();
        for r in &self.resources {
            match out.iter_mut().find(|(k, _)| *k == r.kind) {
                Some((_, n)) => *n += 1,
                None => out.push((r.kind, 1)),
            }
        }
        out
    }

    /// The resource of a type and id.
    pub fn get(&self, kind: &[u8; 4], id: i16) -> Option<&Resource> {
        self.resources
            .iter()
            .find(|r| &r.kind == kind && r.id == id)
    }

    /// The first resource of a type with this name (case-insensitive ASCII,
    /// as the Resource Manager compares).
    pub fn find_name(&self, kind: &[u8; 4], name: &str) -> Option<&Resource> {
        let want = fs_mac::mac_roman::utf8_to_mac_roman(name).ok()?;
        self.resources.iter().find(|r| {
            &r.kind == kind
                && r.name
                    .as_ref()
                    .is_some_and(|n| n.eq_ignore_ascii_case(&want))
        })
    }

    /// The stored bytes of a resource (compressed data stays compressed).
    pub fn data(&self, r: &Resource) -> &'a [u8] {
        &self.bytes[r.start..r.start + r.len]
    }

    /// The data of a type and id.
    pub fn data_of(&self, kind: &[u8; 4], id: i16) -> Option<&'a [u8]> {
        self.get(kind, id).map(|r| self.data(r))
    }

    /// The extended resource header of a compressed resource, if it has the
    /// signature.
    pub fn extended_header(&self, r: &Resource) -> Option<ExtendedHeader> {
        let d = self.data(r);
        if be32(d, 0, "").ok()? != EXTENDED_MAGIC {
            return None;
        }
        let header_len = be16(d, 4, "").ok()?;
        let version = *d.get(6)?;
        let flags = *d.get(7)?;
        let unpacked_len = be32(d, 8, "").ok()?;
        let dcmp_id = if version == 8 {
            be16(d, 14, "").ok().map(|v| v as i16)
        } else {
            None
        };
        Some(ExtendedHeader {
            header_len,
            version,
            flags,
            unpacked_len,
            dcmp_id,
        })
    }
}
