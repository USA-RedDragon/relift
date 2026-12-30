//! Decrypted Sony ELF64 executables and modules of the PS4 and PS5: the
//! header, program headers (with the Sony segment types), the dynamic
//! section with its Sony tags, the module and library tables, symbols in
//! `NID#library#module` form, relocations and the process parameter.
//!
//! PS4 files keep their string table, symbol table and relocations in the
//! `PT_SCE_DYNLIBDATA` segment, which the Sony `DT_SCE_*` tags address by
//! offset. A file that has standard tags instead (`DT_STRTAB` and the like,
//! addressed by virtual address) is read through its load segments; which
//! form a file uses is [`Dynamic::layout`]. PS5 files use the standard
//! form and renumber the module and library tags (the `dt::*_PS5`
//! constants); both numberings are read.

use crate::bytes::{cstr_at, slice, u16_at, u32_at, u64_at};
use crate::error::{Error, Result, format};
use crate::nid::NidName;

/// ELF magic.
pub const ELF_MAGIC: [u8; 4] = [0x7F, b'E', b'L', b'F'];
/// The PS4 SELF and SPRX container magic.
pub const SELF_MAGIC_PS4: [u8; 4] = [0x4F, 0x15, 0x3D, 0x1D];
/// The PS5 SELF and SPRX container magic.
pub const SELF_MAGIC_PS5: [u8; 4] = [0x54, 0x14, 0xF5, 0xEE];
/// `e_machine` of x86-64.
pub const EM_X86_64: u16 = 0x3E;

/// `e_type` of a Sony executable without ASLR.
pub const ET_SCE_EXEC: u16 = 0xFE00;
/// `e_type` of a Sony relocatable executable.
pub const ET_SCE_RELEXEC: u16 = 0xFE04;
/// `e_type` of a Sony stub library.
pub const ET_SCE_STUBLIB: u16 = 0xFE0C;
/// `e_type` of a Sony executable with ASLR.
pub const ET_SCE_DYNEXEC: u16 = 0xFE10;
/// `e_type` of a Sony module (PRX, SPRX).
pub const ET_SCE_DYNAMIC: u16 = 0xFE18;

/// Program header: loadable segment.
pub const PT_LOAD: u32 = 1;
/// Program header: dynamic section.
pub const PT_DYNAMIC: u32 = 2;
/// Program header: thread-local storage template.
pub const PT_TLS: u32 = 7;
/// Program header: Sony relocations.
pub const PT_SCE_RELA: u32 = 0x6000_0000;
/// Program header: Sony dynamic library data.
pub const PT_SCE_DYNLIBDATA: u32 = 0x6100_0000;
/// Program header: process parameter.
pub const PT_SCE_PROCPARAM: u32 = 0x6100_0001;
/// Program header: module parameter.
pub const PT_SCE_MODULE_PARAM: u32 = 0x6100_0002;
/// Program header: memory made read-only after relocation.
pub const PT_SCE_RELRO: u32 = 0x6100_0010;
/// Program header: unwind table.
pub const PT_GNU_EH_FRAME: u32 = 0x6474_E550;
/// Program header: Sony comment.
pub const PT_SCE_COMMENT: u32 = 0x6FFF_FF00;
/// Program header: Sony library version.
pub const PT_SCE_VERSION: u32 = 0x6FFF_FF01;

