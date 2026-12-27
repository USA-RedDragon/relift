//! Mach-O: 64-bit little-endian files and the fat (universal) container
//! that holds one per architecture.
//!
//! A thin file is read from its load commands: segments and sections, the
//! symbol table, the libraries it links, the entry (`LC_MAIN` or the
//! program counter of `LC_UNIXTHREAD`), the function starts table and the
//! chained fixups. The fixups become [`Relocation`]s: a rebase is
//! [`RelocKind::Relative`] with the target address as the addend, a bind
//! is [`RelocKind::JumpSlot`] of an entry of [`Object::dynamic_symbols`],
//! which lists the imports in fixup order after the empty symbol.
//!
//! The bytes a load command points at are found through a [`Source`]: the
//! file itself for a file on disk, or the mapped memory of a dyld shared
//! cache for an image inside one, whose offsets are those of its own
//! subcache file and are turned into addresses through its segments.

use std::borrow::Cow;

use crate::{
    Binding, Dynamic, Error, Format, Kind, Machine, Object, Perm, RelocKind, RelocTable,
    Relocation, Section, SectionKind, Segment, Symbol, SymbolKind, WordSize, err,
};

const MH_MAGIC_64: u32 = 0xfeed_facf;
const FAT_MAGIC: u32 = 0xcafe_babe;
const FAT_MAGIC_64: u32 = 0xcafe_babf;

/// The CPU type of 64-bit Arm.
pub const CPU_TYPE_ARM64: u32 = 0x0100_000c;
/// The CPU type of x86-64.
pub const CPU_TYPE_X86_64: u32 = 0x0100_0007;
/// The CPU subtype of arm64e (pointer authentication ABI).
pub const CPU_SUBTYPE_ARM64E: u32 = 2;
/// The CPU subtype of x86-64h (Haswell and later).
pub const CPU_SUBTYPE_X86_64_H: u32 = 8;
const CPU_SUBTYPE_MASK: u32 = 0x00ff_ffff;

/// The file type of an executable.
pub const MH_EXECUTE: u32 = 2;
/// The file type of a dynamic library.
pub const MH_DYLIB: u32 = 6;
/// The file type of the dynamic linker.
pub const MH_DYLINKER: u32 = 7;
/// The file type of a bundle.
pub const MH_BUNDLE: u32 = 8;
const MH_PIE: u32 = 0x0020_0000;

const LC_REQ_DYLD: u32 = 0x8000_0000;
const LC_SYMTAB: u32 = 0x2;
const LC_UNIXTHREAD: u32 = 0x5;
const LC_LOAD_DYLIB: u32 = 0xc;
const LC_ID_DYLIB: u32 = 0xd;
const LC_LOAD_DYLINKER: u32 = 0xe;
const LC_ID_DYLINKER: u32 = 0xf;
const LC_SEGMENT_64: u32 = 0x19;
const LC_UUID: u32 = 0x1b;
const LC_RPATH: u32 = 0x1c | LC_REQ_DYLD;
const LC_LOAD_WEAK_DYLIB: u32 = 0x18 | LC_REQ_DYLD;
const LC_REEXPORT_DYLIB: u32 = 0x1f | LC_REQ_DYLD;
const LC_LAZY_LOAD_DYLIB: u32 = 0x20;
const LC_LOAD_UPWARD_DYLIB: u32 = 0x23 | LC_REQ_DYLD;
const LC_DYLD_INFO: u32 = 0x22;
const LC_DYLD_INFO_ONLY: u32 = 0x22 | LC_REQ_DYLD;
const LC_FUNCTION_STARTS: u32 = 0x26;
const LC_MAIN: u32 = 0x28 | LC_REQ_DYLD;
const LC_BUILD_VERSION: u32 = 0x32;
const LC_VERSION_MIN_MACOSX: u32 = 0x24;
const LC_VERSION_MIN_IPHONEOS: u32 = 0x25;
const LC_ENCRYPTION_INFO_64: u32 = 0x2c;
const LC_DYLD_EXPORTS_TRIE: u32 = 0x33 | LC_REQ_DYLD;
const LC_DYLD_CHAINED_FIXUPS: u32 = 0x34 | LC_REQ_DYLD;

const S_ZEROFILL: u32 = 0x1;
const S_MOD_INIT_FUNC_POINTERS: u32 = 0x9;
const S_MOD_TERM_FUNC_POINTERS: u32 = 0xa;
const S_GB_ZEROFILL: u32 = 0xc;
const S_THREAD_LOCAL_REGULAR: u32 = 0x11;
const S_THREAD_LOCAL_ZEROFILL: u32 = 0x12;
const S_THREAD_LOCAL_VARIABLES: u32 = 0x13;
const S_INIT_FUNC_OFFSETS: u32 = 0x16;
const S_ATTR_PURE_INSTRUCTIONS: u32 = 0x8000_0000;
const S_ATTR_SOME_INSTRUCTIONS: u32 = 0x400;

