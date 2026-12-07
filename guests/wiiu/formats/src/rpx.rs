//! Parsing an RPX or RPL file: the ELF header, the sections (inflated), the
//! symbol table, the import and export sections, the CRC table and the
//! file-info section; and loading it into an [`Image`].

use std::io::Read;

use flate2::Crc;
use flate2::read::ZlibDecoder;

use crate::bytes::{cstr, slice, u8_at, u16_at, u32_at};
use crate::error::{Error, Result, format};
use crate::reloc;

/// `e_type` of an RPX or RPL.
// coverage: wiiu/formats rpx.parse
pub const ET_CAFE: u16 = 0xFE01;
/// `sh_flags` bit: the section is stored as a big-endian `u32` inflated size
/// followed by a zlib stream.
// coverage: wiiu/formats rpx.sh_deflated
pub const SHF_DEFLATED: u32 = 0x0800_0000;
/// `sh_type` of the export section (`.fexports`, `.dexports`).
// coverage: wiiu/formats rpx.sht_exports
pub const SHT_EXPORTS: u32 = 0x8000_0001;
/// `sh_type` of an import section (`.fimport_<module>`, `.dimport_<module>`).
// coverage: wiiu/formats rpx.sht_imports
pub const SHT_IMPORTS: u32 = 0x8000_0002;
/// `sh_type` of the CRC table: one CRC32 per section, over its inflated bytes.
// coverage: wiiu/formats rpx.sht_crcs
pub const SHT_CRCS: u32 = 0x8000_0003;
/// `sh_type` of the file-info section.
// coverage: wiiu/formats rpx.sht_fileinfo
pub const SHT_FILEINFO: u32 = 0x8000_0004;

const SHT_SYMTAB: u32 = 2;
const SHT_RELA: u32 = 4;
const SHT_NOBITS: u32 = 8;
const SHF_ALLOC: u32 = 2;
const SHF_EXEC: u32 = 4;

/// One section, inflated.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Section {
    /// Name from the section name table.
    pub name: String,
    /// `sh_type`.
    pub kind: u32,
    /// `sh_flags` without [`SHF_DEFLATED`].
    pub flags: u32,
    /// Load address (0 for sections that do not load).
    pub addr: u32,
    /// Size in memory: the inflated length, or the size of a NOBITS section.
    pub size: u32,
    /// `sh_link`.
    pub link: u32,
    /// `sh_info`.
    pub info: u32,
    /// `sh_addralign`.
    pub align: u32,
    /// The inflated bytes (empty for NOBITS).
    pub data: Vec<u8>,
}

impl Section {
    /// Whether the section is part of the loaded image.
    // coverage: wiiu/formats rpx.load
    pub fn loads(&self) -> bool {
        self.flags & SHF_ALLOC != 0 && self.kind != SHT_RELA
    }

    /// Whether the section holds code.
    pub fn is_exec(&self) -> bool {
        self.flags & SHF_EXEC != 0
    }
}

/// One ELF symbol.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Symbol {
    /// Name.
    pub name: String,
    /// Address (absolute in an RPX), or 0 for an import.
    pub value: u32,
    /// Size in bytes.
    pub size: u32,
    /// `st_info`.
    pub info: u8,
    /// Section index (`st_shndx`).
    pub shndx: u16,
}

/// A function or data object another module provides.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Import {
    /// The module: `coreinit`, `gx2`, `proc_ui`, ...
    pub module: String,
    /// The symbol.
    pub name: String,
    /// A function (from `.fimport_*`) rather than data (`.dimport_*`).
    pub func: bool,
    /// Index into [`Rpx::symbols`].
    pub symbol: u32,
}

/// A function or data object this file provides.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Export {
    /// The symbol.
    pub name: String,
    /// Its address.
    pub addr: u32,
    /// A function (from `.fexports`) rather than data (`.dexports`).
    pub func: bool,
    /// Thread-local data (the name offset's top bit).
    pub tls: bool,
}