/// Dynamic tags the reader uses.
pub mod dt {
    /// End of the dynamic section.
    pub const NULL: u64 = 0;
    /// A needed file name.
    pub const NEEDED: u64 = 1;
    /// Size of the PLT relocations.
    pub const PLTRELSZ: u64 = 2;
    /// The global offset table of the PLT.
    pub const PLTGOT: u64 = 3;
    /// Symbol hash table.
    pub const HASH: u64 = 4;
    /// String table.
    pub const STRTAB: u64 = 5;
    /// Symbol table.
    pub const SYMTAB: u64 = 6;
    /// Relocations.
    pub const RELA: u64 = 7;
    /// Size of the relocations.
    pub const RELASZ: u64 = 8;
    /// Size of one relocation with addend.
    pub const RELAENT: u64 = 9;
    /// String table size.
    pub const STRSZ: u64 = 10;
    /// Size of one dynamic symbol.
    pub const SYMENT: u64 = 11;
    /// Initialization function.
    pub const INIT: u64 = 12;
    /// Termination function.
    pub const FINI: u64 = 13;
    /// The file's own name.
    pub const SONAME: u64 = 14;
    /// Legacy library search path.
    pub const RPATH: u64 = 15;
    /// Relocation type of the PLT relocations.
    pub const PLTREL: u64 = 20;
    /// PLT relocations.
    pub const JMPREL: u64 = 23;
    /// Initialization function array.
    pub const INIT_ARRAY: u64 = 25;
    /// Termination function array.
    pub const FINI_ARRAY: u64 = 26;
    /// Size of the initialization array.
    pub const INIT_ARRAYSZ: u64 = 27;
    /// Size of the termination array.
    pub const FINI_ARRAYSZ: u64 = 28;
    /// Library search path.
    pub const RUNPATH: u64 = 29;
    /// Preinitialization function array.
    pub const PREINIT_ARRAY: u64 = 32;
    /// Size of the preinitialization array.
    pub const PREINIT_ARRAYSZ: u64 = 33;
    /// Size of the packed relative relocation table.
    pub const RELRSZ: u64 = 35;
    /// Address of the packed relative relocation table.
    pub const RELR: u64 = 36;
    /// Size of one packed relative relocation entry.
    pub const RELRENT: u64 = 37;
    /// Size in bytes of the dynamic symbol table.
    pub const SYMTABSZ: u64 = 39;
    /// Module fingerprint (20 bytes in the string table).
    pub const SCE_FINGERPRINT: u64 = 0x6100_0007;
    /// The file name the module was built as.
    pub const SCE_ORIGINAL_FILENAME: u64 = 0x6100_0009;
    /// The module's own name, version and id.
    pub const SCE_MODULE_INFO: u64 = 0x6100_000D;
    /// A module this one needs.
    pub const SCE_NEEDED_MODULE: u64 = 0x6100_000F;
    /// The module's attributes.
    pub const SCE_MODULE_ATTR: u64 = 0x6100_0011;
    /// A library this module exports.
    pub const SCE_EXPORT_LIB: u64 = 0x6100_0013;
    /// A library this module imports.
    pub const SCE_IMPORT_LIB: u64 = 0x6100_0015;
    /// Attributes of an exported library.
    pub const SCE_EXPORT_LIB_ATTR: u64 = 0x6100_0017;
    /// Attributes of an imported library.
    pub const SCE_IMPORT_LIB_ATTR: u64 = 0x6100_0019;
    /// Symbol hash table, offset into the dynamic library data.
    pub const SCE_HASH: u64 = 0x6100_0025;
    /// The global offset table of the PLT.
    pub const SCE_PLTGOT: u64 = 0x6100_0027;
    /// PLT relocations, offset into the dynamic library data.
    pub const SCE_JMPREL: u64 = 0x6100_0029;
    /// Relocation type of the PLT relocations.
    pub const SCE_PLTREL: u64 = 0x6100_002B;
    /// Size of the PLT relocations.
    pub const SCE_PLTRELSZ: u64 = 0x6100_002D;
    /// Relocations, offset into the dynamic library data.
    pub const SCE_RELA: u64 = 0x6100_002F;
    /// Size of the relocations.
    pub const SCE_RELASZ: u64 = 0x6100_0031;
    /// Size of one relocation.
    pub const SCE_RELAENT: u64 = 0x6100_0033;
    /// String table, offset into the dynamic library data.
    pub const SCE_STRTAB: u64 = 0x6100_0035;
    /// String table size.
    pub const SCE_STRSZ: u64 = 0x6100_0037;
    /// Symbol table, offset into the dynamic library data.
    pub const SCE_SYMTAB: u64 = 0x6100_0039;
    /// Size of one symbol.
    pub const SCE_SYMENT: u64 = 0x6100_003B;
    /// Size of the symbol hash table.
    pub const SCE_HASHSZ: u64 = 0x6100_003D;
    /// Size of the symbol table.
    pub const SCE_SYMTABSZ: u64 = 0x6100_003F;
    /// PS5 number of [`SCE_ORIGINAL_FILENAME`].
    pub const SCE_ORIGINAL_FILENAME_PS5: u64 = 0x6100_0041;
    /// PS5 number of [`SCE_MODULE_INFO`].
    pub const SCE_MODULE_INFO_PS5: u64 = 0x6100_0043;
    /// PS5 number of [`SCE_NEEDED_MODULE`].
    pub const SCE_NEEDED_MODULE_PS5: u64 = 0x6100_0045;
    /// PS5 number of [`SCE_EXPORT_LIB`].
    pub const SCE_EXPORT_LIB_PS5: u64 = 0x6100_0047;
    /// PS5 number of [`SCE_IMPORT_LIB`].
    pub const SCE_IMPORT_LIB_PS5: u64 = 0x6100_0049;
}