const N_STAB: u8 = 0xe0;
const N_TYPE: u8 = 0x0e;
const N_EXT: u8 = 0x01;
const N_SECT: u8 = 0x0e;
const N_UNDF: u8 = 0x0;
const N_WEAK_DEF: u16 = 0x80;
const N_WEAK_REF: u16 = 0x40;

const VM_PROT_READ: u32 = 1;
const VM_PROT_WRITE: u32 = 2;
const VM_PROT_EXECUTE: u32 = 4;

fn u16_at(b: &[u8], o: usize) -> Option<u16> {
    Some(u16::from_le_bytes(
        b.get(o..o.checked_add(2)?)?.try_into().ok()?,
    ))
}

fn u32_at(b: &[u8], o: usize) -> Option<u32> {
    Some(u32::from_le_bytes(
        b.get(o..o.checked_add(4)?)?.try_into().ok()?,
    ))
}

fn u64_at(b: &[u8], o: usize) -> Option<u64> {
    Some(u64::from_le_bytes(
        b.get(o..o.checked_add(8)?)?.try_into().ok()?,
    ))
}

fn be32_at(b: &[u8], o: usize) -> Option<u32> {
    Some(u32::from_be_bytes(
        b.get(o..o.checked_add(4)?)?.try_into().ok()?,
    ))
}

fn be64_at(b: &[u8], o: usize) -> Option<u64> {
    Some(u64::from_be_bytes(
        b.get(o..o.checked_add(8)?)?.try_into().ok()?,
    ))
}

fn cstr(table: &[u8], at: usize) -> Option<String> {
    let rest = table.get(at..)?;
    let end = rest.iter().position(|&b| b == 0).unwrap_or(rest.len());
    Some(String::from_utf8_lossy(&rest[..end]).into_owned())
}

fn name16(b: &[u8], o: usize) -> String {
    b.get(o..o + 16).map_or_else(String::new, |n| {
        let end = n.iter().position(|&c| c == 0).unwrap_or(16);
        String::from_utf8_lossy(&n[..end]).into_owned()
    })
}

/// Reads an unsigned LEB128 number at `*at`, moving `*at` past it.
pub fn uleb(b: &[u8], at: &mut usize) -> Option<u64> {
    let mut v = 0u64;
    let mut shift = 0;
    loop {
        let byte = *b.get(*at)?;
        *at += 1;
        if shift < 64 {
            v |= u64::from(byte & 0x7f) << shift;
        }
        shift += 7;
        if byte & 0x80 == 0 {
            return Some(v);
        }
    }
}

/// Whether `bytes` start with the magic number of a thin 64-bit
/// little-endian Mach-O file.
pub fn is_macho(bytes: &[u8]) -> bool {
    u32_at(bytes, 0) == Some(MH_MAGIC_64)
}

/// Whether `bytes` start with the magic number of a fat file.
pub fn is_fat(bytes: &[u8]) -> bool {
    matches!(be32_at(bytes, 0), Some(FAT_MAGIC | FAT_MAGIC_64))
        && be32_at(bytes, 4).is_some_and(|n| n > 0)
}

/// One architecture's file inside a fat file.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Slice {
    /// The CPU type.
    pub cpu_type: u32,
    /// The CPU subtype, without the capability bits.
    pub cpu_subtype: u32,
    /// Where the thin file starts in the fat file.
    pub offset: u64,
    /// Its size in bytes.
    pub size: u64,
}

impl Slice {
    /// The architecture's name as Apple's tools spell it.
    pub fn arch_name(&self) -> String {
        arch_name(self.cpu_type, self.cpu_subtype)
    }
}

/// The architecture name of a CPU type and subtype as Apple's tools spell
/// it (`arm64`, `arm64e`, `x86_64`, `x86_64h`).
pub fn arch_name(cpu_type: u32, cpu_subtype: u32) -> String {
    match (cpu_type, cpu_subtype & CPU_SUBTYPE_MASK) {
        (CPU_TYPE_ARM64, CPU_SUBTYPE_ARM64E) => "arm64e".into(),
        (CPU_TYPE_ARM64, _) => "arm64".into(),
        (CPU_TYPE_X86_64, CPU_SUBTYPE_X86_64_H) => "x86_64h".into(),
        (CPU_TYPE_X86_64, _) => "x86_64".into(),
        (t, s) => format!("cpu{t:#x}/{s}"),
    }
}

/// The slices of a fat file, in the file's order.
///
/// # Errors
///
/// The bytes are not a fat file or a slice lies outside them.
pub fn fat_slices(file: &[u8]) -> Result<Vec<Slice>, Error> {
    let wide = match be32_at(file, 0) {
        Some(FAT_MAGIC) => false,
        Some(FAT_MAGIC_64) => true,
        _ => return err("not a fat file"),
    };
    let Some(n) = be32_at(file, 4) else {
        return err("the fat header is cut short");
    };
    let entry = if wide { 32 } else { 20 };
    let mut out = Vec::new();
    for i in 0..n as usize {
        let at = 8 + i * entry;
        let field = |k: usize| be32_at(file, at + k);
        let (Some(cpu_type), Some(cpu_subtype)) = (field(0), field(4)) else {
            return err("the fat header is cut short");
        };
        let (offset, size) = if wide {
            (be64_at(file, at + 8), be64_at(file, at + 16))
        } else {
            (field(8).map(u64::from), field(12).map(u64::from))
        };
        let (Some(offset), Some(size)) = (offset, size) else {
            return err("the fat header is cut short");
        };
        if offset
            .checked_add(size)
            .is_none_or(|e| e > file.len() as u64)
        {
            return err(format!("slice {i} lies outside the file"));
        }
        out.push(Slice {
            cpu_type,
            cpu_subtype: cpu_subtype & CPU_SUBTYPE_MASK,
            offset,
            size,
        });
    }
    Ok(out)
}