/// The file-info section: sizes the loader reserves and the small-data bases.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FileInfo {
    /// Every word of the section, big-endian decoded.
    pub words: Vec<u32>,
}

impl FileInfo {
    fn w(&self, i: usize) -> u32 {
        self.words.get(i).copied().unwrap_or(0)
    }
    /// The section's version word (`0xCAFE0402` for the SDKs seen).
    pub fn version(&self) -> u32 {
        self.w(0)
    }
    /// Bytes of code the loader reserves.
    pub fn text_size(&self) -> u32 {
        self.w(1)
    }
    /// Alignment of the code area.
    pub fn text_align(&self) -> u32 {
        self.w(2)
    }
    /// Bytes of data the loader reserves.
    pub fn data_size(&self) -> u32 {
        self.w(3)
    }
    /// Alignment of the data area.
    pub fn data_align(&self) -> u32 {
        self.w(4)
    }
    /// Bytes of the load area (the `0xC0000000` sections).
    pub fn load_size(&self) -> u32 {
        self.w(5)
    }
    /// Alignment of the load area.
    pub fn load_align(&self) -> u32 {
        self.w(6)
    }
    /// Scratch bytes the loader needs while loading.
    pub fn temp_size(&self) -> u32 {
        self.w(7)
    }
    /// Value `r13` holds: the base of `.sdata` and `.sbss`.
    pub fn sda_base(&self) -> u32 {
        self.w(9)
    }
    /// Value `r2` holds: the base of `.sdata2` and `.sbss2`.
    pub fn sda2_base(&self) -> u32 {
        self.w(10)
    }
    /// Stack size of the main thread, in bytes.
    pub fn stack_size(&self) -> u32 {
        self.w(11)
    }
}

/// A parsed RPX or RPL: sections inflated, nothing relocated yet.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Rpx {
    /// Entry point (`e_entry`).
    pub entry: u32,
    /// Every section, index 0 the null section.
    pub sections: Vec<Section>,
    /// The symbol table (empty when the file has none).
    pub symbols: Vec<Symbol>,
    /// Imports, by module, in section then symbol order.
    pub imports: Vec<Import>,
    /// Exports, in table order.
    pub exports: Vec<Export>,
    /// The CRC table (empty when the file has none).
    pub crcs: Vec<u32>,
    /// The file-info section, when present.
    pub file_info: Option<FileInfo>,
}

/// A loaded image: the sections that load, relocated.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Image {
    /// Entry point.
    pub entry: u32,
    /// Loading sections in address order, relocated; zero-filled for NOBITS.
    pub segments: Vec<Segment>,
    /// The imports, with the address each was given.
    pub imports: Vec<(Import, u32)>,
    /// Relocations left for the runtime (thread-local ones), as
    /// `(address, type, symbol index, addend)`.
    pub deferred: Vec<(u32, u32, u32, i32)>,
}

/// One loaded section.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Segment {
    /// Section name.
    pub name: String,
    /// Load address.
    pub addr: u32,
    /// Bytes (a NOBITS section is zero-filled).
    pub data: Vec<u8>,
    /// Holds code.
    pub exec: bool,
    /// Writable at run time.
    pub write: bool,
}