/// Relocation types of x86-64 the console's files use.
pub mod r {
    /// Absolute 64-bit address of a symbol plus addend.
    pub const X86_64_64: u32 = 1;
    /// GOT entry for a data symbol.
    pub const GLOB_DAT: u32 = 6;
    /// PLT slot for a function symbol.
    pub const JUMP_SLOT: u32 = 7;
    /// Load base plus addend.
    pub const RELATIVE: u32 = 8;
    /// TLS module id.
    pub const DTPMOD64: u32 = 16;
    /// Offset in a TLS block.
    pub const DTPOFF64: u32 = 17;
    /// Offset from the thread pointer.
    pub const TPOFF64: u32 = 18;
}

/// The process parameter magic, `ORBI`.
pub const PROC_PARAM_MAGIC: u32 = 0x4942_524F;

const EHDR_LEN: u64 = 64;
const PHDR_LEN: u64 = 56;
const SYM_LEN: u64 = 24;
const RELA_LEN: u64 = 24;
const DYN_LEN: u64 = 16;

/// What kind of file `bytes` starts as.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Container {
    /// A plain ELF.
    Elf,
    /// A PS4 SELF or SPRX.
    SelfPs4,
    /// A PS5 SELF or SPRX.
    SelfPs5,
    /// Neither.
    Unknown,
}

/// Classifies `bytes` by magic.
pub fn container(bytes: &[u8]) -> Container {
    match bytes.get(..4) {
        Some(m) if m == ELF_MAGIC => Container::Elf,
        Some(m) if m == SELF_MAGIC_PS4 => Container::SelfPs4,
        Some(m) if m == SELF_MAGIC_PS5 => Container::SelfPs5,
        _ => Container::Unknown,
    }
}

/// A program header.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Segment {
    /// `p_type`.
    pub kind: u32,
    /// `p_flags` (1 execute, 2 write, 4 read).
    pub flags: u32,
    /// File offset.
    pub offset: u64,
    /// Virtual address.
    pub vaddr: u64,
    /// Bytes in the file.
    pub filesz: u64,
    /// Bytes in memory.
    pub memsz: u64,
    /// Alignment.
    pub align: u64,
}

/// Where a file keeps its dynamic tables.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Layout {
    /// In `PT_SCE_DYNLIBDATA`, addressed by `DT_SCE_*` offsets.
    Dynlibdata,
    /// In load segments, addressed by standard tags and virtual addresses.
    Standard,
}

/// A module named by `DT_SCE_MODULE_INFO` or `DT_SCE_NEEDED_MODULE`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ModuleRef {
    /// Module name.
    pub name: String,
    /// Module id, the `#module` part of symbol names.
    pub id: u16,
    /// Major version.
    pub major: u8,
    /// Minor version.
    pub minor: u8,
}

/// A library named by `DT_SCE_IMPORT_LIB` or `DT_SCE_EXPORT_LIB`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct LibraryRef {
    /// Library name.
    pub name: String,
    /// Library id, the `#library` part of symbol names.
    pub id: u16,
    /// Version.
    pub version: u16,
    /// Attributes from the matching `*_LIB_ATTR` tag.
    pub attr: Option<u64>,
}

/// A dynamic symbol.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Symbol {
    /// The name as written.
    pub name: String,
    /// The name split, when it is in `NID#library#module` form.
    pub nid: Option<NidName>,
    /// Binding (`st_info >> 4`): 0 local, 1 global, 2 weak.
    pub bind: u8,
    /// Type (`st_info & 15`): 1 object, 2 function, 6 TLS.
    pub kind: u8,
    /// Section index; 0 for an import.
    pub shndx: u16,
    /// Value (address of a definition).
    pub value: u64,
    /// Size.
    pub size: u64,
}

impl Symbol {
    /// Whether the symbol is defined here.
    pub fn defined(&self) -> bool {
        self.shndx != 0
    }
}

/// A relocation with addend.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Rela {
    /// Address patched.
    pub offset: u64,
    /// Type (see [`r`]).
    pub kind: u32,
    /// Symbol index; 0 for none.
    pub sym: u32,
    /// Addend.
    pub addend: i64,
}