/// The thin file of a slice.
pub fn slice_bytes<'a>(file: &'a [u8], s: &Slice) -> &'a [u8] {
    &file[s.offset as usize..(s.offset + s.size) as usize]
}

/// The thin files a file holds with their slices: the file itself for a
/// thin file, each slice for a fat one.
///
/// # Errors
///
/// The bytes are neither a thin 64-bit Mach-O file nor a fat file.
pub fn thin_files(file: &[u8]) -> Result<Vec<(Slice, &[u8])>, Error> {
    if is_fat(file) {
        return Ok(fat_slices(file)?
            .into_iter()
            .map(|s| (s, slice_bytes(file, &s)))
            .collect());
    }
    if !is_macho(file) {
        return err("not a Mach-O file");
    }
    let (Some(cpu_type), Some(cpu_subtype)) = (u32_at(file, 4), u32_at(file, 8)) else {
        return err("the Mach-O header is cut short");
    };
    Ok(vec![(
        Slice {
            cpu_type,
            cpu_subtype: cpu_subtype & CPU_SUBTYPE_MASK,
            offset: 0,
            size: file.len() as u64,
        },
        file,
    )])
}

/// Where a load command's bytes are: the file, or an image's memory.
pub trait Source {
    /// `size` bytes at file offset `offset`.
    fn bytes(&self, offset: u64, size: u64) -> Option<Cow<'_, [u8]>>;

    /// The bytes of segment `seg` (`size` of them): by its file offset,
    /// unless the source knows its memory by address.
    fn segment(&self, seg: &SegmentCommand, size: u64) -> Option<Cow<'_, [u8]>> {
        self.bytes(seg.fileoff, size)
    }
}

impl Source for [u8] {
    fn bytes(&self, offset: u64, size: u64) -> Option<Cow<'_, [u8]>> {
        let start = usize::try_from(offset).ok()?;
        self.get(start..start.checked_add(usize::try_from(size).ok()?)?)
            .map(Cow::Borrowed)
    }
}

/// How a library is linked.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LinkKind {
    /// `LC_LOAD_DYLIB`.
    Normal,
    /// `LC_LOAD_WEAK_DYLIB`: missing is allowed.
    Weak,
    /// `LC_REEXPORT_DYLIB`: its exports are this file's.
    Reexport,
    /// `LC_LOAD_UPWARD_DYLIB`.
    Upward,
    /// `LC_LAZY_LOAD_DYLIB`.
    Lazy,
}

/// A library a file links.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Dylib {
    /// Its install name.
    pub name: String,
    /// How it is linked.
    pub kind: LinkKind,
    /// The current version it was linked against.
    pub current_version: u32,
    /// Its compatibility version.
    pub compat_version: u32,
}

/// A segment as the load command describes it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SegmentCommand {
    /// The name, such as `__TEXT`.
    pub name: String,
    /// The address.
    pub vmaddr: u64,
    /// The size in memory.
    pub vmsize: u64,
    /// The file offset of its bytes.
    pub fileoff: u64,
    /// The bytes in the file.
    pub filesize: u64,
    /// The most access it may ever have.
    pub maxprot: u32,
    /// The access it starts with.
    pub initprot: u32,
}

/// A raw section entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SectionCommand {
    /// The segment name.
    pub segment: String,
    /// The section name.
    pub name: String,
    /// The address.
    pub addr: u64,
    /// The size.
    pub size: u64,
    /// The file offset.
    pub offset: u32,
    /// The type and attributes.
    pub flags: u32,
}

/// A chained-fixup location.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Fixup {
    /// A pointer to `target` (an address); `auth` holds the signing
    /// (key, address diversity, diversity) of an authenticated one.
    Rebase {
        /// The address of the pointer.
        at: u64,
        /// The address it points to.
        target: u64,
        /// The signing of an authenticated pointer.
        auth: Option<(u8, bool, u16)>,
    },
    /// A pointer to import `import` plus `addend`.
    Bind {
        /// The address of the pointer.
        at: u64,
        /// The import's index.
        import: u32,
        /// The addend.
        addend: i64,
        /// The signing of an authenticated pointer.
        auth: Option<(u8, bool, u16)>,
    },
}

/// One import of the chained fixups.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Import {
    /// The symbol name.
    pub name: String,
    /// The library ordinal: 1-based into [`MachO::dylibs`], 0 this file, -1
    /// the main executable, -2 a flat lookup, -3 a weak lookup.
    pub ordinal: i32,
    /// Whether the import may be missing.
    pub weak: bool,
    /// The addend the import table names.
    pub addend: i64,
}

