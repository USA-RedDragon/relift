//! The loader section: the 56-byte loader header, the imported libraries
//! and symbols, the relocation headers and instruction area, the loader
//! string table, and the hashed export tables.

use crate::be;
use crate::error::{Error, Result};
use crate::pef::hash::{hash_index, hash_word};
use crate::pef::reloc;

/// The size of the loader header.
pub const HEADER_LEN: usize = 56;
/// The size of one imported library description.
pub const LIBRARY_LEN: usize = 24;
/// The size of one relocation header.
pub const RELOC_HEADER_LEN: usize = 12;
/// The size of one exported symbol entry.
pub const EXPORT_LEN: usize = 10;
/// The section number of an export whose value is an absolute address.
pub const SECTION_ABSOLUTE: i16 = -2;
/// The section number of an export that re-exports an import (by index).
pub const SECTION_REEXPORT: i16 = -3;

/// The loader header.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct LoaderHeader {
    /// `mainSection`, -1 for none.
    pub main_section: i32,
    /// `mainOffset`.
    pub main_offset: u32,
    /// `initSection`, -1 for none: holds the init routine's transition vector.
    pub init_section: i32,
    /// `initOffset`.
    pub init_offset: u32,
    /// `termSection`, -1 for none.
    pub term_section: i32,
    /// `termOffset`.
    pub term_offset: u32,
    /// `importedLibraryCount`.
    pub imported_library_count: u32,
    /// `totalImportedSymbolCount`.
    pub total_imported_symbol_count: u32,
    /// `relocSectionCount`.
    pub reloc_section_count: u32,
    /// `relocInstrOffset`: from the loader section's start.
    pub reloc_instr_offset: u32,
    /// `loaderStringsOffset`: from the loader section's start.
    pub loader_strings_offset: u32,
    /// `exportHashOffset`: from the loader section's start.
    pub export_hash_offset: u32,
    /// `exportHashTablePower`: the hash table has `2^power` slots.
    pub export_hash_table_power: u32,
    /// `exportedSymbolCount`.
    pub exported_symbol_count: u32,
}

/// An imported library description.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ImportedLibrary {
    /// The library's fragment name.
    pub name: String,
    /// `oldImpVersion`.
    pub old_imp_version: u32,
    /// `currentVersion`.
    pub current_version: u32,
    /// `importedSymbolCount`.
    pub symbol_count: u32,
    /// `firstImportedSymbol`: index into the imported symbol table.
    pub first_symbol: u32,
    /// Option 0x80: the library is initialized before the client.
    pub init_before: bool,
    /// Option 0x40: weak; a missing library resolves every symbol to 0.
    pub weak: bool,
}

/// A symbol class (exports and imports).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SymbolClass {
    /// 0: a code address.
    Code,
    /// 1: a data address.
    Data,
    /// 2: a transition vector (a procedure pointer).
    TVector,
    /// 3: a TOC symbol.
    Toc,
    /// 4: linker glue.
    Glue,
    /// Any other value.
    Other(u8),
}

impl SymbolClass {
    /// The class in the low four bits of `v`.
    pub fn from_byte(v: u8) -> SymbolClass {
        match v & 0x0F {
            0 => SymbolClass::Code,
            1 => SymbolClass::Data,
            2 => SymbolClass::TVector,
            3 => SymbolClass::Toc,
            4 => SymbolClass::Glue,
            v => SymbolClass::Other(v),
        }
    }

    /// The spec's name.
    pub fn name(self) -> &'static str {
        match self {
            SymbolClass::Code => "code",
            SymbolClass::Data => "data",
            SymbolClass::TVector => "tvector",
            SymbolClass::Toc => "toc",
            SymbolClass::Glue => "glue",
            SymbolClass::Other(_) => "unknown",
        }
    }
}

/// An imported symbol.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ImportedSymbol {
    /// Its class.
    pub class: SymbolClass,
    /// Flag 0x80 of the class byte: weak, may be missing at preparation.
    pub weak: bool,
    /// Its name.
    pub name: String,
}

/// A relocation header: where one section's relocation instructions are.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct RelocHeader {
    /// `sectionIndex`: the section the instructions relocate.
    pub section: u16,
    /// `relocCount`: 16-bit relocation blocks.
    pub reloc_count: u32,
    /// `firstRelocOffset`: from the start of the relocation area.
    pub first_reloc_offset: u32,
}

/// An exported symbol.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ExportedSymbol {
    /// Its name, as long as its hash word says.
    pub name: String,
    /// Its class.
    pub class: SymbolClass,
    /// `symbolValue`: an offset in `section`, an absolute address
    /// ([`SECTION_ABSOLUTE`]) or an import index ([`SECTION_REEXPORT`]).
    pub value: u32,
    /// `sectionIndex`.
    pub section: i16,
    /// Its key from the export key table.
    pub hash_word: u32,
}