impl Rpx {
    /// Parses and inflates a file; checks the CRC table.
    pub fn parse(b: &[u8]) -> Result<Rpx> {
        if slice(b, 0, 4, "ELF magic")? != b"\x7fELF" {
            return format("not an ELF file");
        }
        if u8_at(b, 4, "class")? != 1 || u8_at(b, 5, "data")? != 2 {
            return format("not a 32-bit big-endian ELF");
        }
        if u8_at(b, 7, "OS/ABI")? != 0xCA || u8_at(b, 8, "ABI version")? != 0xFE {
            return format("not a Cafe OS ELF (OS/ABI 0xCA, ABI version 0xFE)");
        }
        let kind = u16_at(b, 16, "e_type")?;
        if kind != ET_CAFE {
            return format(format!(
                "e_type is {kind:#06x}, not an RPX or RPL ({ET_CAFE:#06x})"
            ));
        }
        if u16_at(b, 18, "e_machine")? != 20 {
            return format("not a PowerPC file");
        }
        let entry = u32_at(b, 24, "e_entry")?;
        let shoff = u32_at(b, 32, "e_shoff")? as usize;
        let shentsize = u16_at(b, 46, "e_shentsize")? as usize;
        let shnum = u16_at(b, 48, "e_shnum")? as usize;
        let shstrndx = u16_at(b, 50, "e_shstrndx")? as usize;
        if shentsize != 40 {
            return format(format!("section header size {shentsize}, not 40"));
        }
        if shnum == 0 || shstrndx >= shnum {
            return format("no section name table");
        }

        struct Raw {
            name: u32,
            kind: u32,
            flags: u32,
            addr: u32,
            off: u32,
            size: u32,
            link: u32,
            info: u32,
            align: u32,
        }
        let mut raws = Vec::with_capacity(shnum);
        for i in 0..shnum {
            let h = slice(b, shoff + i * 40, 40, "section header")?;
            let w =
                |k: usize| u32::from_be_bytes([h[4 * k], h[4 * k + 1], h[4 * k + 2], h[4 * k + 3]]);
            raws.push(Raw {
                name: w(0),
                kind: w(1),
                flags: w(2),
                addr: w(3),
                off: w(4),
                size: w(5),
                link: w(6),
                info: w(7),
                align: w(8),
            });
        }

        let mut sections = Vec::with_capacity(shnum);
        let mut crc_of = Vec::with_capacity(shnum);
        for (i, r) in raws.iter().enumerate() {
            let (data, size) = if r.kind == SHT_NOBITS || (i == 0) {
                (Vec::new(), r.size)
            } else {
                let stored = slice(b, r.off as usize, r.size as usize, "section data")?;
                if r.flags & SHF_DEFLATED != 0 {
                    let d = inflate(i, stored)?;
                    let n = d.len() as u32;
                    (d, n)
                } else {
                    (stored.to_vec(), r.size)
                }
            };
            let mut c = Crc::new();
            c.update(&data);
            crc_of.push(c.sum());
            sections.push(Section {
                name: String::new(),
                kind: r.kind,
                flags: r.flags & !SHF_DEFLATED,
                addr: r.addr,
                size,
                link: r.link,
                info: r.info,
                align: r.align,
                data,
            });
        }
        let names = sections[shstrndx].data.clone();
        for (s, r) in sections.iter_mut().zip(&raws) {
            if r.name != 0 || s.kind != 0 {
                s.name = cstr(&names, r.name as usize, "section name")?;
            }
        }

        let crcs = match sections.iter().find(|s| s.kind == SHT_CRCS) {
            Some(s) => s
                .data
                .chunks_exact(4)
                .map(|c| u32::from_be_bytes([c[0], c[1], c[2], c[3]]))
                .collect(),
            None => Vec::new(),
        };
        // The table covers every section but itself and the file info.
        for (i, s) in sections.iter().enumerate() {
            if s.kind == SHT_NOBITS || s.kind == SHT_CRCS || s.kind == SHT_FILEINFO || i == 0 {
                continue;
            }
            if let Some(&expected) = crcs.get(i)
                && expected != crc_of[i]
            {
                return Err(Error::Crc {
                    section: i,
                    expected,
                    actual: crc_of[i],
                });
            }
        }

        let symbols = match sections.iter().find(|s| s.kind == SHT_SYMTAB) {
            Some(st) => read_symbols(&sections, st)?,
            None => Vec::new(),
        };
        let imports = read_imports(&sections, &symbols)?;
        let exports = read_exports(&sections)?;
        let file_info = sections
            .iter()
            .find(|s| s.kind == SHT_FILEINFO)
            .map(|s| FileInfo {
                words: s
                    .data
                    .chunks_exact(4)
                    .map(|c| u32::from_be_bytes([c[0], c[1], c[2], c[3]]))
                    .collect(),
            });
        Ok(Rpx {
            entry,
            sections,
            symbols,
            imports,
            exports,
            crcs,
            file_info,
        })
    }

