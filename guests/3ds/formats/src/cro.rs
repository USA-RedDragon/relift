//! CRO and CRS dynamic modules: header, segments, exports, imports and
//! relocation patches, read from the unrelocated file form.
//!
//! Offsets in the header are file offsets. A segment offset packs the
//! segment index in its low 4 bits and the offset into that segment above.

use sha2::{Digest, Sha256};

use crate::bytes::{array_at, ascii, slice, u8_at, u16_at, u32_at};
use crate::error::{Error, Result};

/// Bytes of the four leading hashes.
pub const HASHES: usize = 0x80;
/// Bytes of the header after the hashes.
pub const HEADER_SIZE: usize = 0xB8;
const NONE: u32 = 0xFFFF_FFFF;

/// A segment index with an offset into it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SegOffset {
    /// The segment table index.
    pub segment: u8,
    /// The offset inside the segment.
    pub offset: u32,
}

impl SegOffset {
    /// Decode a packed word.
    pub fn decode(word: u32) -> Self {
        SegOffset {
            segment: (word & 15) as u8,
            offset: word >> 4,
        }
    }

    /// The packed word.
    pub fn encode(self) -> u32 {
        (self.offset << 4) | u32::from(self.segment)
    }
}

/// What a segment holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum SegmentKind {
    /// Executable code.
    Text,
    /// Read-only data.
    Rodata,
    /// Read-write data.
    Data,
    /// Zero-initialized data without file bytes.
    Bss,
    /// Any other value.
    Other(u32),
}

/// One segment table entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Segment {
    /// File offset, or the load offset for BSS.
    pub offset: u32,
    /// Size in bytes.
    pub size: u32,
    /// Kind.
    pub kind: SegmentKind,
}

/// A table location: offset and entry count.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Table {
    /// File offset.
    pub offset: u32,
    /// Entry count.
    pub count: u32,
}

/// The decoded header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// Whether the magic reads `FIXD` rather than `CRO0`.
    pub fixed: bool,
    /// Name offset.
    pub name_offset: u32,
    /// File size.
    pub file_size: u32,
    /// BSS size.
    pub bss_size: u32,
    /// Fixed size.
    pub fixed_size: u32,
    /// The control object export; `None` in a CRS.
    pub control_object: Option<SegOffset>,
    /// The OnLoad function.
    pub on_load: Option<SegOffset>,
    /// The OnExit function.
    pub on_exit: Option<SegOffset>,
    /// The OnUnresolved function.
    pub on_unresolved: Option<SegOffset>,
    /// Code offset and size.
    pub code: (u32, u32),
    /// Data offset and size.
    pub data: (u32, u32),
    /// Module name offset and size.
    pub module_name: (u32, u32),
    /// Segment table.
    pub segments: Table,
    /// Named exports.
    pub named_exports: Table,
    /// Indexed exports.
    pub indexed_exports: Table,
    /// Export strings offset and size.
    pub export_strings: (u32, u32),
    /// Export trie.
    pub export_trie: Table,
    /// Import modules.
    pub import_modules: Table,
    /// Import relocations.
    pub import_relocs: Table,
    /// Named imports.
    pub named_imports: Table,
    /// Indexed imports.
    pub indexed_imports: Table,
    /// Anonymous imports.
    pub anonymous_imports: Table,
    /// Import strings offset and size.
    pub import_strings: (u32, u32),
    /// Unknown relocation base parameters.
    pub unknown_params: Table,
    /// Internal relocations.
    pub internal_relocs: Table,
    /// Unknown relocations.
    pub unknown_relocs: Table,
}

/// An exported symbol.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Export {
    /// A symbol with a name.
    Named {
        /// The name.
        name: String,
        /// Where it is.
        at: SegOffset,
    },
    /// A symbol reached by its table index.
    Indexed {
        /// Table index.
        index: u32,
        /// Where it is.
        at: SegOffset,
    },
}

/// What an import names.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ImportTarget {
    /// An export of the module by name.
    Named(String),
    /// An export of the module by index.
    Indexed(u32),
    /// An export of the module by address.
    Anonymous(SegOffset),
}

/// An import with the patches that resolve it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Import {
    /// What is imported.
    pub target: ImportTarget,
    /// The patches to write when it resolves.
    pub patches: Vec<Patch>,
}

