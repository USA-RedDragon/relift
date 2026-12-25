//! `sce_module_info` and the export and import library tables, read from a
//! relocated [`Image`].
//!
//! The module info is 0x5C bytes at the place `e_entry` encodes. Its pointer
//! fields are offsets from the base of the segment that holds it; the
//! pointers inside the library tables are relocated by the SCE relocations,
//! so they are addresses once the image is loaded.
//!
//! An export entry (size byte 0x20 or more): size, reserved, version (`u16`),
//! flags (`u16`), function count (`u16`), variable count and TLS variable
//! count (`u32` each), library NID, name pointer, NID table pointer and entry
//! table pointer. The NID table lists functions, then variables, then TLS
//! variables; the entry table has the matching values.
//!
//! An import entry is 0x34 bytes (with a reserved word before the library
//! NID, another before the function NID table and TLS tables at the end) or
//! 0x24 bytes (no TLS tables, no reserved words). Each table pair lists the
//! NIDs and the address of the stub or variable slot the loader fills.

use crate::bytes::{cstr, slice, u8_at, u16_at, u32_at};
use crate::elf::VitaElf;
use crate::error::{Error, Result};
use crate::load::Image;

/// The size of `sce_module_info`.
pub const MODULE_INFO_SIZE: usize = 0x5c;

/// `sce_module_info`; pointer fields are offsets in the module info segment.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ModuleInfo {
    /// Module attributes.
    pub attributes: u16,
    /// Version word (minor in the low byte).
    pub version: u16,
    /// Module name.
    pub name: String,
    /// 0 for an executable, 6 for a PRX.
    pub kind: u8,
    /// The `gp` value.
    pub gp_value: u32,
    /// Start of the export table.
    pub export_top: u32,
    /// End of the export table.
    pub export_end: u32,
    /// Start of the import table.
    pub import_top: u32,
    /// End of the import table.
    pub import_end: u32,
    /// NID of the module.
    pub module_nid: u32,
    /// Start of the TLS template.
    pub tls_start: u32,
    /// File size of the TLS template.
    pub tls_filesz: u32,
    /// Memory size of the TLS template.
    pub tls_memsz: u32,
    /// Start function, 0 when absent.
    pub module_start: u32,
    /// Stop function, 0 when absent.
    pub module_stop: u32,
    /// Start of the ARM exception index table.
    pub exidx_top: u32,
    /// End of the ARM exception index table.
    pub exidx_end: u32,
    /// Start of the ARM exception table.
    pub extab_top: u32,
    /// End of the ARM exception table.
    pub extab_end: u32,
}

impl ModuleInfo {
    /// Parses the 0x5C bytes.
    ///
    /// # Errors
    ///
    /// The bytes are cut short.
    pub fn parse(b: &[u8]) -> Result<Self> {
        let w = |at| u32_at(b, at, "module info");
        Ok(Self {
            attributes: u16_at(b, 0, "module info")?,
            version: u16_at(b, 2, "module info")?,
            name: cstr(slice(b, 4, 27, "module info")?),
            kind: u8_at(b, 31, "module info")?,
            gp_value: w(32)?,
            export_top: w(36)?,
            export_end: w(40)?,
            import_top: w(44)?,
            import_end: w(48)?,
            module_nid: w(52)?,
            tls_start: w(56)?,
            tls_filesz: w(60)?,
            tls_memsz: w(64)?,
            module_start: w(68)?,
            module_stop: w(72)?,
            exidx_top: w(76)?,
            exidx_end: w(80)?,
            extab_top: w(84)?,
            extab_end: w(88)?,
        })
    }
}

/// One NID and the address it stands for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Symbol {
    /// The NID.
    pub nid: u32,
    /// For an export the address of the function or variable; for an import
    /// the address of the stub or slot the loader fills.
    pub address: u32,
}

/// An export library entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Export {
    /// Library name, `None` for the unnamed main module entry.
    pub library: Option<String>,
    /// Library NID.
    pub library_nid: u32,
    /// Entry version.
    pub version: u16,
    /// Entry flags.
    pub flags: u16,
    /// Exported functions.
    pub funcs: Vec<Symbol>,
    /// Exported variables.
    pub vars: Vec<Symbol>,
    /// Exported TLS variables.
    pub tls_vars: Vec<Symbol>,
}

/// An import library entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Import {
    /// Library name.
    pub library: String,
    /// Library NID.
    pub library_nid: u32,
    /// Entry version.
    pub version: u16,
    /// Entry flags.
    pub flags: u16,
    /// Size of the entry, 0x24 or 0x34.
    pub entry_size: u8,
    /// Imported functions.
    pub funcs: Vec<Symbol>,
    /// Imported variables.
    pub vars: Vec<Symbol>,
    /// Imported TLS variables (empty for the 0x24 form).
    pub tls_vars: Vec<Symbol>,
}

/// The module info with its export and import tables.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Module {
    /// The module info.
    pub info: ModuleInfo,
    /// Export entries.
    pub exports: Vec<Export>,
    /// Import entries.
    pub imports: Vec<Import>,
}