/// The dynamic section, decoded.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Dynamic {
    /// Where the tables were read from; `None` when the file has no symbol
    /// or string table.
    pub layout: Option<Layout>,
    /// Every tag and value, in order, up to `DT_NULL`.
    pub entries: Vec<(u64, u64)>,
    /// `DT_NEEDED` names.
    pub needed: Vec<String>,
    /// `DT_SONAME`.
    pub soname: Option<String>,
    /// `DT_RPATH`, recorded only, never searched on the host.
    pub rpath: Option<String>,
    /// `DT_RUNPATH`, recorded only, never searched on the host.
    pub runpath: Option<String>,
    /// `DT_SCE_ORIGINAL_FILENAME`.
    pub original_filename: Option<String>,
    /// `DT_SCE_FINGERPRINT`: 20 bytes.
    pub fingerprint: Option<Vec<u8>>,
    /// `DT_SCE_MODULE_INFO`.
    pub module: Option<ModuleRef>,
    /// `DT_SCE_NEEDED_MODULE`, in order.
    pub needed_modules: Vec<ModuleRef>,
    /// `DT_SCE_IMPORT_LIB`, in order.
    pub import_libs: Vec<LibraryRef>,
    /// `DT_SCE_EXPORT_LIB`, in order.
    pub export_libs: Vec<LibraryRef>,
    /// Symbols, index 0 included.
    pub symbols: Vec<Symbol>,
    /// Locations of packed relative relocations, before applying the load bias.
    pub relr: Vec<u64>,
    /// Relocations.
    pub rela: Vec<Rela>,
    /// PLT relocations.
    pub jmprel: Vec<Rela>,
    /// The PLT's global offset table.
    pub pltgot: Option<u64>,
    /// `DT_INIT`.
    pub init: Option<u64>,
    /// `DT_FINI`.
    pub fini: Option<u64>,
    /// `DT_PREINIT_ARRAY` address and size in bytes.
    pub preinit_array: Option<(u64, u64)>,
    /// `DT_INIT_ARRAY` address and size in bytes.
    pub init_array: Option<(u64, u64)>,
    /// `DT_FINI_ARRAY` address and size in bytes.
    pub fini_array: Option<(u64, u64)>,
}

/// An imported or exported symbol resolved to its library and module.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Binding<'a> {
    /// The symbol.
    pub symbol: &'a Symbol,
    /// The split name.
    pub nid: NidName,
    /// The library name, when the tables name its id.
    pub library: Option<&'a str>,
    /// The module name, when the tables name its id.
    pub module: Option<&'a str>,
}

impl Dynamic {
    fn library(libs: &[LibraryRef], id: u16) -> Option<&str> {
        libs.iter().find(|l| l.id == id).map(|l| l.name.as_str())
    }

    fn module_name(&self, id: u16) -> Option<&str> {
        self.needed_modules
            .iter()
            .chain(self.module.iter())
            .find(|m| m.id == id)
            .map(|m| m.name.as_str())
    }

    /// The undefined symbols in NID form, with library and module names.
    pub fn imports(&self) -> Vec<Binding<'_>> {
        self.symbols
            .iter()
            .filter(|s| !s.defined())
            .filter_map(|s| {
                let nid = s.nid?;
                Some(Binding {
                    symbol: s,
                    nid,
                    library: Self::library(&self.import_libs, nid.library),
                    module: self.module_name(nid.module),
                })
            })
            .collect()
    }

    /// The defined global or weak symbols in NID form, with library names.
    pub fn exports(&self) -> Vec<Binding<'_>> {
        self.symbols
            .iter()
            .filter(|s| s.defined() && s.bind != 0)
            .filter_map(|s| {
                let nid = s.nid?;
                Some(Binding {
                    symbol: s,
                    nid,
                    library: Self::library(&self.export_libs, nid.library),
                    module: self.module_name(nid.module),
                })
            })
            .collect()
    }
}

/// The process parameter of an executable (`PT_SCE_PROCPARAM`).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ProcParam {
    /// Size of the structure in bytes.
    pub size: u64,
    /// Magic; [`PROC_PARAM_MAGIC`] on files seen so far.
    pub magic: u32,
    /// Number of entries after the header.
    pub entries: u32,
    /// SDK version the program was built with.
    pub sdk_version: u64,
}

/// A decrypted Sony ELF64 file.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SonyElf {
    /// `e_type`.
    pub e_type: u16,
    /// `EI_OSABI`.
    pub os_abi: u8,
    /// `EI_ABIVERSION`.
    pub abi_version: u8,
    /// Entry point.
    pub entry: u64,
    /// Program headers in file order.
    pub segments: Vec<Segment>,
    /// The dynamic section, when the file has one.
    pub dynamic: Option<Dynamic>,
    /// The process parameter, when the file has one.
    pub proc_param: Option<ProcParam>,
    /// `PT_SCE_MODULE_PARAM` bytes, when the file has them.
    pub module_param: Option<Vec<u8>>,
    /// `PT_SCE_COMMENT` bytes, when the file has them.
    pub comment: Option<Vec<u8>>,
    /// `PT_SCE_VERSION` bytes, when the file has them.
    pub version: Option<Vec<u8>>,
}