/// What a thin Mach-O file says beyond the neutral [`Object`].
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct MachO {
    /// The neutral view.
    pub object: Object,
    /// The CPU type.
    pub cpu_type: u32,
    /// The CPU subtype without capability bits.
    pub cpu_subtype: u32,
    /// The file type (`MH_EXECUTE`, `MH_DYLIB`, ...).
    pub file_type: u32,
    /// The header flags.
    pub flags: u32,
    /// The size of the header and load commands.
    pub header_size: u64,
    /// Every segment command, `__PAGEZERO` included, in file order.
    pub segment_commands: Vec<SegmentCommand>,
    /// Every section, in file order.
    pub section_commands: Vec<SectionCommand>,
    /// The libraries it links, in ordinal order.
    pub dylibs: Vec<Dylib>,
    /// Its own install name (`LC_ID_DYLIB`).
    pub install_name: Option<String>,
    /// The dynamic linker it names (`LC_LOAD_DYLINKER`).
    pub dylinker: Option<String>,
    /// Its run paths (`LC_RPATH`).
    pub rpaths: Vec<String>,
    /// `LC_UUID`.
    pub uuid: Option<[u8; 16]>,
    /// `LC_BUILD_VERSION`: platform, minimum OS, SDK.
    pub build_version: Option<(u32, u32, u32)>,
    /// `LC_VERSION_MIN_MACOSX` or `LC_VERSION_MIN_IPHONEOS` of an older
    /// file: platform (1 macOS, 2 iOS), minimum OS, SDK.
    pub version_min: Option<(u32, u32, u32)>,
    /// `LC_ENCRYPTION_INFO_64`: `cryptoff`, `cryptsize`, `cryptid`.
    pub encryption: Option<(u32, u32, u32)>,
    /// The function starts table, as addresses.
    pub function_starts: Vec<u64>,
    /// Whether the entry is `LC_UNIXTHREAD`'s program counter.
    pub unix_thread: bool,
    /// The chained fixups' imports.
    pub imports: Vec<Import>,
    /// Every chained fixup location.
    pub fixups: Vec<Fixup>,
    /// The chained pointer format of the first fixed-up segment.
    pub pointer_format: Option<u16>,
    /// Whether the file has classic rebase and bind opcodes
    /// (`LC_DYLD_INFO`), which this reader does not decode.
    pub dyld_info: bool,
    /// The exports trie: file offset and size.
    pub exports_trie: Option<(u64, u64)>,
    /// The initializer offsets (`__init_offsets`) as addresses.
    pub init_offsets: Vec<u64>,
}

impl MachO {
    /// The address of the header: the start of the segment whose file
    /// offset is 0 (`__TEXT`).
    pub fn header_address(&self) -> u64 {
        self.segment_commands
            .iter()
            .find(|s| s.fileoff == 0 && s.filesize > 0)
            .map_or(0, |s| s.vmaddr)
    }

    /// The address a file offset of the file loads at.
    pub fn offset_address(&self, offset: u64) -> Option<u64> {
        self.segment_commands
            .iter()
            .find(|s| offset >= s.fileoff && offset - s.fileoff < s.filesize.max(1))
            .map(|s| s.vmaddr + (offset - s.fileoff))
    }

    /// The architecture name.
    pub fn arch_name(&self) -> String {
        arch_name(self.cpu_type, self.cpu_subtype)
    }

    /// The exported symbols of the exports trie: name, address (for a
    /// regular export) or `None` (a re-export or a stub with resolver), and
    /// the export flags.
    pub fn exports(&self, src: &(impl Source + ?Sized)) -> Vec<(String, Option<u64>, u64)> {
        let Some((off, size)) = self.exports_trie else {
            return Vec::new();
        };
        let Some(trie) = src.bytes(off, size) else {
            return Vec::new();
        };
        let base = self.header_address();
        let mut out = Vec::new();
        let mut stack = vec![(0usize, String::new())];
        let mut seen = vec![0u8; trie.len().div_ceil(8)];
        while let Some((node, prefix)) = stack.pop() {
            let bit = 1 << (node % 8);
            if node >= trie.len() || seen[node / 8] & bit != 0 {
                continue;
            }
            seen[node / 8] |= bit;
            let mut at = node;
            let Some(term) = uleb(&trie, &mut at) else {
                continue;
            };
            let Some(children) = usize::try_from(term).ok().and_then(|n| at.checked_add(n)) else {
                continue;
            };
            if term > 0 {
                let mut p = at;
                let flags = uleb(&trie, &mut p).unwrap_or(0);
                let kind = flags & 3;
                let addr = if flags & 8 != 0 || kind == 2 {
                    None
                } else {
                    uleb(&trie, &mut p).map(|v| base.wrapping_add(v))
                };
                out.push((prefix.clone(), addr, flags));
            }
            let mut at = children;
            let Some(&n) = trie.get(at) else {
                continue;
            };
            at += 1;
            for _ in 0..n {
                let Some(rest) = trie.get(at..) else {
                    break;
                };
                let Some(end) = rest.iter().position(|&c| c == 0) else {
                    break;
                };
                let edge = String::from_utf8_lossy(&rest[..end]).into_owned();
                at += end + 1;
                let Some(child) = uleb(&trie, &mut at) else {
                    break;
                };
                stack.push((child as usize, format!("{prefix}{edge}")));
            }
        }
        out.sort();
        out
    }
}