fn table(image: &Image, nids: u32, entries: u32, count: usize) -> Result<Vec<Symbol>> {
    if count == 0 {
        return Ok(Vec::new());
    }
    let n = image
        .read(nids, count * 4)
        .ok_or(Error::Invalid("NID table outside the image"))?;
    let e = image
        .read(entries, count * 4)
        .ok_or(Error::Invalid("entry table outside the image"))?;
    Ok((0..count)
        .map(|i| Symbol {
            nid: u32::from_le_bytes([n[4 * i], n[4 * i + 1], n[4 * i + 2], n[4 * i + 3]]),
            address: u32::from_le_bytes([e[4 * i], e[4 * i + 1], e[4 * i + 2], e[4 * i + 3]]),
        })
        .collect())
}

fn export(image: &Image, b: &[u8]) -> Result<Export> {
    let funcs = usize::from(u16_at(b, 6, "export entry")?);
    let vars = u32_at(b, 8, "export entry")? as usize;
    let tls = u32_at(b, 12, "export entry")? as usize;
    let name = u32_at(b, 20, "export entry")?;
    let nids = u32_at(b, 24, "export entry")?;
    let values = u32_at(b, 28, "export entry")?;
    let total = funcs
        .checked_add(vars)
        .and_then(|n| n.checked_add(tls))
        .filter(|n| *n <= 0x1_0000)
        .ok_or(Error::Invalid("export symbol count"))?;
    let all = table(image, nids, values, total)?;
    Ok(Export {
        library: if name == 0 {
            None
        } else {
            Some(
                image
                    .cstr_at(name)
                    .ok_or(Error::Invalid("export library name"))?,
            )
        },
        library_nid: u32_at(b, 16, "export entry")?,
        version: u16_at(b, 2, "export entry")?,
        flags: u16_at(b, 4, "export entry")?,
        funcs: all[..funcs].to_vec(),
        vars: all[funcs..funcs + vars].to_vec(),
        tls_vars: all[funcs + vars..].to_vec(),
    })
}

fn import(image: &Image, b: &[u8]) -> Result<Import> {
    let size = u8_at(b, 0, "import entry")?;
    let funcs = usize::from(u16_at(b, 6, "import entry")?);
    let vars = usize::from(u16_at(b, 8, "import entry")?);
    let tls = usize::from(u16_at(b, 10, "import entry")?);
    let w = |at| u32_at(b, at, "import entry");
    let (nid, name, ft, fe, vt, ve, tt, te, tls) = match size {
        0x34 => (
            w(16)?,
            w(20)?,
            w(28)?,
            w(32)?,
            w(36)?,
            w(40)?,
            w(44)?,
            w(48)?,
            tls,
        ),
        0x24 => (w(12)?, w(16)?, w(20)?, w(24)?, w(28)?, w(32)?, 0, 0, 0),
        _ => return Err(Error::Unsupported("import entry size")),
    };
    Ok(Import {
        library: image
            .cstr_at(name)
            .ok_or(Error::Invalid("import library name"))?,
        library_nid: nid,
        version: u16_at(b, 2, "import entry")?,
        flags: u16_at(b, 4, "import entry")?,
        entry_size: size,
        funcs: table(image, ft, fe, funcs)?,
        vars: table(image, vt, ve, vars)?,
        tls_vars: table(image, tt, te, tls)?,
    })
}

impl Module {
    /// Reads the module info and both library tables from a relocated image
    /// whose segments were mapped at `bases`.
    ///
    /// # Errors
    ///
    /// A table lies outside the image or an entry has an unknown size.
    pub fn read(elf: &VitaElf<'_>, image: &Image, bases: &[u32]) -> Result<Self> {
        let (seg, off) = elf.module_info_place();
        let base = *bases
            .get(seg)
            .ok_or(Error::Invalid("module info segment"))?;
        let info_at = base.wrapping_add(off);
        let raw = image
            .read(info_at, MODULE_INFO_SIZE)
            .ok_or(Error::Invalid("module info outside the image"))?;
        let info = ModuleInfo::parse(raw)?;
        let mut exports = Vec::new();
        let mut at = base.wrapping_add(info.export_top);
        let end = base.wrapping_add(info.export_end);
        while at < end {
            let size = u32::from(
                image
                    .read(at, 1)
                    .ok_or(Error::Invalid("export table outside the image"))?[0],
            );
            if size < 0x20 {
                return Err(Error::Invalid("export entry size"));
            }
            let b = image
                .read(at, size as usize)
                .ok_or(Error::Invalid("export table outside the image"))?;
            exports.push(export(image, b)?);
            at += size;
        }
        let mut imports = Vec::new();
        let mut at = base.wrapping_add(info.import_top);
        let end = base.wrapping_add(info.import_end);
        while at < end {
            let size = u32::from(
                image
                    .read(at, 1)
                    .ok_or(Error::Invalid("import table outside the image"))?[0],
            );
            let b = image
                .read(at, size as usize)
                .ok_or(Error::Invalid("import table outside the image"))?;
            imports.push(import(image, b)?);
            at += size;
        }
        Ok(Self {
            info,
            exports,
            imports,
        })
    }
}