/// One slot of the export hash table: a chain in the key and symbol tables.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct HashSlot {
    /// The number of symbols in the chain (14 bits).
    pub count: u32,
    /// The index of the chain's first symbol (18 bits).
    pub first: u32,
}

/// A parsed loader section. It keeps its own copy of the bytes so the
/// relocation instructions can be decoded on demand.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Loader {
    /// The loader header.
    pub header: LoaderHeader,
    /// The imported libraries.
    pub libraries: Vec<ImportedLibrary>,
    /// The imported symbol table; relocation import indexes point into it.
    pub imports: Vec<ImportedSymbol>,
    /// The relocation headers.
    pub reloc_headers: Vec<RelocHeader>,
    /// The export hash table.
    pub hash_slots: Vec<HashSlot>,
    /// The exported symbol table, in table order.
    pub exports: Vec<ExportedSymbol>,
    bytes: Vec<u8>,
}

impl Loader {
    /// Read the loader section `b`.
    ///
    /// # Errors
    ///
    /// A table or string lies outside the section, or a chain of the hash
    /// table points past the exported symbol table.
    pub fn parse(b: &[u8]) -> Result<Loader> {
        be::slice(b, 0, HEADER_LEN, "loader header")?;
        let r = |at: usize, what| be::u32(b, at, what);
        let header = LoaderHeader {
            main_section: r(0, "mainSection")? as i32,
            main_offset: r(4, "mainOffset")?,
            init_section: r(8, "initSection")? as i32,
            init_offset: r(12, "initOffset")?,
            term_section: r(16, "termSection")? as i32,
            term_offset: r(20, "termOffset")?,
            imported_library_count: r(24, "importedLibraryCount")?,
            total_imported_symbol_count: r(28, "totalImportedSymbolCount")?,
            reloc_section_count: r(32, "relocSectionCount")?,
            reloc_instr_offset: r(36, "relocInstrOffset")?,
            loader_strings_offset: r(40, "loaderStringsOffset")?,
            export_hash_offset: r(44, "exportHashOffset")?,
            export_hash_table_power: r(48, "exportHashTablePower")?,
            exported_symbol_count: r(52, "exportedSymbolCount")?,
        };
        let strings = header.loader_strings_offset as usize;
        let string = |off: usize, what| {
            strings
                .checked_add(off)
                .ok_or(Error::Truncated(what))
                .and_then(|at| be::cstr(b, at, what))
        };

        let nlib = header.imported_library_count as usize;
        let libs_at = HEADER_LEN;
        be::slice(
            b,
            libs_at,
            nlib.saturating_mul(LIBRARY_LEN),
            "imported libraries",
        )?;
        let mut libraries = Vec::with_capacity(nlib);
        for i in 0..nlib {
            let at = libs_at + i * LIBRARY_LEN;
            let options = b[at + 20];
            let lib = ImportedLibrary {
                name: string(r(at, "library nameOffset")? as usize, "library name")?,
                old_imp_version: r(at + 4, "oldImpVersion")?,
                current_version: r(at + 8, "currentVersion")?,
                symbol_count: r(at + 12, "importedSymbolCount")?,
                first_symbol: r(at + 16, "firstImportedSymbol")?,
                init_before: options & 0x80 != 0,
                weak: options & 0x40 != 0,
            };
            if u64::from(lib.first_symbol) + u64::from(lib.symbol_count)
                > u64::from(header.total_imported_symbol_count)
            {
                return Err(Error::Malformed(format!(
                    "library {i} names symbols past the imported symbol table"
                )));
            }
            libraries.push(lib);
        }

        let nsym = header.total_imported_symbol_count as usize;
        let syms_at = libs_at + nlib * LIBRARY_LEN;
        be::slice(b, syms_at, nsym.saturating_mul(4), "imported symbol table")?;
        let mut imports = Vec::with_capacity(nsym);
        for i in 0..nsym {
            let w = r(syms_at + i * 4, "imported symbol")?;
            let class = (w >> 24) as u8;
            imports.push(ImportedSymbol {
                class: SymbolClass::from_byte(class),
                weak: class & 0x80 != 0,
                name: string((w & 0x00FF_FFFF) as usize, "imported symbol name")?,
            });
        }

        let nrel = header.reloc_section_count as usize;
        let rels_at = syms_at + nsym * 4;
        be::slice(
            b,
            rels_at,
            nrel.saturating_mul(RELOC_HEADER_LEN),
            "relocation headers",
        )?;
        let mut reloc_headers = Vec::with_capacity(nrel);
        for i in 0..nrel {
            let at = rels_at + i * RELOC_HEADER_LEN;
            let h = RelocHeader {
                section: be::u16(b, at, "relocation sectionIndex")?,
                reloc_count: r(at + 4, "relocCount")?,
                first_reloc_offset: r(at + 8, "firstRelocOffset")?,
            };
            be::slice(
                b,
                (header.reloc_instr_offset as usize).saturating_add(h.first_reloc_offset as usize),
                (h.reloc_count as usize).saturating_mul(2),
                "relocation instructions",
            )?;
            reloc_headers.push(h);
        }

        let power = header.export_hash_table_power;
        if power > 24 {
            return Err(Error::Malformed(format!("export hash table power {power}")));
        }
        let nslot = 1usize << power;
        let nexp = header.exported_symbol_count as usize;
        let hash_at = header.export_hash_offset as usize;
        let keys_at = hash_at.saturating_add(nslot * 4);
        let exps_at = keys_at.saturating_add(nexp.saturating_mul(4));
        be::slice(b, hash_at, nslot * 4, "export hash table")?;
        be::slice(b, keys_at, nexp.saturating_mul(4), "export key table")?;
        be::slice(
            b,
            exps_at,
            nexp.saturating_mul(EXPORT_LEN),
            "exported symbol table",
        )?;
        let mut hash_slots = Vec::with_capacity(nslot);
        for i in 0..nslot {
            let w = r(hash_at + i * 4, "export hash slot")?;
            let slot = HashSlot {
                count: w >> 18,
                first: w & 0x3FFFF,
            };
            if slot.count > 0 && (slot.first as usize).saturating_add(slot.count as usize) > nexp {
                return Err(Error::Malformed(format!(
                    "export hash slot {i} points past the exported symbol table"
                )));
            }
            hash_slots.push(slot);
        }
        let mut exports = Vec::with_capacity(nexp);
        for i in 0..nexp {
            let key = r(keys_at + i * 4, "export key")?;
            let at = exps_at + i * EXPORT_LEN;
            let can = r(at, "classAndName")?;
            let len = (key >> 16) as usize;
            let name_at = strings.saturating_add((can & 0x00FF_FFFF) as usize);
            let name = be::text(be::slice(b, name_at, len, "exported symbol name")?);
            exports.push(ExportedSymbol {
                name,
                class: SymbolClass::from_byte((can >> 24) as u8),
                value: r(at + 4, "symbolValue")?,
                section: be::u16(b, at + 8, "export sectionIndex")? as i16,
                hash_word: key,
            });
        }
        Ok(Loader {
            header,
            libraries,
            imports,
            reloc_headers,
            hash_slots,
            exports,
            bytes: b.to_vec(),
        })
    }