/// The access rights of VM protection bits.
pub fn perm_of(prot: u32) -> Perm {
    Perm {
        read: prot & VM_PROT_READ != 0,
        write: prot & VM_PROT_WRITE != 0,
        exec: prot & VM_PROT_EXECUTE != 0,
    }
}

/// Reads the thin 64-bit Mach-O file `file`.
///
/// # Errors
///
/// As [`parse_from`].
pub fn parse(file: &[u8]) -> Result<Object, Error> {
    parse_macho(file).map(|m| m.object)
}

/// Reads the thin 64-bit Mach-O file `file` with its Mach-O facts.
///
/// # Errors
///
/// As [`parse_from`].
pub fn parse_macho(file: &[u8]) -> Result<MachO, Error> {
    parse_from(file, file)
}

/// Reads a thin 64-bit Mach-O whose header and load commands are
/// `header` and whose other bytes come from `src` by file offset.
///
/// # Errors
///
/// The bytes are not a thin little-endian 64-bit Mach-O file, a load
/// command is cut short, or a table it names lies outside the source.
pub fn parse_from(header: &[u8], src: &(impl Source + ?Sized)) -> Result<MachO, Error> {
    if !is_macho(header) || header.len() < 32 {
        return err("not a 64-bit Mach-O file");
    }
    let cpu_type = u32_at(header, 4).unwrap_or(0);
    let cpu_subtype = u32_at(header, 8).unwrap_or(0) & CPU_SUBTYPE_MASK;
    let file_type = u32_at(header, 12).unwrap_or(0);
    let ncmds = u32_at(header, 16).unwrap_or(0);
    let sizeofcmds = u32_at(header, 20).unwrap_or(0) as usize;
    let flags = u32_at(header, 24).unwrap_or(0);
    if header.len() < 32 + sizeofcmds {
        return err("the load commands are cut short");
    }
    let machine = match cpu_type {
        CPU_TYPE_ARM64 => Machine::Aarch64,
        CPU_TYPE_X86_64 => Machine::X86_64,
        t => Machine::Other(t),
    };
    let mut m = MachO {
        object: Object {
            format: Format::MachO,
            big_endian: false,
            machine,
            word_size: WordSize::Bits64,
            kind: if file_type == MH_EXECUTE && flags & MH_PIE == 0 {
                Kind::Fixed
            } else {
                Kind::Relocatable
            },
            entry: 0,
            segments: Vec::new(),
            sections: Vec::new(),
            symbols: Vec::new(),
            dynamic_symbols: Vec::new(),
            dynamic: None,
            relocations: Vec::new(),
            tls: None,
            interpreter: None,
            program_headers: None,
            unwind: None,
            stack_size: 0,
            bias: 0,
            exec_stack: false,
            gnu_stack: None,
            bti: false,
            flags: 0,
            arm_cpu_arch: None,
            mips_fp_abi: None,
        },
        cpu_type,
        cpu_subtype,
        file_type,
        flags,
        header_size: 32 + sizeofcmds as u64,
        segment_commands: Vec::new(),
        section_commands: Vec::new(),
        dylibs: Vec::new(),
        install_name: None,
        dylinker: None,
        rpaths: Vec::new(),
        uuid: None,
        build_version: None,
        version_min: None,
        encryption: None,
        function_starts: Vec::new(),
        unix_thread: false,
        imports: Vec::new(),
        fixups: Vec::new(),
        pointer_format: None,
        dyld_info: false,
        exports_trie: None,
        init_offsets: Vec::new(),
    };
    let mut entryoff = None;
    let mut thread_pc = None;
    let mut symtab = None;
    let mut starts = None;
    let mut chained = None;
    let mut at = 32usize;
    for _ in 0..ncmds {
        let (Some(cmd), Some(size)) = (u32_at(header, at), u32_at(header, at + 4)) else {
            return err("a load command is cut short");
        };
        let size = size as usize;
        if size < 8 || at + size > 32 + sizeofcmds {
            return err(format!("load command {cmd:#x} has a bad size {size}"));
        }
        let c = &header[at..at + size];
        let f32 = |o: usize| u32_at(c, o).unwrap_or(0);
        let f64 = |o: usize| u64_at(c, o).unwrap_or(0);
        let lc_str = |o: usize| cstr(c, f32(o) as usize).unwrap_or_default();
        match cmd {
            LC_SEGMENT_64 => {
                let seg = SegmentCommand {
                    name: name16(c, 8),
                    vmaddr: f64(24),
                    vmsize: f64(32),
                    fileoff: f64(40),
                    filesize: f64(48),
                    maxprot: f32(56),
                    initprot: f32(60),
                };
                let nsects = f32(64) as usize;
                for i in 0..nsects {
                    let s = 72 + i * 80;
                    if s + 80 > c.len() {
                        return err("a section is cut short");
                    }
                    m.section_commands.push(SectionCommand {
                        name: name16(c, s),
                        segment: name16(c, s + 16),
                        addr: f64(s + 32),
                        size: f64(s + 40),
                        offset: f32(s + 48),
                        flags: f32(s + 64),
                    });
                }
                m.segment_commands.push(seg);
            }
            LC_SYMTAB => symtab = Some((f32(8), f32(12), f32(16), f32(20))),
            LC_UNIXTHREAD => {
                let flavor = f32(8);
                thread_pc = match (cpu_type, flavor) {
                    (CPU_TYPE_X86_64, 4) => u64_at(c, 16 + 16 * 8),
                    (CPU_TYPE_ARM64, 6) => u64_at(c, 16 + 32 * 8),
                    _ => None,
                };
            }
            LC_LOAD_DYLIB | LC_LOAD_WEAK_DYLIB | LC_REEXPORT_DYLIB | LC_LAZY_LOAD_DYLIB
            | LC_LOAD_UPWARD_DYLIB => m.dylibs.push(Dylib {
                name: lc_str(8),
                kind: match cmd {
                    LC_LOAD_WEAK_DYLIB => LinkKind::Weak,
                    LC_REEXPORT_DYLIB => LinkKind::Reexport,
                    LC_LOAD_UPWARD_DYLIB => LinkKind::Upward,
                    LC_LAZY_LOAD_DYLIB => LinkKind::Lazy,
                    _ => LinkKind::Normal,
                },
                current_version: f32(16),
                compat_version: f32(20),
            }),
            LC_ID_DYLIB => m.install_name = Some(lc_str(8)),
            LC_LOAD_DYLINKER => m.dylinker = Some(lc_str(8)),
            LC_ID_DYLINKER => m.install_name = Some(lc_str(8)),
            LC_RPATH => m.rpaths.push(lc_str(8)),
            LC_UUID => m.uuid = c.get(8..24).and_then(|u| u.try_into().ok()),
            LC_MAIN => {
                entryoff = Some(f64(8));
                m.object.stack_size = f64(16);
            }
            LC_BUILD_VERSION => m.build_version = Some((f32(8), f32(12), f32(16))),
            LC_VERSION_MIN_MACOSX => m.version_min = Some((1, f32(8), f32(12))),
            LC_VERSION_MIN_IPHONEOS => m.version_min = Some((2, f32(8), f32(12))),
            LC_ENCRYPTION_INFO_64 => m.encryption = Some((f32(8), f32(12), f32(16))),
            LC_FUNCTION_STARTS => starts = Some((f32(8), f32(12))),
            LC_DYLD_CHAINED_FIXUPS => chained = Some((f32(8), f32(12))),
            LC_DYLD_EXPORTS_TRIE => m.exports_trie = Some((u64::from(f32(8)), u64::from(f32(12)))),
            LC_DYLD_INFO | LC_DYLD_INFO_ONLY => {
                m.dyld_info = f32(12) > 0 || f32(20) > 0 || f32(28) > 0;
                if f32(44) > 0 {
                    m.exports_trie = Some((u64::from(f32(40)), u64::from(f32(44))));
                }
            }
            _ => {}
        }
        at += size;
    }
    let base = m.header_address();
    for s in &m.segment_commands {
        if s.vmsize == 0 || (s.initprot == 0 && s.maxprot == 0) {
            continue;
        }
        let data = if s.filesize > 0 {
            src.segment(s, s.filesize.min(s.vmsize))
                .ok_or_else(|| Error(format!("segment {} lies outside the file", s.name)))?
                .into_owned()
        } else {
            Vec::new()
        };
        m.object.segments.push(Segment {
            addr: s.vmaddr,
            mem_size: s.vmsize,
            data,
            perm: perm_of(s.initprot),
            align: 0x4000,
            offset: s.fileoff,
        });
    }
    m.object.segments.sort_by_key(|s| s.addr);
    for s in &m.section_commands {
        let kind = s.flags & 0xff;
        let code = s.flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS) != 0;
        let write = m
            .segment_commands
            .iter()
            .find(|g| g.name == s.segment)
            .is_some_and(|g| g.initprot & VM_PROT_WRITE != 0);
        m.object.sections.push(Section {
            name: format!("{},{}", s.segment, s.name),
            addr: s.addr,
            size: s.size,
            kind: match kind {
                S_ZEROFILL | S_GB_ZEROFILL | S_THREAD_LOCAL_ZEROFILL => SectionKind::Zero,
                S_MOD_INIT_FUNC_POINTERS | S_MOD_TERM_FUNC_POINTERS => SectionKind::CodeAddresses,
                _ => SectionKind::Data,
            },
            exec: code,
            write,
            tls: matches!(
                kind,
                S_THREAD_LOCAL_REGULAR | S_THREAD_LOCAL_ZEROFILL | S_THREAD_LOCAL_VARIABLES
            ),
        });
        if kind == S_INIT_FUNC_OFFSETS
            && let Some(b) = m.object.read(s.addr, s.size as usize)
        {
            m.init_offsets = b
                .as_chunks::<4>()
                .0
                .iter()
                .map(|w| base + u64::from(u32::from_le_bytes(*w)))
                .collect();
        }
        if s.segment == "__TEXT" && s.name == "__eh_frame" {
            m.object.unwind = Some((s.addr, s.size));
        }
    }
    m.object.sections.sort_by_key(|s| s.addr);
    if let Some(off) = entryoff {
        m.object.entry = base + off;
    } else if let Some(pc) = thread_pc {
        m.object.entry = pc;
        m.unix_thread = true;
    }
    if let Some((off, size)) = starts
        && size > 0
    {
        let b = src
            .bytes(u64::from(off), u64::from(size))
            .ok_or_else(|| Error("the function starts lie outside the file".into()))?;
        let mut p = 0;
        let mut addr = base;
        while p < b.len() {
            let Some(d) = uleb(&b, &mut p) else { break };
            if d == 0 {
                break;
            }
            addr += d;
            m.function_starts.push(addr);
        }
    }
    if let Some((symoff, nsyms, stroff, strsize)) = symtab
        && nsyms > 0
    {
        let table = src
            .bytes(u64::from(symoff), u64::from(nsyms) * 16)
            .ok_or_else(|| Error("the symbol table lies outside the file".into()))?;
        let strs = src
            .bytes(u64::from(stroff), u64::from(strsize))
            .ok_or_else(|| Error("the string table lies outside the file".into()))?;
        for e in table.as_chunks::<16>().0 {
            let strx = u32_at(e, 0).unwrap_or(0) as usize;
            let ty = e[4];
            let sect = e[5];
            let desc = u16_at(e, 6).unwrap_or(0);
            let value = u64_at(e, 8).unwrap_or(0);
            if ty & N_STAB != 0 {
                continue;
            }
            let name = cstr(&strs, strx).unwrap_or_default();
            let defined = ty & N_TYPE == N_SECT;
            if !defined && ty & N_TYPE != N_UNDF {
                continue;
            }
            let code = defined
                && m.section_commands
                    .get(usize::from(sect).wrapping_sub(1))
                    .is_some_and(|s| {
                        s.flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS) != 0
                    });
            m.object.symbols.push(Symbol {
                name,
                value: if defined { value } else { 0 },
                size: 0,
                kind: if code {
                    SymbolKind::Function
                } else {
                    SymbolKind::Object
                },
                bind: if ty & N_EXT == 0 {
                    Binding::Local
                } else if desc & (N_WEAK_DEF | N_WEAK_REF) != 0 {
                    Binding::Weak
                } else {
                    Binding::Global
                },
                defined,
            });
        }
    }
    if let Some((off, size)) = chained
        && size > 0
    {
        let b = src
            .bytes(u64::from(off), u64::from(size))
            .ok_or_else(|| Error("the chained fixups lie outside the file".into()))?;
        read_chained(&mut m, &b, src)?;
    }
    m.object.dynamic_symbols.push(Symbol {
        name: String::new(),
        value: 0,
        size: 0,
        kind: SymbolKind::Other,
        bind: Binding::Local,
        defined: false,
    });
    for i in &m.imports {
        m.object.dynamic_symbols.push(Symbol {
            name: i.name.clone(),
            value: 0,
            size: 0,
            kind: SymbolKind::Other,
            bind: if i.weak {
                Binding::Weak
            } else {
                Binding::Global
            },
            defined: false,
        });
    }
    for f in &m.fixups {
        m.object.relocations.push(match *f {
            Fixup::Rebase { at, target, .. } => Relocation {
                offset: at,
                kind: RelocKind::Relative,
                symbol: None,
                addend: target as i64,
                table: RelocTable::Packed,
            },
            Fixup::Bind {
                at, import, addend, ..
            } => Relocation {
                offset: at,
                kind: RelocKind::JumpSlot,
                symbol: Some(import as usize + 1),
                addend,
                table: RelocTable::Packed,
            },
        });
    }
    let mut needed: Vec<String> = m.dylibs.iter().map(|d| d.name.clone()).collect();
    needed.dedup();
    m.object.dynamic = Some(Dynamic {
        needed,
        soname: m.install_name.clone(),
        search_path: (!m.rpaths.is_empty()).then(|| m.rpaths.join(":")),
        rpath: false,
        init: None,
        fini: None,
        init_array: None,
        fini_array: None,
        preinit_array: None,
        bind_now: true,
    });
    m.object.interpreter = m.dylinker.clone();
    Ok(m)
}

