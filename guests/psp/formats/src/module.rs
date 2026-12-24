//! The module info and the export and import tables, found by NID.
//!
//! `sceModuleInfo` is 52 bytes: attributes (`u16`), version (minor, major
//! bytes), a 28-byte name field (27 characters and a terminator), the `gp`
//! value, then the export table bounds (`ent_top`, `ent_end`) and the import
//! stub table bounds (`stub_top`, `stub_end`). Its place: the section
//! `.rodata.sceModuleInfo` when the file has section headers, else the file
//! offset in the first program header's `p_paddr` (the PRX convention).
//!
//! A library entry (export) is `entLen` words: name pointer, version (`u16`),
//! attributes (`u16`), `entLen` (`u8`), variable count (`u8`), function count
//! (`u16`), entry table pointer. The table holds the function and then the
//! variable NIDs, followed by their values in the same order. A stub library
//! (import) is the same up to the count words, then the NID table pointer and
//! the stub table pointer (and a variable stub pointer when `entLen` is at
//! least 6). Each stub is two words (`jr ra` and a `nop` the loader turns
//! into a `syscall` or a jump), so the stub address of function `i` is the
//! stub table pointer plus `8 * i`.

use crate::bytes::{cstr, slice, u8_at, u16_at, u32_at};
use crate::elf::Elf;
use crate::error::{Error, Result};

const INFO_SIZE: usize = 52;

/// `sceModuleInfo`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ModuleInfo {
    /// Module attributes.
    pub attr: u16,
    /// Version as (minor, major).
    pub version: (u8, u8),
    /// Module name.
    pub name: String,
    /// The `gp` value.
    pub gp: u32,
    /// Start of the export table.
    pub ent_top: u32,
    /// End of the export table.
    pub ent_end: u32,
    /// Start of the import stub table.
    pub stub_top: u32,
    /// End of the import stub table.
    pub stub_end: u32,
}

/// One exported function or variable.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ExportEntry {
    /// The NID.
    pub nid: u32,
    /// The address (function) or the variable's address.
    pub value: u32,
}

/// An export library entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Export {
    /// Library name; `None` for the module's own unnamed entry.
    pub library: Option<String>,
    /// Library version.
    pub version: u16,
    /// Library attributes.
    pub attr: u16,
    /// Exported functions.
    pub funcs: Vec<ExportEntry>,
    /// Exported variables.
    pub vars: Vec<ExportEntry>,
}

/// One imported function and the address of its stub.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ImportStub {
    /// The NID.
    pub nid: u32,
    /// The address of the 8-byte stub the loader patches.
    pub stub: u32,
}

/// An import stub library.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Import {
    /// Library name.
    pub library: String,
    /// Library version.
    pub version: u16,
    /// Library attributes.
    pub attr: u16,
    /// Imported functions.
    pub funcs: Vec<ImportStub>,
    /// NIDs of imported variables.
    pub vars: Vec<u32>,
}