    /// The raw relocation instructions of relocation header `i`.
    ///
    /// # Errors
    ///
    /// There is no header `i`.
    pub fn reloc_stream(&self, i: usize) -> Result<&[u8]> {
        let h = self
            .reloc_headers
            .get(i)
            .ok_or_else(|| Error::Malformed(format!("no relocation header {i}")))?;
        be::slice(
            &self.bytes,
            self.header.reloc_instr_offset as usize + h.first_reloc_offset as usize,
            h.reloc_count as usize * 2,
            "relocation instructions",
        )
    }

    /// The decoded relocation instructions of relocation header `i`.
    ///
    /// # Errors
    ///
    /// There is no header `i`, or an instruction is unknown or cut short.
    pub fn relocations(&self, i: usize) -> Result<Vec<reloc::Instr>> {
        reloc::decode(self.reloc_stream(i)?)
    }

    /// The library an import index belongs to.
    pub fn library_of(&self, import: usize) -> Option<usize> {
        self.libraries.iter().position(|l| {
            let first = l.first_symbol as usize;
            import >= first && import < first + l.symbol_count as usize
        })
    }

    /// Find an exported symbol by name through the hash table, as the Code
    /// Fragment Manager does: hash word, slot, then the slot's chain.
    pub fn lookup(&self, name: &str) -> Option<&ExportedSymbol> {
        let word = hash_word(name.as_bytes());
        let slot = self
            .hash_slots
            .get(hash_index(word, self.header.export_hash_table_power) as usize)?;
        let first = slot.first as usize;
        self.exports
            .get(first..first + slot.count as usize)?
            .iter()
            .find(|e| e.hash_word == word && e.name == name)
    }

    /// Whether every export sits in the chain of the slot its hash word
    /// selects.
    pub fn hash_consistent(&self) -> bool {
        self.exports.iter().enumerate().all(|(i, e)| {
            let s = hash_index(e.hash_word, self.header.export_hash_table_power) as usize;
            self.hash_slots.get(s).is_some_and(|slot| {
                i >= slot.first as usize && i < (slot.first + slot.count) as usize
            }) && hash_word(e.name.as_bytes()) == e.hash_word
        })
    }
}