fn sign_ext(v: u64, bits: u32) -> i64 {
    ((v << (64 - bits)) as i64) >> (64 - bits)
}

fn read_chained(m: &mut MachO, b: &[u8], src: &(impl Source + ?Sized)) -> Result<(), Error> {
    let h = |o| u32_at(b, o).unwrap_or(0);
    let (starts, imports_off, symbols_off, count, fmt) = (h(4), h(8), h(12), h(16), h(20));
    let base = m.header_address();
    for i in 0..count as usize {
        let (ordinal, weak, name_off, addend) = match fmt {
            1 | 2 => {
                let w = u32_at(b, imports_off as usize + i * if fmt == 1 { 4 } else { 8 })
                    .ok_or_else(|| Error("an import lies outside the fixups".into()))?;
                let addend = if fmt == 2 {
                    i64::from(u32_at(b, imports_off as usize + i * 8 + 4).unwrap_or(0) as i32)
                } else {
                    0
                };
                (
                    i32::from((w & 0xff) as u8 as i8),
                    w & 0x100 != 0,
                    w >> 9,
                    addend,
                )
            }
            3 => {
                let at = imports_off as usize + i * 16;
                let w = u64_at(b, at)
                    .ok_or_else(|| Error("an import lies outside the fixups".into()))?;
                (
                    i32::from((w & 0xffff) as u16 as i16),
                    w & 0x1_0000 != 0,
                    (w >> 32) as u32,
                    u64_at(b, at + 8).unwrap_or(0) as i64,
                )
            }
            f => return err(format!("chained imports format {f} is not known")),
        };
        m.imports.push(Import {
            name: cstr(b, symbols_off as usize + name_off as usize).unwrap_or_default(),
            ordinal,
            weak,
            addend,
        });
    }
    let seg_count = h(starts as usize) as usize;
    for si in 0..seg_count {
        let info = h(starts as usize + 4 + si * 4) as usize;
        if info == 0 {
            continue;
        }
        let s = starts as usize + info;
        let page_size = u64::from(u16_at(b, s + 4).unwrap_or(0));
        let format = u16_at(b, s + 6).unwrap_or(0);
        let seg_off = u64_at(b, s + 8).unwrap_or(0);
        let page_count = usize::from(u16_at(b, s + 20).unwrap_or(0));
        m.pointer_format.get_or_insert(format);
        let stride = match format {
            1 | 9 | 12 => 8,
            2 | 6 => 4,
            f => return err(format!("chained pointer format {f} is not known")),
        };
        for p in 0..page_count {
            let start = u16_at(b, s + 22 + p * 2).unwrap_or(0xffff);
            if start == 0xffff {
                continue;
            }
            let mut off = seg_off + p as u64 * page_size + u64::from(start);
            loop {
                let w = src
                    .bytes(off, 8)
                    .and_then(|v| u64_at(&v, 0))
                    .ok_or_else(|| Error("a fixup lies outside the file".into()))?;
                let at = m
                    .offset_address(off)
                    .ok_or_else(|| Error("a fixup lies outside every segment".into()))?;
                let (fix, next) = decode_chained(format, w, base, at);
                m.fixups.push(fix);
                if next == 0 {
                    break;
                }
                off += next * stride;
            }
        }
    }
    Ok(())
}