impl Elf<'_> {
    /// Reads `sceModuleInfo`.
    ///
    /// # Errors
    ///
    /// No module info can be located or it is cut short.
    pub fn module_info(&self) -> Result<ModuleInfo> {
        let raw = if let Some(sh) = self.section(".rodata.sceModuleInfo") {
            self.section_data(sh)
        } else {
            let at = self
                .phdrs
                .first()
                .map(|p| p.paddr as usize)
                .filter(|&o| o != 0)
                .ok_or(Error::Invalid(
                    "no module info section and no p_paddr offset",
                ))?;
            slice(self.bytes, at, INFO_SIZE, "module info")?
        };
        let raw = raw.get(..INFO_SIZE).ok_or(Error::TooShort("module info"))?;
        Ok(ModuleInfo {
            attr: u16_at(raw, 0, "module info")?,
            version: (u8_at(raw, 2, "module info")?, u8_at(raw, 3, "module info")?),
            name: cstr(&raw[4..32]),
            gp: u32_at(raw, 32, "module info")?,
            ent_top: u32_at(raw, 36, "module info")?,
            ent_end: u32_at(raw, 40, "module info")?,
            stub_top: u32_at(raw, 44, "module info")?,
            stub_end: u32_at(raw, 48, "module info")?,
        })
    }

    fn table(&self, top: u32, end: u32) -> Result<Vec<&[u8]>> {
        let mut out = Vec::new();
        let mut at = top;
        while at < end {
            let head = self
                .read_va(at, 12)
                .ok_or(Error::TooShort("library entry"))?;
            let words = usize::from(head[8]);
            if words < 4 {
                return Err(Error::Invalid("library entry shorter than four words"));
            }
            let ent = self
                .read_va(at, words * 4)
                .ok_or(Error::TooShort("library entry"))?;
            out.push(ent);
            at = at
                .checked_add(words as u32 * 4)
                .ok_or(Error::Invalid("library table wraps"))?;
        }
        Ok(out)
    }

    fn name_at(&self, ptr: u32) -> Option<String> {
        (ptr != 0).then(|| self.cstr_va(ptr)).flatten()
    }

    /// Reads the export library entries named by the module info.
    ///
    /// # Errors
    ///
    /// A table lies outside the image.
    pub fn exports(&self, info: &ModuleInfo) -> Result<Vec<Export>> {
        let mut out = Vec::new();
        for e in self.table(info.ent_top, info.ent_end)? {
            let name_ptr = u32_at(e, 0, "export entry")?;
            let vars = usize::from(u8_at(e, 9, "export entry")?);
            let funcs = usize::from(u16_at(e, 10, "export entry")?);
            let table = u32_at(e, 12, "export entry")?;
            let n = funcs + vars;
            let nids = self
                .read_va(table, n * 4)
                .ok_or(Error::TooShort("export NIDs"))?;
            let vals = self
                .read_va(table + (n * 4) as u32, n * 4)
                .ok_or(Error::TooShort("export values"))?;
            let item = |i: usize| -> Result<ExportEntry> {
                Ok(ExportEntry {
                    nid: u32_at(nids, i * 4, "export NIDs")?,
                    value: u32_at(vals, i * 4, "export values")?,
                })
            };
            out.push(Export {
                library: self.name_at(name_ptr),
                version: u16_at(e, 4, "export entry")?,
                attr: u16_at(e, 6, "export entry")?,
                funcs: (0..funcs).map(item).collect::<Result<_>>()?,
                vars: (funcs..n).map(item).collect::<Result<_>>()?,
            });
        }
        Ok(out)
    }

    /// Reads the import stub libraries named by the module info.
    ///
    /// # Errors
    ///
    /// A table lies outside the image.
    pub fn imports(&self, info: &ModuleInfo) -> Result<Vec<Import>> {
        let mut out = Vec::new();
        for e in self.table(info.stub_top, info.stub_end)? {
            let name_ptr = u32_at(e, 0, "import entry")?;
            let vars = usize::from(u8_at(e, 9, "import entry")?);
            let funcs = usize::from(u16_at(e, 10, "import entry")?);
            let nid_ptr = u32_at(e, 12, "import entry")?;
            let stub_ptr = u32_at(e, 16, "import entry")?;
            let n = funcs + vars;
            let nids = self
                .read_va(nid_ptr, n * 4)
                .ok_or(Error::TooShort("import NIDs"))?;
            let nid = |i: usize| u32_at(nids, i * 4, "import NIDs");
            let mut f = Vec::with_capacity(funcs);
            for i in 0..funcs {
                f.push(ImportStub {
                    nid: nid(i)?,
                    stub: stub_ptr
                        .checked_add(8 * i as u32)
                        .ok_or(Error::Invalid("stub table wraps"))?,
                });
            }
            out.push(Import {
                library: self
                    .name_at(name_ptr)
                    .ok_or(Error::Invalid("import library without a name"))?,
                version: u16_at(e, 4, "import entry")?,
                attr: u16_at(e, 6, "import entry")?,
                funcs: f,
                vars: (funcs..n).map(nid).collect::<Result<_>>()?,
            });
        }
        Ok(out)
    }
}