/// An import module with its imports.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ImportModule {
    /// The module's name.
    pub name: String,
    /// Imports by index, then anonymous, in table order.
    pub imports: Vec<Import>,
}

/// A relocation patch.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Patch {
    /// Where the result is written.
    pub target: SegOffset,
    /// The relocation type.
    pub kind: RelocKind,
    /// For an internal relocation, the segment the value refers to.
    pub segment: u8,
    /// The addend.
    pub addend: i32,
}

/// An ARM relocation type.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum RelocKind {
    /// `R_ARM_NONE`.
    None,
    /// `R_ARM_ABS32`.
    Abs32,
    /// `R_ARM_REL32`.
    Rel32,
    /// `R_ARM_THM_PC22`.
    ThumbCall,
    /// `R_ARM_CALL`.
    Call,
    /// `R_ARM_JUMP24`.
    Jump24,
    /// `R_ARM_TARGET1`.
    Target1,
    /// `R_ARM_PREL31`.
    Prel31,
    /// A type the loader rejects.
    Other(u8),
}

impl RelocKind {
    /// Decode the type byte.
    pub fn from_byte(b: u8) -> Self {
        match b {
            0 => RelocKind::None,
            2 => RelocKind::Abs32,
            3 => RelocKind::Rel32,
            10 => RelocKind::ThumbCall,
            28 => RelocKind::Call,
            29 => RelocKind::Jump24,
            38 => RelocKind::Target1,
            42 => RelocKind::Prel31,
            other => RelocKind::Other(other),
        }
    }

    /// The type byte.
    pub fn byte(self) -> u8 {
        match self {
            RelocKind::None => 0,
            RelocKind::Abs32 => 2,
            RelocKind::Rel32 => 3,
            RelocKind::ThumbCall => 10,
            RelocKind::Call => 28,
            RelocKind::Jump24 => 29,
            RelocKind::Target1 => 38,
            RelocKind::Prel31 => 42,
            RelocKind::Other(b) => b,
        }
    }
}

/// A parsed CRO or CRS.
#[derive(Clone, Debug)]
pub struct Cro<'a> {
    bytes: &'a [u8],
    header: Header,
}

fn opt(word: u32) -> Option<SegOffset> {
    (word != NONE).then(|| SegOffset::decode(word))
}

impl<'a> Cro<'a> {
    /// Parse the header and check every table lies in the file.
    ///
    /// # Errors
    ///
    /// A wrong magic, a short file or a table outside the file.
    pub fn parse(bytes: &'a [u8]) -> Result<Self> {
        let magic = slice(bytes, "CRO magic", HASHES as u64, 4)?;
        let fixed = match magic {
            b"CRO0" => false,
            b"FIXD" => true,
            _ => return Err(Error::BadMagic("CRO")),
        };
        let w = |at: u64| u32_at(bytes, "CRO header", HASHES as u64 + at);
        let table = |at: u64| -> Result<Table> {
            Ok(Table {
                offset: w(at)?,
                count: w(at + 4)?,
            })
        };
        let header = Header {
            fixed,
            name_offset: w(4)?,
            file_size: w(0x10)?,
            bss_size: w(0x14)?,
            fixed_size: w(0x18)?,
            control_object: opt(w(0x20)?),
            on_load: opt(w(0x24)?),
            on_exit: opt(w(0x28)?),
            on_unresolved: opt(w(0x2C)?),
            code: (w(0x30)?, w(0x34)?),
            data: (w(0x38)?, w(0x3C)?),
            module_name: (w(0x40)?, w(0x44)?),
            segments: table(0x48)?,
            named_exports: table(0x50)?,
            indexed_exports: table(0x58)?,
            export_strings: (w(0x60)?, w(0x64)?),
            export_trie: table(0x68)?,
            import_modules: table(0x70)?,
            import_relocs: table(0x78)?,
            named_imports: table(0x80)?,
            indexed_imports: table(0x88)?,
            anonymous_imports: table(0x90)?,
            import_strings: (w(0x98)?, w(0x9C)?),
            unknown_params: table(0xA0)?,
            internal_relocs: table(0xA8)?,
            unknown_relocs: table(0xB0)?,
        };
        let me = Cro { bytes, header };
        me.check()?;
        Ok(me)
    }