    /// Loads the image: applies every relocation, giving each import the
    /// address `resolve` returns for it.
    // coverage: wiiu/formats rpx.import_resolve
    pub fn load(&self, resolve: &mut dyn FnMut(&Import) -> u32) -> Result<Image> {
        reloc::load(self, resolve)
    }
}

fn inflate(index: usize, stored: &[u8]) -> Result<Vec<u8>> {
    let bad = |why: String| Error::Inflate {
        section: index,
        why,
    };
    let head = slice(stored, 0, 4, "inflated size")?;
    let want = u32::from_be_bytes([head[0], head[1], head[2], head[3]]) as usize;
    let mut out = Vec::with_capacity(want.min(1 << 28));
    ZlibDecoder::new(&stored[4..])
        .take(want as u64 + 1)
        .read_to_end(&mut out)
        .map_err(|e| bad(e.to_string()))?;
    if out.len() != want {
        return Err(bad(format!("announced {want} bytes, got {}", out.len())));
    }
    Ok(out)
}

// coverage: wiiu/formats rpx.symtab
fn read_symbols(sections: &[Section], st: &Section) -> Result<Vec<Symbol>> {
    let strtab = sections
        .get(st.link as usize)
        .ok_or_else(|| Error::Format("symbol table's string table is missing".into()))?;
    let mut out = Vec::with_capacity(st.data.len() / 16);
    for e in st.data.chunks_exact(16) {
        let name = u32::from_be_bytes([e[0], e[1], e[2], e[3]]) as usize;
        out.push(Symbol {
            name: cstr(&strtab.data, name, "symbol name")?,
            value: u32::from_be_bytes([e[4], e[5], e[6], e[7]]),
            size: u32::from_be_bytes([e[8], e[9], e[10], e[11]]),
            info: e[12],
            shndx: u16::from_be_bytes([e[14], e[15]]),
        });
    }
    Ok(out)
}

fn read_imports(sections: &[Section], symbols: &[Symbol]) -> Result<Vec<Import>> {
    let mut out = Vec::new();
    for (i, s) in sections
        .iter()
        .enumerate()
        .filter(|(_, s)| s.kind == SHT_IMPORTS)
    {
        // The module name is also at offset 8 of the section.
        let (func, module) = if let Some(m) = s.name.strip_prefix(".fimport_") {
            (true, m.to_owned())
        } else if let Some(m) = s.name.strip_prefix(".dimport_") {
            (false, m.to_owned())
        } else {
            (
                s.name.starts_with(".f"),
                cstr(&s.data, 8, "import module name")?,
            )
        };
        for (n, sym) in symbols.iter().enumerate() {
            if sym.shndx as usize == i {
                out.push(Import {
                    module: module.clone(),
                    name: sym.name.clone(),
                    func,
                    symbol: n as u32,
                });
            }
        }
    }
    Ok(out)
}

fn read_exports(sections: &[Section]) -> Result<Vec<Export>> {
    let mut out = Vec::new();
    for s in sections.iter().filter(|s| s.kind == SHT_EXPORTS) {
        let count = u32_at(&s.data, 0, "export count")? as usize;
        for k in 0..count {
            let at = 8 + 8 * k;
            let addr = u32_at(&s.data, at, "export address")?;
            let nameoff = u32_at(&s.data, at + 4, "export name offset")?;
            out.push(Export {
                name: cstr(&s.data, (nameoff & 0x7fff_ffff) as usize, "export name")?,
                addr,
                func: s.name.starts_with(".f"),
                tls: nameoff & 0x8000_0000 != 0,
            });
        }
    }
    Ok(out)
}