impl SonyElf {
    /// Reads a decrypted Sony ELF64. A SELF or SPRX container is refused
    /// with [`Error::Encrypted`].
    /// coverage: orbis/formats elf.header elf.segments
    pub fn parse(b: &[u8]) -> Result<SonyElf> {
        Self::from_file(&crate::fself::ElfFile::plain(b))
    }

    /// Parses an ELF with contiguous or sparse segment storage.
    ///
    /// # Errors
    ///
    /// As [`Self::parse`], including references to unbacked ranges.
    pub fn from_file(file: &crate::fself::ElfFile<'_>) -> Result<SonyElf> {
        let b = file.headers;
        match container(b) {
            Container::Elf => {}
            Container::SelfPs4 | Container::SelfPs5 => return Err(Error::Encrypted),
            Container::Unknown => return format("no ELF magic"),
        }
        slice(b, 0, EHDR_LEN, "ELF header")?;
        if b[4] != 2 {
            return format("not a 64-bit ELF");
        }
        if b[5] != 1 {
            return format("not little-endian");
        }
        let e_type = u16_at(b, 0x10, "e_type")?;
        let machine = u16_at(b, 0x12, "e_machine")?;
        if machine != EM_X86_64 {
            return format(format!("e_machine {machine:#x} is not x86-64"));
        }
        let entry = u64_at(b, 0x18, "e_entry")?;
        let phoff = u64_at(b, 0x20, "e_phoff")?;
        let phentsize = u64::from(u16_at(b, 0x36, "e_phentsize")?);
        let phnum = u64::from(u16_at(b, 0x38, "e_phnum")?);
        if phnum != 0 && phentsize != PHDR_LEN {
            return format(format!("program header size {phentsize}, want 56"));
        }
        let mut segments = Vec::new();
        for i in 0..phnum {
            let at = phoff
                .checked_add(i * PHDR_LEN)
                .ok_or_else(|| Error::Format("program header offset overflows".into()))?;
            slice(b, at, PHDR_LEN, "program header")?;
            segments.push(Segment {
                kind: u32_at(b, at, "p_type")?,
                flags: u32_at(b, at + 4, "p_flags")?,
                offset: u64_at(b, at + 8, "p_offset")?,
                vaddr: u64_at(b, at + 16, "p_vaddr")?,
                filesz: u64_at(b, at + 32, "p_filesz")?,
                memsz: u64_at(b, at + 40, "p_memsz")?,
                align: u64_at(b, at + 48, "p_align")?,
            });
        }
        let raw = |kind: u32, what: &'static str| -> Result<Option<Vec<u8>>> {
            segments
                .iter()
                .find(|s| s.kind == kind)
                .map(|s| file.range(s.offset, s.filesz, what).map(<[u8]>::to_vec))
                .transpose()
        };
        let proc_param = segments
            .iter()
            .find(|s| s.kind == PT_SCE_PROCPARAM)
            .map(|s| read_proc_param(file, s))
            .transpose()?;
        let mut elf = SonyElf {
            e_type,
            os_abi: b[7],
            abi_version: b[8],
            entry,
            dynamic: None,
            proc_param,
            module_param: raw(PT_SCE_MODULE_PARAM, "module parameter")?,
            comment: raw(PT_SCE_COMMENT, "comment segment")?,
            version: raw(PT_SCE_VERSION, "version segment")?,
            segments,
        };
        elf.dynamic = elf.read_dynamic(file)?;
        Ok(elf)
    }

    /// Whether `e_type` is one of the Sony types.
    pub fn is_sony_type(&self) -> bool {
        matches!(
            self.e_type,
            ET_SCE_EXEC | ET_SCE_RELEXEC | ET_SCE_STUBLIB | ET_SCE_DYNEXEC | ET_SCE_DYNAMIC
        )
    }

    /// Whether the file is a module (PRX) rather than a program.
    pub fn is_module(&self) -> bool {
        self.e_type == ET_SCE_DYNAMIC || self.e_type == ET_SCE_STUBLIB
    }

    /// The first segment of type `kind`.
    pub fn segment(&self, kind: u32) -> Option<&Segment> {
        self.segments.iter().find(|s| s.kind == kind)
    }

    /// The file offset of `len` bytes at virtual address `addr`, when one
    /// load segment holds them in its file bytes.
    pub fn file_offset(&self, addr: u64, len: u64) -> Option<u64> {
        self.segments
            .iter()
            .filter(|s| s.kind == PT_LOAD)
            .find(|s| {
                addr >= s.vaddr
                    && addr.checked_add(len).is_some_and(|end| {
                        s.vaddr
                            .checked_add(s.filesz)
                            .is_some_and(|limit| end <= limit)
                    })
            })
            .and_then(|s| s.offset.checked_add(addr - s.vaddr))
    }

    /// coverage: orbis/formats elf.dynamic elf.dynlibdata elf.standard-tables elf.modules elf.libraries
    fn read_dynamic(&self, b: &crate::fself::ElfFile<'_>) -> Result<Option<Dynamic>> {
        let Some(seg) = self.segment(PT_DYNAMIC) else {
            return Ok(None);
        };
        let dynamic = b.range(seg.offset, seg.filesz, "dynamic table")?;
        if !seg.filesz.is_multiple_of(DYN_LEN) {
            return format("partial dynamic entry");
        }
        let n = seg.filesz / DYN_LEN;
        let mut entries = Vec::new();
        for i in 0..n {
            let at = i * DYN_LEN;
            let tag = u64_at(dynamic, at, "dynamic entry")?;
            let val = u64_at(dynamic, at + 8, "dynamic entry")?;
            if tag == dt::NULL {
                break;
            }
            entries.push((tag, val));
        }
        let get = |t: u64| entries.iter().find(|e| e.0 == t).map(|e| e.1);
        let all = |t: u64| entries.iter().filter(move |e| e.0 == t).map(|e| e.1);
        let ps5 = |t: u64| match t {
            dt::SCE_ORIGINAL_FILENAME => dt::SCE_ORIGINAL_FILENAME_PS5,
            dt::SCE_MODULE_INFO => dt::SCE_MODULE_INFO_PS5,
            dt::SCE_NEEDED_MODULE => dt::SCE_NEEDED_MODULE_PS5,
            dt::SCE_EXPORT_LIB => dt::SCE_EXPORT_LIB_PS5,
            dt::SCE_IMPORT_LIB => dt::SCE_IMPORT_LIB_PS5,
            _ => t,
        };
        let get_either = |t: u64| get(t).or_else(|| get(ps5(t)));
        let all_either = |t: u64| {
            entries
                .iter()
                .filter(move |e| e.0 == t || e.0 == ps5(t))
                .map(|e| e.1)
        };
        let dyndata = self
            .segment(PT_SCE_DYNLIBDATA)
            .map(|s| b.range(s.offset, s.filesz, "dynamic library data"))
            .transpose()?;
        let in_dyndata = |off: u64, len: u64, what: &'static str| -> Result<&[u8]> {
            let d = dyndata.ok_or(Error::Range {
                what,
                offset: off,
                len,
            })?;
            slice(d, off, len, what)
        };
        let by_addr = |addr: u64, len: u64, what: &'static str| -> Result<&[u8]> {
            let off = self.file_offset(addr, len).ok_or(Error::Range {
                what,
                offset: addr,
                len,
            })?;
            b.range(off, len, what)
        };
        let table = |sce: u64,
                     sce_size: u64,
                     std: u64,
                     std_size: Option<u64>,
                     what: &'static str|
         -> Result<Option<(&[u8], Layout)>> {
            if let (Some(off), Some(len)) = (get(sce), get(sce_size)) {
                return Ok(Some((in_dyndata(off, len, what)?, Layout::Dynlibdata)));
            }
            if let (Some(addr), Some(len)) = (get(std), std_size.and_then(get)) {
                return Ok(Some((by_addr(addr, len, what)?, Layout::Standard)));
            }
            Ok(None)
        };
        let strtab = table(
            dt::SCE_STRTAB,
            dt::SCE_STRSZ,
            dt::STRTAB,
            Some(dt::STRSZ),
            "string table",
        )?;
        let layout = strtab.map(|t| t.1);
        let strs: &[u8] = strtab.map_or(&[], |t| t.0);
        let name = |off: u64| cstr_at(strs, off, "string table name");
        let mut d = Dynamic {
            layout,
            ..Dynamic::default()
        };
        for v in all(dt::NEEDED) {
            d.needed.push(name(v)?);
        }
        d.soname = get(dt::SONAME).map(name).transpose()?;
        d.rpath = get(dt::RPATH).map(name).transpose()?;
        d.runpath = get(dt::RUNPATH).map(name).transpose()?;
        d.original_filename = get_either(dt::SCE_ORIGINAL_FILENAME)
            .map(name)
            .transpose()?;
        d.fingerprint = get(dt::SCE_FINGERPRINT)
            .map(|o| slice(strs, o, 20, "fingerprint").map(<[u8]>::to_vec))
            .transpose()?;
        let module = |v: u64| -> Result<ModuleRef> {
            Ok(ModuleRef {
                name: name(v & 0xFFFF_FFFF)?,
                minor: (v >> 32) as u8,
                major: (v >> 40) as u8,
                id: (v >> 48) as u16,
            })
        };
        d.module = get_either(dt::SCE_MODULE_INFO).map(module).transpose()?;
        for v in all_either(dt::SCE_NEEDED_MODULE) {
            d.needed_modules.push(module(v)?);
        }
        let library = |v: u64, attr_tag: u64| -> Result<LibraryRef> {
            let id = (v >> 48) as u16;
            Ok(LibraryRef {
                name: name(v & 0xFFFF_FFFF)?,
                version: (v >> 32) as u16,
                id,
                attr: all(attr_tag)
                    .find(|a| (a >> 48) as u16 == id)
                    .map(|a| a & 0xFFFF_FFFF_FFFF),
            })
        };
        for v in all_either(dt::SCE_IMPORT_LIB) {
            d.import_libs.push(library(v, dt::SCE_IMPORT_LIB_ATTR)?);
        }
        for v in all_either(dt::SCE_EXPORT_LIB) {
            d.export_libs.push(library(v, dt::SCE_EXPORT_LIB_ATTR)?);
        }
        for (tag, expected) in [
            (dt::RELAENT, RELA_LEN),
            (dt::SCE_RELAENT, RELA_LEN),
            (dt::SYMENT, SYM_LEN),
            (dt::SCE_SYMENT, SYM_LEN),
            (dt::PLTREL, dt::RELA),
            (dt::SCE_PLTREL, dt::RELA),
        ] {
            if all(tag).any(|value| value != expected) {
                return format(format!(
                    "unsupported dynamic tag {tag:#x} value; want {expected}"
                ));
            }
        }
        let relr_tags = [dt::RELR, dt::RELRSZ, dt::RELRENT];
        if relr_tags.iter().any(|&tag| get(tag).is_some()) {
            if relr_tags.iter().any(|&tag| all(tag).count() != 1) {
                return format("incomplete or duplicate RELR tags");
            }
            let (Some(addr), Some(size), Some(8)) =
                (get(dt::RELR), get(dt::RELRSZ), get(dt::RELRENT))
            else {
                return format("invalid RELR entry size");
            };
            if !size.is_multiple_of(8) {
                return format("partial RELR entry");
            }
            d.relr = read_relr(by_addr(addr, size, "packed relative relocations")?)?;
        }
        let rela = table(
            dt::SCE_RELA,
            dt::SCE_RELASZ,
            dt::RELA,
            Some(dt::RELASZ),
            "relocations",
        )?;
        d.rela = rela
            .map(|t| read_relas(t.0))
            .transpose()?
            .unwrap_or_default();
        let jmprel = table(
            dt::SCE_JMPREL,
            dt::SCE_PLTRELSZ,
            dt::JMPREL,
            Some(dt::PLTRELSZ),
            "PLT relocations",
        )?;
        d.jmprel = jmprel
            .map(|t| read_relas(t.0))
            .transpose()?
            .unwrap_or_default();
        let declared = get(dt::SYMTABSZ);
        if declared.is_some()
            && (all(dt::SYMTABSZ).count() != 1
                || all(dt::SYMTAB).count() != 1
                || get(dt::SCE_SYMTAB).is_some())
        {
            return format("missing or ambiguous DT_SYMTAB for DT_SYMTABSZ");
        }
        let symtab = match (get(dt::SCE_SYMTAB), get(dt::SCE_SYMTABSZ)) {
            (Some(off), Some(len)) => Some(in_dyndata(off, len, "symbol table")?),
            _ => match get(dt::SYMTAB) {
                Some(addr) => {
                    let required = d
                        .rela
                        .iter()
                        .chain(&d.jmprel)
                        .map(|r| u64::from(r.sym) + 1)
                        .max()
                        .unwrap_or(1);
                    let chains = self.hash_nchain(b, &get)?;
                    let len = if let Some(size) = declared {
                        if !size.is_multiple_of(SYM_LEN)
                            || size / SYM_LEN < required
                            || chains.is_some_and(|n| n != size / SYM_LEN)
                        {
                            return format("inconsistent DT_SYMTABSZ");
                        }
                        size
                    } else {
                        required.max(chains.unwrap_or(0)) * SYM_LEN
                    };
                    Some(by_addr(addr, len, "symbol table")?)
                }
                None => None,
            },
        };
        if let Some(t) = symtab {
            d.symbols = read_symbols(t, strs)?;
        }
        d.pltgot = get(dt::SCE_PLTGOT).or_else(|| get(dt::PLTGOT));
        d.init = get(dt::INIT);
        d.fini = get(dt::FINI);
        let pair = |a: u64, s: u64| get(a).zip(get(s));
        d.preinit_array = pair(dt::PREINIT_ARRAY, dt::PREINIT_ARRAYSZ);
        d.init_array = pair(dt::INIT_ARRAY, dt::INIT_ARRAYSZ);
        d.fini_array = pair(dt::FINI_ARRAY, dt::FINI_ARRAYSZ);
        d.entries = entries;
        Ok(Some(d))
    }

    fn hash_nchain(
        &self,
        b: &crate::fself::ElfFile<'_>,
        get: &dyn Fn(u64) -> Option<u64>,
    ) -> Result<Option<u64>> {
        let Some(addr) = get(dt::HASH) else {
            return Ok(None);
        };
        let range = |len| Error::Range {
            what: "ELF hash table",
            offset: addr,
            len,
        };
        let off = self.file_offset(addr, 8).ok_or_else(|| range(8))?;
        let header = b.range(off, 8, "ELF hash header")?;
        let buckets = u64::from(u32_at(header, 0, "hash nbucket")?);
        let chains = u64::from(u32_at(header, 4, "hash nchain")?);
        let len = 8 + 4 * (buckets + chains);
        let start = self.file_offset(addr, len).ok_or_else(|| range(len))?;
        b.range(start, len, "ELF hash table")?;
        Ok(Some(chains))
    }
}