    fn check(&self) -> Result<()> {
        let h = &self.header;
        let tables = [
            ("CRO segment table", h.segments, 12),
            ("CRO named exports", h.named_exports, 8),
            ("CRO indexed exports", h.indexed_exports, 4),
            ("CRO export trie", h.export_trie, 8),
            ("CRO import modules", h.import_modules, 20),
            ("CRO import relocations", h.import_relocs, 12),
            ("CRO named imports", h.named_imports, 8),
            ("CRO indexed imports", h.indexed_imports, 8),
            ("CRO anonymous imports", h.anonymous_imports, 8),
            ("CRO unknown parameters", h.unknown_params, 8),
            ("CRO internal relocations", h.internal_relocs, 12),
            ("CRO unknown relocations", h.unknown_relocs, 12),
        ];
        for (what, t, size) in tables {
            slice(
                self.bytes,
                what,
                u64::from(t.offset),
                u64::from(t.count) * size,
            )?;
        }
        for (what, (o, l)) in [
            ("CRO export strings", h.export_strings),
            ("CRO import strings", h.import_strings),
            ("CRO module name", h.module_name),
            ("CRO code", h.code),
        ] {
            slice(self.bytes, what, u64::from(o), u64::from(l))?;
        }
        Ok(())
    }

    /// The header.
    pub fn header(&self) -> &Header {
        &self.header
    }

    fn cstr(&self, what: &'static str, at: u32) -> Result<String> {
        let rest = self.bytes.get(at as usize..).ok_or(Error::Range {
            what,
            offset: u64::from(at),
            len: 1,
            file_len: self.bytes.len(),
        })?;
        Ok(ascii(rest))
    }

    /// The module name.
    ///
    /// # Errors
    ///
    /// The name offset lies outside the file.
    pub fn name(&self) -> Result<String> {
        self.cstr("CRO name", self.header.name_offset)
    }

    /// The segment table.
    ///
    /// # Errors
    ///
    /// The table lies outside the file.
    pub fn segments(&self) -> Result<Vec<Segment>> {
        let t = self.header.segments;
        (0..t.count)
            .map(|i| {
                let at = u64::from(t.offset) + 12 * u64::from(i);
                Ok(Segment {
                    offset: u32_at(self.bytes, "CRO segment", at)?,
                    size: u32_at(self.bytes, "CRO segment", at + 4)?,
                    kind: match u32_at(self.bytes, "CRO segment", at + 8)? {
                        0 => SegmentKind::Text,
                        1 => SegmentKind::Rodata,
                        2 => SegmentKind::Data,
                        3 => SegmentKind::Bss,
                        other => SegmentKind::Other(other),
                    },
                })
            })
            .collect()
    }