/// Decodes one chained pointer of `format` whose word is `w`, in an image
/// whose header is at `base`; returns the fixup and the distance to the next
/// one in strides (0 at the end of the chain).
pub fn decode_chained(format: u16, w: u64, base: u64, at: u64) -> (Fixup, u64) {
    let bits = |lo: u32, n: u32| (w >> lo) & ((1u64 << n) - 1);
    match format {
        2 | 6 => {
            let next = bits(51, 12);
            if bits(63, 1) == 1 {
                (
                    Fixup::Bind {
                        at,
                        import: bits(0, 24) as u32,
                        addend: bits(24, 8) as i64,
                        auth: None,
                    },
                    next,
                )
            } else {
                let t = bits(0, 36);
                let target = if format == 6 { base + t } else { t } | (bits(36, 8) << 56);
                (
                    Fixup::Rebase {
                        at,
                        target,
                        auth: None,
                    },
                    next,
                )
            }
        }
        _ => {
            let next = bits(51, 11);
            let auth = bits(63, 1) == 1;
            let bind = bits(62, 1) == 1;
            let signing = || Some((bits(49, 2) as u8, bits(48, 1) == 1, bits(32, 16) as u16));
            let ordinal_bits = if format == 12 { 24 } else { 16 };
            match (bind, auth) {
                (true, true) => (
                    Fixup::Bind {
                        at,
                        import: bits(0, ordinal_bits) as u32,
                        addend: 0,
                        auth: signing(),
                    },
                    next,
                ),
                (true, false) => (
                    Fixup::Bind {
                        at,
                        import: bits(0, ordinal_bits) as u32,
                        addend: sign_ext(bits(32, 19), 19),
                        auth: None,
                    },
                    next,
                ),
                (false, true) => (
                    Fixup::Rebase {
                        at,
                        target: base + bits(0, 32),
                        auth: signing(),
                    },
                    next,
                ),
                (false, false) => {
                    let t = bits(0, 43);
                    let t = if format == 1 { t } else { base + t };
                    (
                        Fixup::Rebase {
                            at,
                            target: t | (bits(43, 8) << 56),
                            auth: None,
                        },
                        next,
                    )
                }
            }
        }
    }
}