/// coverage: orbis/formats elf.procparam
fn read_proc_param(b: &crate::fself::ElfFile<'_>, s: &Segment) -> Result<ProcParam> {
    let p = b.range(s.offset, s.filesz, "process parameter")?;
    Ok(ProcParam {
        size: u64_at(p, 0, "process parameter size")?,
        magic: u32_at(p, 8, "process parameter magic")?,
        entries: u32_at(p, 12, "process parameter entries")?,
        sdk_version: u64_at(p, 16, "process parameter SDK version")?,
    })
}

fn read_relr(bytes: &[u8]) -> Result<Vec<u64>> {
    let (entries, tail) = bytes.as_chunks::<8>();
    if !tail.is_empty() {
        return format("partial RELR entry");
    }
    let mut offsets = Vec::new();
    let mut cursor = None;
    for entry in entries.iter().copied().map(u64::from_le_bytes) {
        if entry & 1 == 0 {
            if offsets.try_reserve(1).is_err() {
                return format("cannot allocate RELR destinations");
            }
            offsets.push(entry);
            cursor = entry.checked_add(8);
        } else {
            let Some(start) = cursor else {
                return format("RELR bitmap has no valid base address");
            };
            cursor = start.checked_add(63 * 8);
            if cursor.is_none() {
                return format("RELR bitmap range overflows");
            }
            let mut bits = entry >> 1;
            if offsets.try_reserve(bits.count_ones() as usize).is_err() {
                return format("cannot allocate RELR destinations");
            }
            while bits != 0 {
                offsets.push(start + 8 * u64::from(bits.trailing_zeros()));
                bits &= bits - 1;
            }
        }
    }
    offsets.sort_unstable();
    if offsets.windows(2).any(|w| w[1] - w[0] < 8) {
        return format("overlapping RELR destinations");
    }
    Ok(offsets)
}

