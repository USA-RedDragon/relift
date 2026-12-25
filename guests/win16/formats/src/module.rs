//! A whole NE file: the header and every table it points at.

use crate::entry::{self, Entry};
use crate::error::{Error, Result};
use crate::header::{self, Header, NE_HEADER_LEN};
use crate::le16;
use crate::mz::{self, Mz};
use crate::names::{self, Name};
use crate::reloc::{self, RELOC_LEN, Reloc, Target};
use crate::resource::{self, ResourceTable};
use crate::segment::{self, SEGMENT_ENTRY_LEN, Segment, SegmentFlags};

/// An NE application, library, driver or font file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Module {
    /// The MZ stub's header fields.
    pub mz: Mz,
    /// The NE header.
    pub header: Header,
    /// The segments, numbered from 1.
    pub segments: Vec<Segment>,
    /// The resources.
    pub resources: ResourceTable,
    /// The resident names; the first is the module name.
    pub resident: Vec<Name>,
    /// The non-resident names; the first is the description.
    pub nonresident: Vec<Name>,
    /// Each module reference: an offset into `imported_names`.
    pub module_refs: Vec<u16>,
    /// The imported name table as stored.
    pub imported_names: Vec<u8>,
    /// The entry points, by ordinal.
    pub entries: Vec<Entry>,
}

fn slice<'a>(b: &'a [u8], start: usize, end: usize, what: &'static str) -> Result<&'a [u8]> {
    b.get(start..end).ok_or(Error::Truncated(what))
}

impl Module {
    /// Read a file.
    pub fn parse(b: &[u8]) -> Result<Module> {
        let mz = mz::parse(b)?;
        let ne = mz.new_header as usize;
        let header = header::parse(b, ne)?;
        let h = &header;
        let order = [
            (h.segment_table, "segment table"),
            (h.resource_table, "resource table"),
            (h.resident_names, "resident name table"),
            (h.module_refs, "module reference table"),
            (h.imported_names, "imported name table"),
            (h.entry_table, "entry table"),
        ];
        for w in order.windows(2) {
            if w[1].0 < w[0].0 {
                return Err(Error::TableOrder(w[1].1));
            }
        }
        if usize::from(h.segment_table) < NE_HEADER_LEN {
            return Err(Error::TableOrder("segment table"));
        }
        let at = |o: u16| ne + usize::from(o);
        let seg_end = at(h.segment_table) + usize::from(h.segment_count) * SEGMENT_ENTRY_LEN;
        if seg_end > at(h.resource_table) {
            return Err(Error::TableOrder("resource table"));
        }
        let seg_table = slice(b, at(h.segment_table), seg_end, "segment table")?;
        let shift = h.shift();
        let mut segments = Vec::with_capacity(usize::from(h.segment_count));
        for i in 0..usize::from(h.segment_count) {
            let number = (i + 1) as u16;
            let (sector, length, flags, min_alloc) =
                segment::entry(seg_table, i * SEGMENT_ENTRY_LEN);
            let mut s = Segment {
                sector,
                length,
                flags,
                min_alloc,
                data: Vec::new(),
                relocs: Vec::new(),
            };
            let start = (usize::from(sector)) << shift;
            let end = start + s.file_len();
            if sector != 0 {
                s.data = b
                    .get(start..end)
                    .ok_or(Error::SegmentOutOfRange(number))?
                    .to_vec();
            }
            if sector != 0 && flags.has(SegmentFlags::RELOCS) {
                let count = usize::from(le16(
                    b.get(end..end + 2).ok_or(Error::RelocsOutOfRange(number))?,
                    0,
                ));
                let recs = b
                    .get(end + 2..end + 2 + count * RELOC_LEN)
                    .ok_or(Error::RelocsOutOfRange(number))?;
                s.relocs = reloc::parse(recs, count, number)?;
            }
            segments.push(s);
        }
        let resources = if h.resource_table == h.resident_names {
            ResourceTable::default()
        } else {
            let t = slice(
                b,
                at(h.resource_table),
                at(h.resident_names),
                "resource table",
            )?;
            resource::parse(b, t)?
        };
        let resident = names::parse_names(
            slice(
                b,
                at(h.resident_names),
                at(h.module_refs),
                "resident name table",
            )?,
            "resident name table",
        )?;
        let refs_end = at(h.module_refs) + usize::from(h.module_ref_count) * 2;
        if refs_end > at(h.imported_names) {
            return Err(Error::TableOrder("imported name table"));
        }
        let refs = slice(b, at(h.module_refs), refs_end, "module reference table")?;
        let module_refs = (0..usize::from(h.module_ref_count))
            .map(|i| le16(refs, i * 2))
            .collect::<Vec<_>>();
        let imported_names = slice(
            b,
            at(h.imported_names),
            at(h.entry_table),
            "imported name table",
        )?
        .to_vec();
        for &o in &module_refs {
            names::imported(&imported_names, o)?;
        }
        let entries = entry::parse(slice(
            b,
            at(h.entry_table),
            at(h.entry_table) + usize::from(h.entry_table_len),
            "entry table",
        )?)?;
        let nonresident = if h.nonresident_len == 0 {
            Vec::new()
        } else {
            let start = h.nonresident_names as usize;
            names::parse_names(
                slice(
                    b,
                    start,
                    start + usize::from(h.nonresident_len),
                    "non-resident name table",
                )?,
                "non-resident name table",
            )?
        };
        Ok(Module {
            mz,
            header,
            segments,
            resources,
            resident,
            nonresident,
            module_refs,
            imported_names,
            entries,
        })
    }

    /// The module name: the first resident name.
    #[must_use]
    pub fn name(&self) -> Option<String> {
        self.resident.first().map(Name::text)
    }

    /// The description: the first non-resident name.
    #[must_use]
    pub fn description(&self) -> Option<String> {
        self.nonresident.first().map(Name::text)
    }

    /// The name of module reference `index` (from 1).
    #[must_use]
    pub fn module_ref(&self, index: u16) -> Option<String> {
        let o = *self.module_refs.get(usize::from(index).checked_sub(1)?)?;
        names::imported(&self.imported_names, o)
            .ok()
            .map(|n| String::from_utf8_lossy(&n).into_owned())
    }

    /// The module and function a relocation imports, as text: the module
    /// name and the ordinal or name.
    #[must_use]
    pub fn import_of(&self, r: &Reloc) -> Option<(String, String)> {
        match r.target {
            Target::ImportOrdinal { module, ordinal } => {
                Some((self.module_ref(module)?, format!("@{ordinal}")))
            }
            Target::ImportName { module, name } => {
                let n = names::imported(&self.imported_names, name).ok()?;
                Some((
                    self.module_ref(module)?,
                    String::from_utf8_lossy(&n).into_owned(),
                ))
            }
            _ => None,
        }
    }

    /// The entry with `ordinal`.
    #[must_use]
    pub fn entry(&self, ordinal: u16) -> Option<&Entry> {
        self.entries.iter().find(|e| e.ordinal == ordinal)
    }

    /// The ordinal an exported name has, from either name table.
    #[must_use]
    pub fn ordinal_of(&self, name: &str) -> Option<u16> {
        self.resident
            .iter()
            .skip(1)
            .chain(self.nonresident.iter().skip(1))
            .find(|n| n.name.eq_ignore_ascii_case(name.as_bytes()))
            .map(|n| n.ordinal)
    }
}