    /// The file bytes of segment `index`; empty for BSS.
    ///
    /// # Errors
    ///
    /// The index or range is outside the module.
    pub fn segment_bytes(&self, index: u8) -> Result<&'a [u8]> {
        let segs = self.segments()?;
        let s = segs
            .get(usize::from(index))
            .ok_or(Error::Malformed("CRO segment index is out of range"))?;
        if s.kind == SegmentKind::Bss {
            return Ok(&[]);
        }
        slice(
            self.bytes,
            "CRO segment data",
            u64::from(s.offset),
            u64::from(s.size),
        )
    }

    /// Every export: named, then indexed.
    ///
    /// # Errors
    ///
    /// A table or name lies outside the file.
    pub fn exports(&self) -> Result<Vec<Export>> {
        let mut out = Vec::new();
        let n = self.header.named_exports;
        for i in 0..n.count {
            let at = u64::from(n.offset) + 8 * u64::from(i);
            out.push(Export::Named {
                name: self.cstr("CRO export name", u32_at(self.bytes, "CRO export", at)?)?,
                at: SegOffset::decode(u32_at(self.bytes, "CRO export", at + 4)?),
            });
        }
        let x = self.header.indexed_exports;
        for i in 0..x.count {
            let at = u64::from(x.offset) + 4 * u64::from(i);
            out.push(Export::Indexed {
                index: i,
                at: SegOffset::decode(u32_at(self.bytes, "CRO export", at)?),
            });
        }
        Ok(out)
    }

    /// Finds an exact named export through the CRO export trie.
    ///
    /// # Errors
    /// A traversed child or named export is out of range, a name lacks a
    /// terminator within its table, or the query path loops.
    pub fn lookup_export(&self, name: &str) -> Result<Option<SegOffset>> {
        let t = self.header.export_trie;
        if t.count == 0 || name.is_empty() || name.as_bytes().contains(&0) {
            return Ok(None);
        }
        let node = |index: u16| {
            if u32::from(index) >= t.count {
                return Err(Error::Malformed("CRO export trie child is out of range"));
            }
            Ok(u64::from(t.offset) + 8 * u64::from(index))
        };
        let root = node(0)?;
        let mut child = u16_at(self.bytes, "CRO export trie", root + 2)?;
        let mut seen = std::collections::HashSet::from([0]);
        let requested = name.as_bytes();
        let index = loop {
            let id = child & 0x7FFF;
            let at = node(id)?;
            if child & 0x8000 != 0 {
                break u32::from(u16_at(self.bytes, "CRO export trie", at + 6)?);
            }
            if !seen.insert(id) {
                return Err(Error::Malformed("CRO export trie loops"));
            }
            let flags = u16_at(self.bytes, "CRO export trie", at)?;
            let bit =
                requested.get(usize::from(flags >> 3)).copied().unwrap_or(0) & (1 << (flags & 7));
            child = u16_at(
                self.bytes,
                "CRO export trie",
                at + if bit == 0 { 2 } else { 4 },
            )?;
        };
        let exports = self.header.named_exports;
        if index >= exports.count {
            return Err(Error::Malformed("CRO export trie export is out of range"));
        }
        let at = u64::from(exports.offset) + 8 * u64::from(index);
        let pointer = u32_at(self.bytes, "CRO export", at)?;
        let (start, len) = self.header.export_strings;
        let offset = pointer
            .checked_sub(start)
            .filter(|&offset| offset < len)
            .ok_or(Error::Malformed("CRO export name leaves its string table"))?;
        let tail = slice(
            self.bytes,
            "CRO export name",
            u64::from(pointer),
            u64::from(len - offset),
        )?;
        let end = tail
            .iter()
            .position(|&byte| byte == 0)
            .ok_or(Error::Malformed("CRO export name is not terminated"))?;
        if &tail[..end] != requested {
            return Ok(None);
        }
        Ok(Some(SegOffset::decode(u32_at(
            self.bytes,
            "CRO export",
            at + 4,
        )?)))
    }

    /// The patch list starting at file offset `head`, ending at the entry
    /// whose last flag is set.
    ///
    /// # Errors
    ///
    /// The list leaves the relocation table or never ends.
    pub fn patch_list(&self, head: u32) -> Result<Vec<Patch>> {
        let t = self.header.import_relocs;
        let end = u64::from(t.offset) + 12 * u64::from(t.count);
        let mut at = u64::from(head);
        let mut out = Vec::new();
        loop {
            if at < u64::from(t.offset) || at + 12 > end || (at - u64::from(t.offset)) % 12 != 0 {
                return Err(Error::Malformed(
                    "CRO patch list leaves the relocation table",
                ));
            }
            let (p, last) = self.patch_at(at)?;
            out.push(p);
            if last {
                return Ok(out);
            }
            at += 12;
            if out.len() > t.count as usize {
                return Err(Error::Malformed("CRO patch list does not end"));
            }
        }
    }

    fn patch_at(&self, at: u64) -> Result<(Patch, bool)> {
        let p = Patch {
            target: SegOffset::decode(u32_at(self.bytes, "CRO relocation", at)?),
            kind: RelocKind::from_byte(u8_at(self.bytes, "CRO relocation", at + 4)?),
            segment: 0,
            addend: u32_at(self.bytes, "CRO relocation", at + 8)? as i32,
        };
        let last = u8_at(self.bytes, "CRO relocation", at + 5)? != 0;
        Ok((p, last))
    }

    /// The internal relocations.
    ///
    /// # Errors
    ///
    /// The table lies outside the file.
    pub fn internal_relocs(&self) -> Result<Vec<Patch>> {
        let t = self.header.internal_relocs;
        (0..t.count)
            .map(|i| {
                let at = u64::from(t.offset) + 12 * u64::from(i);
                let mut p = self.patch_at(at)?.0;
                p.segment = u8_at(self.bytes, "CRO relocation", at + 5)?;
                Ok(p)
            })
            .collect()
    }

    /// The import modules with every import and its patches.
    ///
    /// # Errors
    ///
    /// A table, name or patch list is malformed.
    pub fn imports(&self) -> Result<Vec<ImportModule>> {
        let t = self.header.import_modules;
        let mut out = Vec::new();
        for i in 0..t.count {
            let at = u64::from(t.offset) + 20 * u64::from(i);
            let b = self.bytes;
            let name = self.cstr(
                "CRO import module name",
                u32_at(b, "CRO import module", at)?,
            )?;
            let idx_at = u32_at(b, "CRO import module", at + 4)?;
            let idx_n = u32_at(b, "CRO import module", at + 8)?;
            let anon_at = u32_at(b, "CRO import module", at + 12)?;
            let anon_n = u32_at(b, "CRO import module", at + 16)?;
            let mut imports = Vec::new();
            for k in 0..u64::from(idx_n) {
                let e = u64::from(idx_at) + 8 * k;
                let head = u32_at(b, "CRO indexed import", e + 4)?;
                imports.push(Import {
                    target: ImportTarget::Indexed(u32_at(b, "CRO indexed import", e)?),
                    patches: if head == 0 || head == NONE {
                        Vec::new()
                    } else {
                        self.patch_list(head)?
                    },
                });
            }
            for k in 0..u64::from(anon_n) {
                let e = u64::from(anon_at) + 8 * k;
                let head = u32_at(b, "CRO anonymous import", e + 4)?;
                imports.push(Import {
                    target: ImportTarget::Anonymous(SegOffset::decode(u32_at(
                        b,
                        "CRO anonymous import",
                        e,
                    )?)),
                    patches: if head == 0 || head == NONE {
                        Vec::new()
                    } else {
                        self.patch_list(head)?
                    },
                });
            }
            out.push(ImportModule { name, imports });
        }
        Ok(out)
    }

    /// The named imports with their patches.
    ///
    /// # Errors
    ///
    /// A table, name or patch list is malformed.
    pub fn named_imports(&self) -> Result<Vec<Import>> {
        let t = self.header.named_imports;
        (0..t.count)
            .map(|i| {
                let at = u64::from(t.offset) + 8 * u64::from(i);
                let name = self.cstr(
                    "CRO import name",
                    u32_at(self.bytes, "CRO named import", at)?,
                )?;
                let head = u32_at(self.bytes, "CRO named import", at + 4)?;
                Ok(Import {
                    target: ImportTarget::Named(name),
                    patches: if head == 0 || head == NONE {
                        Vec::new()
                    } else {
                        self.patch_list(head)?
                    },
                })
            })
            .collect()
    }

    /// Whether each of the four stored hashes matches the bytes it covers.
    ///
    /// # Errors
    ///
    /// A covered range lies outside the file.
    pub fn hash_checks(&self) -> Result<[bool; 4]> {
        let h = &self.header;
        let bounds = [
            (HASHES as u32, h.code.0),
            (h.code.0, h.module_name.0),
            (h.module_name.0, h.data.0),
            (h.data.0, h.data.0.wrapping_add(h.data.1)),
        ];
        let stored = self.hashes()?;
        let mut ok = [false; 4];
        for (i, (a, b)) in bounds.into_iter().enumerate() {
            let len = u64::from(b).saturating_sub(u64::from(a));
            let part = slice(self.bytes, "CRO hashed range", u64::from(a), len)?;
            ok[i] = <[u8; 32]>::from(Sha256::digest(part)) == stored[i];
        }
        Ok(ok)
    }

    /// The raw hash block before the magic.
    ///
    /// # Errors
    ///
    /// The file is shorter than the hash block.
    pub fn hashes(&self) -> Result<[[u8; 32]; 4]> {
        let mut out = [[0u8; 32]; 4];
        for (i, h) in out.iter_mut().enumerate() {
            *h = array_at(self.bytes, "CRO hashes", 32 * i as u64)?;
        }
        Ok(out)
    }
}