/// coverage: orbis/formats elf.relocations
fn read_relas(t: &[u8]) -> Result<Vec<Rela>> {
    let (records, tail) = t.as_chunks::<{ RELA_LEN as usize }>();
    if !tail.is_empty() {
        return format("partial relocation record");
    }
    Ok(records
        .iter()
        .map(|c| {
            let w = |i: usize| {
                let mut a = [0; 8];
                a.copy_from_slice(&c[i..i + 8]);
                u64::from_le_bytes(a)
            };
            let info = w(8);
            Rela {
                offset: w(0),
                kind: info as u32,
                sym: (info >> 32) as u32,
                addend: w(16) as i64,
            }
        })
        .collect())
}

/// coverage: orbis/formats elf.symbols nid.decode
fn read_symbols(t: &[u8], strs: &[u8]) -> Result<Vec<Symbol>> {
    let mut out = Vec::new();
    if !t.len().is_multiple_of(SYM_LEN as usize) {
        return format("partial symbol record");
    }
    for i in 0..t.len() as u64 / SYM_LEN {
        let at = i * SYM_LEN;
        let name_off = u64::from(u32_at(t, at, "symbol name")?);
        let info = t[(at + 4) as usize];
        let name = if name_off == 0 && strs.is_empty() {
            String::new()
        } else {
            cstr_at(strs, name_off, "symbol name")?
        };
        out.push(Symbol {
            nid: NidName::parse(&name),
            name,
            bind: info >> 4,
            kind: info & 15,
            shndx: u16_at(t, at + 6, "symbol section")?,
            value: u64_at(t, at + 8, "symbol value")?,
            size: u64_at(t, at + 16, "symbol size")?,
        });
    }
    Ok(out)
}
