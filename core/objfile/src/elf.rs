//! ELF: 32-bit and 64-bit files of either byte order, read from program headers,
//! the dynamic section and, when the file has them, the section table
//! and symbol table. One reader serves both classes: a [`Layout`] holds
//! the field offsets and widths of the class.

use crate::{
    Binding, Dynamic, Error, Format, Kind, Machine, Object, Perm, ProgramHeaders, RelocKind,
    RelocTable, Relocation, Section, SectionKind, Segment, Symbol, SymbolKind, Tls, WordSize, err,
};

const PT_LOAD: u32 = 1;
const PT_DYNAMIC: u32 = 2;
const PT_INTERP: u32 = 3;
const PT_NOTE: u32 = 4;
const PT_PHDR: u32 = 6;
const PT_TLS: u32 = 7;
const PT_GNU_EH_FRAME: u32 = 0x6474_e550;
const PT_GNU_STACK: u32 = 0x6474_e551;
const PT_MIPS_ABIFLAGS: u32 = 0x7000_0003;
const EF_MIPS_ABI2: u32 = 0x20;

const SHT_SYMTAB: u32 = 2;
const SHT_NOBITS: u32 = 8;
const SHT_INIT_ARRAY: u32 = 14;
const SHT_FINI_ARRAY: u32 = 15;
const SHT_PREINIT_ARRAY: u32 = 16;
const SHT_DYNSYM: u32 = 11;
const SHT_ARM_ATTRIBUTES: u32 = 0x7000_0003;
const SHF_WRITE: u64 = 1;
const SHF_ALLOC: u64 = 2;
const SHF_EXEC: u64 = 4;
const SHF_TLS: u64 = 0x400;

const DT_NULL: u64 = 0;
const DT_NEEDED: u64 = 1;
const DT_PLTRELSZ: u64 = 2;
const DT_HASH: u64 = 4;
const DT_STRTAB: u64 = 5;
const DT_SYMTAB: u64 = 6;
const DT_RELA: u64 = 7;
const DT_RELASZ: u64 = 8;
const DT_STRSZ: u64 = 10;
const DT_INIT: u64 = 12;
const DT_FINI: u64 = 13;
const DT_SONAME: u64 = 14;
const DT_RPATH: u64 = 15;
const DT_REL: u64 = 17;
const DT_RELSZ: u64 = 18;
const DT_PLTREL: u64 = 20;
const DT_JMPREL: u64 = 23;
const DT_INIT_ARRAY: u64 = 25;
const DT_FINI_ARRAY: u64 = 26;
const DT_INIT_ARRAYSZ: u64 = 27;
const DT_FINI_ARRAYSZ: u64 = 28;
const DT_RUNPATH: u64 = 29;
const DT_FLAGS: u64 = 30;
const DT_PREINIT_ARRAY: u64 = 32;
const DT_PREINIT_ARRAYSZ: u64 = 33;
const DT_RELRSZ: u64 = 35;
const DT_RELR: u64 = 36;
const DT_GNU_HASH: u64 = 0x6fff_fef5;
const DT_FLAGS_1: u64 = 0x6fff_fffb;
const DF_BIND_NOW: u64 = 8;
const DF_1_NOW: u64 = 1;

const EM_386: u16 = 3;
const EM_MIPS: u16 = 8;
const EM_X86_64: u16 = 62;
const R_X86_64_64: u32 = 1;
const R_X86_64_PC32: u32 = 2;
const R_X86_64_COPY: u32 = 5;
const R_X86_64_GLOB_DAT: u32 = 6;
const R_X86_64_JUMP_SLOT: u32 = 7;
const R_X86_64_RELATIVE: u32 = 8;
const R_X86_64_DTPMOD64: u32 = 16;
const R_X86_64_DTPOFF64: u32 = 17;
const R_X86_64_TPOFF64: u32 = 18;
const R_X86_64_TLSDESC: u32 = 36;
const R_X86_64_IRELATIVE: u32 = 37;
const EM_AARCH64: u16 = 183;
/// 32-bit PowerPC dynamic relocations (the psABI's `R_PPC_*`).
const R_PPC_ADDR32: u32 = 1;
const R_PPC_COPY: u32 = 19;
const R_PPC_GLOB_DAT: u32 = 20;
const R_PPC_JMP_SLOT: u32 = 21;
const R_PPC_RELATIVE: u32 = 22;
const R_PPC_UADDR32: u32 = 24;
const R_PPC_IRELATIVE: u32 = 248;
const R_PPC_DTPMOD32: u32 = 68;
const R_PPC_TPREL32: u32 = 73;
const R_PPC_DTPREL32: u32 = 78;
const EM_PPC: u16 = 20;
const EM_PPC64: u16 = 21;
const EM_ARM: u16 = 40;
const EM_RISCV: u16 = 243;
/// 32-bit Arm dynamic relocations (the AAELF's `R_ARM_*`).
const R_ARM_ABS32: u32 = 2;
const R_ARM_TLS_DESC: u32 = 13;
const R_ARM_TLS_DTPMOD32: u32 = 17;
const R_ARM_TLS_DTPOFF32: u32 = 18;
const R_ARM_TLS_TPOFF32: u32 = 19;
const R_ARM_COPY: u32 = 20;
const R_ARM_GLOB_DAT: u32 = 21;
const R_ARM_JUMP_SLOT: u32 = 22;
const R_ARM_RELATIVE: u32 = 23;
const R_ARM_IRELATIVE: u32 = 160;

const R_AARCH64_COPY: u32 = 1024;
const R_AARCH64_ABS64: u32 = 257;
const R_AARCH64_GLOB_DAT: u32 = 1025;
const R_AARCH64_JUMP_SLOT: u32 = 1026;
const R_AARCH64_RELATIVE: u32 = 1027;
const R_AARCH64_TLS_DTPMOD: u32 = 1028;
const R_AARCH64_TLS_DTPREL: u32 = 1029;
const R_AARCH64_TLS_TPREL: u32 = 1030;
const R_AARCH64_TLSDESC: u32 = 1031;
const R_AARCH64_IRELATIVE: u32 = 1032;

const R_386_32: u32 = 1;
const R_386_PC32: u32 = 2;
const R_386_COPY: u32 = 5;
const R_386_GLOB_DAT: u32 = 6;
const R_386_JMP_SLOT: u32 = 7;
const R_386_RELATIVE: u32 = 8;
const R_386_GOTOFF: u32 = 9;
const R_386_GOTPC: u32 = 10;
const R_386_TLS_TPOFF: u32 = 14;
const R_386_TLS_DTPMOD32: u32 = 35;
const R_386_TLS_DTPOFF32: u32 = 36;
const R_386_TLS_TPOFF32: u32 = 37;
const R_386_TLS_GOTDESC: u32 = 39;
const R_386_TLS_DESC: u32 = 41;
const R_386_IRELATIVE: u32 = 42;

/// The `N` bytes at `o`, reversed for a big-endian file so that a
/// little-endian read gives the value.
fn bytes_at<const N: usize>(b: &[u8], o: usize, big: bool) -> Option<[u8; N]> {
    let mut x: [u8; N] = b.get(o..o.checked_add(N)?)?.try_into().ok()?;
    if big {
        x.reverse();
    }
    Some(x)
}

fn u32_at(b: &[u8], o: usize) -> Option<u32> {
    bytes_at(b, o, false).map(u32::from_le_bytes)
}

fn cstr(table: &[u8], at: usize) -> Option<String> {
    let rest = table.get(at..)?;
    let end = rest.iter().position(|&b| b == 0)?;
    Some(String::from_utf8_lossy(&rest[..end]).into_owned())
}

/// The field offsets and widths of one ELF class, and its byte order.
#[derive(Clone, Copy)]
struct Layout {
    wide: bool,
    big: bool,
}

impl Layout {
    fn u16(self, b: &[u8], o: usize) -> Option<u16> {
        bytes_at(b, o, self.big).map(u16::from_le_bytes)
    }

    fn u32(self, b: &[u8], o: usize) -> Option<u32> {
        bytes_at(b, o, self.big).map(u32::from_le_bytes)
    }

    fn u64(self, b: &[u8], o: usize) -> Option<u64> {
        bytes_at(b, o, self.big).map(u64::from_le_bytes)
    }

    fn word(self) -> u64 {
        if self.wide { 8 } else { 4 }
    }

    /// The word at `o`, widened to 64 bits.
    fn at(self, b: &[u8], o: usize) -> Option<u64> {
        if self.wide {
            self.u64(b, o)
        } else {
            self.u32(b, o).map(u64::from)
        }
    }

    fn ehdr_size(self) -> usize {
        if self.wide { 64 } else { 52 }
    }

    fn phdr_size(self) -> u64 {
        if self.wide { 56 } else { 32 }
    }

    fn shdr_size(self) -> u64 {
        if self.wide { 64 } else { 40 }
    }

    fn sym_size(self) -> usize {
        if self.wide { 24 } else { 16 }
    }

    fn dyn_size(self) -> u64 {
        self.word() * 2
    }
}

struct Phdr {
    kind: u32,
    flags: u32,
    offset: u64,
    vaddr: u64,
    filesz: u64,
    memsz: u64,
    align: u64,
}

struct Shdr {
    name: u32,
    kind: u32,
    flags: u64,
    addr: u64,
    offset: u64,
    size: u64,
    link: u32,
    entsize: u64,
}

fn slice(file: &[u8], offset: u64, size: u64) -> Option<&[u8]> {
    let start = usize::try_from(offset).ok()?;
    file.get(start..start.checked_add(usize::try_from(size).ok()?)?)
}

/// Whether `bytes` start with the ELF magic number.
pub fn is_elf(bytes: &[u8]) -> bool {
    bytes.starts_with(b"\x7fELF")
}

/// Reads the 32-bit or 64-bit ELF file `file`.
///
/// # Errors
///
/// The bytes are not a well-formed executable or shared library of an ELF
/// file.
pub fn parse(file: &[u8]) -> Result<Object, Error> {
    parse_inner(file, None)
}

/// An ELF shared object and its read-only-after-relocation ranges, before rebasing.
///
/// # Errors
/// Rejects process images, version definitions and indirect functions: the embedded
/// loader cannot delegate any of them to a system interpreter.
pub fn shared(file: &[u8]) -> Result<(Object, Vec<std::ops::Range<u64>>), Error> {
    let mut seal = Vec::new();
    let o = parse_inner(file, Some(&mut seal))?;
    if o.kind != Kind::Relocatable
        || (o.entry != 0 && (o.machine != Machine::X86_64 || !o.is_code(o.entry)))
        || o.interpreter.is_some()
        || o.dynamic.as_ref().is_none_or(|d| d.preinit_array.is_some())
        || o.exec_stack
        || o.dynamic_symbols
            .iter()
            .any(|s| s.kind == SymbolKind::Indirect)
    {
        return err(
            "expected an ET_DYN library without interpreter, preinit, IFUNC or executable stack",
        );
    }
    Ok((o, seal))
}

fn parse_inner(file: &[u8], seal: Option<&mut Vec<std::ops::Range<u64>>>) -> Result<Object, Error> {
    if !is_elf(file) || file.len() < 52 {
        return err("not an ELF file");
    }
    let lay = match (file[4], file[5]) {
        (c @ (1 | 2), d @ (1 | 2)) => Layout {
            wide: c == 2,
            big: d == 2,
        },
        _ => return err("only ELF files of class 32 or 64, either byte order, are read"),
    };
    if file.len() < lay.ehdr_size() {
        return err("truncated ELF header");
    }
    let kind = match lay.u16(file, 16) {
        Some(2) => Kind::Fixed,
        Some(3) => Kind::Relocatable,
        Some(t) => {
            return err(format!(
                "ELF file type {t} is neither an executable nor a shared object"
            ));
        }
        None => return err("truncated ELF header"),
    };
    let flags = lay.u32(file, if lay.wide { 48 } else { 36 }).unwrap_or(0);
    let machine = match lay.u16(file, 18) {
        Some(EM_AARCH64) => Machine::Aarch64,
        Some(EM_386) => Machine::X86,
        Some(EM_X86_64) => Machine::X86_64,
        Some(EM_PPC) => Machine::Ppc,
        Some(EM_PPC64) => Machine::Ppc64,
        Some(EM_ARM) => Machine::Arm,
        Some(EM_MIPS) => match (lay.wide, flags & EF_MIPS_ABI2 != 0, lay.big) {
            (false, false, true) => Machine::Mips32,
            (false, false, false) => Machine::Mips32El,
            (false, true, true) => Machine::MipsN32,
            (false, true, false) => Machine::MipsN32El,
            (true, _, true) => Machine::Mips64,
            (true, _, false) => Machine::Mips64El,
        },
        Some(EM_RISCV) if !lay.big => {
            if lay.wide {
                Machine::Riscv64
            } else {
                Machine::Riscv32
            }
        }
        Some(m) => Machine::Other(u32::from(m)),
        None => return err("truncated ELF header"),
    };
    let w = lay.word() as usize;
    let h = |o: usize| {
        lay.at(file, o)
            .ok_or_else(|| Error("truncated ELF header".into()))
    };
    let entry = h(16 + 8)?;
    let (phoff, shoff) = (h(24 + w)?, h(24 + 2 * w)?);
    let sizes = 24 + 3 * w + 4 + 2;
    let phentsize = u64::from(lay.u16(file, sizes).unwrap_or(0));
    let phnum = u64::from(lay.u16(file, sizes + 2).unwrap_or(0));
    let shentsize = u64::from(lay.u16(file, sizes + 4).unwrap_or(0));
    let shnum = u64::from(lay.u16(file, sizes + 6).unwrap_or(0));
    let shstrndx = usize::from(lay.u16(file, sizes + 8).unwrap_or(0));
    if phnum > 0 && phentsize < lay.phdr_size() {
        return err("program header entries are too small");
    }
    let mut phdrs = Vec::new();
    for i in 0..phnum {
        let o = phoff
            .checked_add(i * phentsize)
            .and_then(|o| usize::try_from(o).ok())
            .map_or_else(|| err("program header offset"), Ok)?;
        let get = |k: usize| lay.at(file, o + k);
        let Some(kind) = lay.u32(file, o) else {
            return err("truncated program header table");
        };
        let fields = if lay.wide {
            let flags = lay.u32(file, o + 4);
            flags.zip(Some([get(8), get(16), get(32), get(40), get(48)]))
        } else {
            let flags = lay.u32(file, o + 24);
            flags.zip(Some([get(4), get(8), get(16), get(20), get(28)]))
        };
        let Some((
            flags,
            [
                Some(offset),
                Some(vaddr),
                Some(filesz),
                Some(memsz),
                Some(align),
            ],
        )) = fields
        else {
            return err("truncated program header table");
        };
        phdrs.push(Phdr {
            kind,
            flags,
            offset,
            vaddr,
            filesz,
            memsz,
            align,
        });
    }
    let mut segments = Vec::new();
    for p in phdrs.iter().filter(|p| p.kind == PT_LOAD) {
        if p.filesz > p.memsz {
            return err("a segment holds more bytes in the file than in memory");
        }
        let Some(data) = slice(file, p.offset, p.filesz) else {
            return err("a segment lies outside the file");
        };
        if p.vaddr.checked_add(p.memsz).is_none() {
            return err("a segment wraps the address space");
        }
        segments.push(Segment {
            addr: p.vaddr,
            mem_size: p.memsz,
            data: data.to_vec(),
            perm: Perm {
                read: p.flags & 4 != 0,
                write: p.flags & 2 != 0,
                exec: p.flags & 1 != 0,
            },
            align: p.align,
            offset: p.offset,
        });
    }
    segments.sort_by_key(|s| s.addr);
    for w in segments.windows(2) {
        if w[0].addr + w[0].mem_size > w[1].addr {
            return err("two segments overlap");
        }
    }
    let mut o = Object {
        format: Format::Elf,
        machine,
        word_size: if lay.wide {
            WordSize::Bits64
        } else {
            WordSize::Bits32
        },
        big_endian: lay.big,
        kind,
        entry,
        segments,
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
        flags,
        arm_cpu_arch: None,
        mips_fp_abi: if machine.is_mips() {
            phdrs
                .iter()
                .find(|p| p.kind == PT_MIPS_ABIFLAGS)
                .and_then(|p| slice(file, p.offset, p.filesz))
                .filter(|b| b.len() == 24 && lay.u16(b, 0) == Some(0))
                .map(|b| b[7])
        } else {
            None
        },
    };
    for p in &phdrs {
        match p.kind {
            PT_TLS => {
                o.tls = Some(Tls {
                    addr: p.vaddr,
                    file_size: p.filesz,
                    mem_size: p.memsz,
                    align: p.align.max(1),
                });
            }
            PT_INTERP => {
                let bytes = slice(file, p.offset, p.filesz).unwrap_or_default();
                o.interpreter = cstr(bytes, 0);
            }
            PT_PHDR => {
                o.program_headers = Some(ProgramHeaders {
                    addr: p.vaddr,
                    count: phnum,
                    entry_size: phentsize,
                });
            }
            PT_NOTE => {
                if let Some(notes) = slice(file, p.offset, p.filesz) {
                    o.bti |= !lay.big && notes_ask_bti(notes, lay.wide);
                }
            }
            PT_GNU_EH_FRAME => o.unwind = Some((p.vaddr, p.memsz)),
            PT_GNU_STACK => {
                o.stack_size = p.memsz;
                o.exec_stack = p.flags & 1 != 0;
                o.gnu_stack = Some(o.exec_stack);
            }
            _ => {}
        }
    }
    if o.program_headers.is_none() && phnum > 0 {
        let table = phnum * phentsize;
        o.program_headers = phdrs
            .iter()
            .find(|p| {
                p.kind == PT_LOAD && p.offset <= phoff && phoff + table <= p.offset + p.filesz
            })
            .map(|p| ProgramHeaders {
                addr: p.vaddr + (phoff - p.offset),
                count: phnum,
                entry_size: phentsize,
            });
    }
    let sections = read_sections(lay, file, shoff, shentsize, shnum, shstrndx);
    for (name, s) in &sections {
        if s.flags & SHF_ALLOC == 0 {
            continue;
        }
        let kind = match s.kind {
            SHT_NOBITS => SectionKind::Zero,
            SHT_INIT_ARRAY | SHT_FINI_ARRAY | SHT_PREINIT_ARRAY => SectionKind::CodeAddresses,
            1 => SectionKind::Data,
            _ => SectionKind::Other,
        };
        o.sections.push(Section {
            name: name.clone(),
            addr: s.addr,
            size: s.size,
            kind,
            exec: s.flags & SHF_EXEC != 0,
            write: s.flags & SHF_WRITE != 0,
            tls: s.flags & SHF_TLS != 0,
        });
    }
    o.sections.sort_by_key(|s| s.addr);
    if machine == Machine::Arm
        && let Some((_, s)) = sections.iter().find(|(_, s)| s.kind == SHT_ARM_ATTRIBUTES)
        && let Some(b) = slice(file, s.offset, s.size)
    {
        o.arm_cpu_arch = arm_cpu_arch(b);
    }
    if o.unwind.is_none()
        && let Some(s) = o.sections.iter().find(|s| s.name == ".eh_frame")
    {
        o.unwind = Some((s.addr, s.size));
    }
    if let Some((_, s)) = sections.iter().find(|(_, s)| s.kind == SHT_SYMTAB)
        && let Some((_, strtab)) = sections.get(s.link as usize)
        && let (Some(syms), Some(strs)) = (
            slice(file, s.offset, s.size),
            slice(file, strtab.offset, strtab.size),
        )
    {
        o.symbols = symbols(lay, syms, strs, false);
    }
    let dyn_symbols_section = sections.iter().find(|(_, s)| s.kind == SHT_DYNSYM);
    if let Some(d) = phdrs.iter().find(|p| p.kind == PT_DYNAMIC) {
        let embedded = seal.is_some();
        if let Some(ranges) = seal {
            for h in phdrs.iter().filter(|h| h.kind == 0x6474_e552) {
                let end = h
                    .vaddr
                    .checked_add(h.memsz)
                    .ok_or_else(|| Error("RELRO overflow".into()))?;
                ranges.push(h.vaddr..end);
            }
            for entry in slice(file, d.offset, d.filesz)
                .ok_or_else(|| Error("bad dynamic segment".into()))?
                .chunks_exact(lay.dyn_size() as usize)
            {
                let tag = lay.at(entry, 0).unwrap_or(0);
                if tag == DT_NULL {
                    break;
                }
                if tag == 0x6fff_fffc
                    || (o.machine != Machine::X86_64 && matches!(tag, 0x6fff_fff0 | 0x6fff_fffe))
                    || (tag == DT_FLAGS_1
                        && lay.at(entry, lay.word() as usize).unwrap_or(0) & 0x0800_0000 != 0)
                {
                    return err(
                        "versioned symbols and PIE are not supported in embedded libraries",
                    );
                }
            }
        }
        read_dynamic(
            lay,
            &mut o,
            d,
            dyn_symbols_section.map(|(_, s)| s),
            embedded,
        )?;
    }
    Ok(o)
}

/// `GNU_PROPERTY_AARCH64_FEATURE_1_AND`, the property that holds the feature bits every object must have.
const GNU_PROPERTY_AARCH64_FEATURE_1_AND: u32 = 0xc000_0000;
/// `GNU_PROPERTY_AARCH64_FEATURE_1_BTI`.
const GNU_PROPERTY_AARCH64_FEATURE_1_BTI: u32 = 1;
const NT_GNU_PROPERTY_TYPE_0: u32 = 5;

/// Whether the notes of a `PT_NOTE` segment hold a GNU property note whose AArch64 feature property has the BTI bit.
/// A note is `namesz`, `descsz`, `type`, the name and the descriptor, each padded to 4 bytes; the properties in the
/// descriptor are `type`, `datasz` and the data padded to 8 bytes in a 64-bit file and 4 in a 32-bit one.
fn notes_ask_bti(notes: &[u8], wide: bool) -> bool {
    let pad = |n: usize, to: usize| n.div_ceil(to) * to;
    let mut at = 0;
    while let (Some(namesz), Some(descsz), Some(kind)) = (
        u32_at(notes, at),
        u32_at(notes, at + 4),
        u32_at(notes, at + 8),
    ) {
        let (namesz, descsz) = (namesz as usize, descsz as usize);
        let name = at + 12;
        let desc = name + pad(namesz, 4);
        let Some(end) = desc.checked_add(descsz) else {
            return false;
        };
        if end > notes.len() {
            return false;
        }
        if kind == NT_GNU_PROPERTY_TYPE_0 && notes.get(name..name + namesz) == Some(b"GNU\0") {
            let props = &notes[desc..end];
            let mut p = 0;
            while let (Some(ptype), Some(size)) = (u32_at(props, p), u32_at(props, p + 4)) {
                let size = size as usize;
                if ptype == GNU_PROPERTY_AARCH64_FEATURE_1_AND
                    && size >= 4
                    && u32_at(props, p + 8)
                        .is_some_and(|f| f & GNU_PROPERTY_AARCH64_FEATURE_1_BTI != 0)
                {
                    return true;
                }
                p += 8 + pad(size, if wide { 8 } else { 4 });
            }
        }
        at = desc + pad(descsz, 4);
    }
    false
}

fn read_sections(
    lay: Layout,
    file: &[u8],
    shoff: u64,
    entsize: u64,
    num: u64,
    names: usize,
) -> Vec<(String, Shdr)> {
    if shoff == 0 || num == 0 || entsize < lay.shdr_size() {
        return Vec::new();
    }
    let mut out = Vec::new();
    for i in 0..num {
        let Some(o) = shoff
            .checked_add(i * entsize)
            .and_then(|o| usize::try_from(o).ok())
        else {
            return Vec::new();
        };
        let at = |k: usize| lay.at(file, o + k);
        let (Some(name), Some(kind)) = (lay.u32(file, o), lay.u32(file, o + 4)) else {
            return Vec::new();
        };
        let w = lay.word() as usize;
        let fields = (
            at(8),
            at(8 + w),
            at(8 + 2 * w),
            at(8 + 3 * w),
            lay.u32(file, o + 8 + 4 * w),
            at(if lay.wide { 56 } else { 36 }),
        );
        let (Some(flags), Some(addr), Some(offset), Some(size), Some(link), Some(entsize)) = fields
        else {
            return Vec::new();
        };
        out.push((
            String::new(),
            Shdr {
                name,
                kind,
                flags,
                addr,
                offset,
                size,
                link,
                entsize,
            },
        ));
    }
    let strs = out
        .get(names)
        .and_then(|(_, s)| (s.kind != SHT_NOBITS).then(|| slice(file, s.offset, s.size)))
        .flatten()
        .map(<[u8]>::to_vec)
        .unwrap_or_default();
    for (name, s) in &mut out {
        *name = cstr(&strs, s.name as usize).unwrap_or_default();
    }
    out
}

/// Qualify GNU version requirements for eager, explicit binding. A guest's
/// version index is local to that file, not a global ABI identifier.
fn qualify_imports(
    lay: Layout,
    o: &Object,
    syms: &mut [Symbol],
    strs: &[u8],
    get: &impl Fn(u64) -> Option<u64>,
) -> Result<(), Error> {
    let bad = || Error("invalid ELF version requirement".into());
    let mut at = get(0x6fff_fffe).ok_or_else(bad)?;
    let count = get(0x6fff_ffff).ok_or_else(bad)?;
    if count > 65535 {
        return Err(bad());
    }
    let mut versions = std::collections::BTreeMap::new();
    let name = |s: &[u8], i| cstr(strs, lay.u32(s, i)? as usize);
    for i in 0..count {
        let h = o.read(at, 16).ok_or_else(bad)?;
        if lay.u16(h, 0) != Some(1) {
            return Err(bad());
        }
        let module = name(h, 4).ok_or_else(bad)?;
        let n = lay.u16(h, 2).ok_or_else(bad)?;
        let mut aux = at
            .checked_add(u64::from(lay.u32(h, 8).ok_or_else(bad)?))
            .ok_or_else(bad)?;
        for j in 0..n {
            let item = o.read(aux, 16).ok_or_else(bad)?;
            let index = lay.u16(item, 6).ok_or_else(bad)?;
            let version = name(item, 8).ok_or_else(bad)?;
            if index < 2 || versions.insert(index, (module.clone(), version)).is_some() {
                return Err(bad());
            }
            let next = lay.u32(item, 12).ok_or_else(bad)?;
            if (j + 1 == n) != (next == 0) {
                return Err(bad());
            }
            aux = aux.checked_add(u64::from(next)).ok_or_else(bad)?;
        }
        let next = lay.u32(h, 12).ok_or_else(bad)?;
        if (i + 1 == count) != (next == 0) {
            return Err(bad());
        }
        at = at.checked_add(u64::from(next)).ok_or_else(bad)?;
    }
    let raw = o
        .read(get(0x6fff_fff0).ok_or_else(bad)?, syms.len() * 2)
        .ok_or_else(bad)?;
    for (i, s) in syms.iter_mut().enumerate() {
        let index = lay.u16(raw, 2 * i).ok_or_else(bad)?;
        if index > 1 {
            let (module, version) = versions.get(&index).ok_or_else(bad)?;
            if s.defined {
                return Err(bad());
            }
            s.name = format!("{module}!{}@{version}", s.name);
        }
    }
    Ok(())
}

fn read_dynamic(
    lay: Layout,
    o: &mut Object,
    p: &Phdr,
    dynsym: Option<&Shdr>,
    embedded: bool,
) -> Result<(), Error> {
    let mut tags: Vec<(u64, u64)> = Vec::new();
    let w = lay.word();
    for i in 0..p.filesz / lay.dyn_size() {
        let at = p.vaddr + i * lay.dyn_size();
        let (Some(tag), Some(val)) = (o.read_word(at), o.read_word(at + w)) else {
            return err("truncated dynamic section");
        };
        if tag == DT_NULL {
            break;
        }
        tags.push((tag, val));
    }
    let get = |t: u64| tags.iter().find(|(k, _)| *k == t).map(|(_, v)| *v);
    let pair = |a: u64, s: u64| get(a).map(|addr| (addr, get(s).unwrap_or(0)));
    let strtab = get(DT_STRTAB).zip(get(DT_STRSZ));
    let name = |off: u64| -> Option<String> {
        let (addr, size) = strtab?;
        let bytes = o.read(addr, usize::try_from(size).ok()?)?;
        cstr(bytes, usize::try_from(off).ok()?)
    };
    let d = Dynamic {
        needed: tags
            .iter()
            .filter(|(k, _)| *k == DT_NEEDED)
            .filter_map(|(_, v)| name(*v))
            .collect(),
        soname: get(DT_SONAME).and_then(name),
        search_path: get(DT_RUNPATH).or(get(DT_RPATH)).and_then(name),
        rpath: get(DT_RUNPATH).is_none() && get(DT_RPATH).is_some(),
        init: get(DT_INIT),
        fini: get(DT_FINI),
        init_array: pair(DT_INIT_ARRAY, DT_INIT_ARRAYSZ),
        fini_array: pair(DT_FINI_ARRAY, DT_FINI_ARRAYSZ),
        preinit_array: pair(DT_PREINIT_ARRAY, DT_PREINIT_ARRAYSZ),
        bind_now: get(DT_FLAGS).is_some_and(|f| f & DF_BIND_NOW != 0)
            || get(DT_FLAGS_1).is_some_and(|f| f & DF_1_NOW != 0),
    };
    if let (Some(symtab), Some((saddr, ssize))) = (get(DT_SYMTAB), strtab) {
        let ent = lay.sym_size() as u64;
        let count = if let Some(s) = dynsym {
            s.size / s.entsize.max(ent)
        } else if let Some(h) = get(DT_HASH) {
            o.read(h + 4, 4)
                .and_then(|b| lay.u32(b, 0))
                .map_or(0, u64::from)
        } else if let Some(g) = get(DT_GNU_HASH) {
            gnu_hash_count(lay, o, g, w)
        } else {
            0
        };
        let raw = o
            .read(symtab, usize::try_from(count * ent).unwrap_or(0))
            .map(<[u8]>::to_vec)
            .unwrap_or_default();
        let strs = o
            .read(saddr, usize::try_from(ssize).unwrap_or(0))
            .map(<[u8]>::to_vec)
            .unwrap_or_default();
        o.dynamic_symbols = symbols(lay, &raw, &strs, true);
        if embedded && (get(0x6fff_fff0).is_some() || get(0x6fff_fffe).is_some()) {
            let mut syms = std::mem::take(&mut o.dynamic_symbols);
            qualify_imports(lay, o, &mut syms, &strs, &get)?;
            o.dynamic_symbols = syms;
        }
    }
    let mut relocs = Vec::new();
    let machine = o.machine;
    if let Some(r) = get(DT_RELA) {
        relocs.extend(read_rel(
            lay,
            o,
            machine,
            r,
            get(DT_RELASZ).unwrap_or(0),
            true,
            RelocTable::Addend,
        ));
    }
    if let Some(r) = get(DT_REL) {
        relocs.extend(read_rel(
            lay,
            o,
            machine,
            r,
            get(DT_RELSZ).unwrap_or(0),
            false,
            RelocTable::Implicit,
        ));
    }
    if let Some(r) = get(DT_JMPREL) {
        let explicit = match get(DT_PLTREL) {
            Some(t) => t == DT_RELA,
            None => !matches!(o.machine, Machine::X86 | Machine::Arm),
        };
        relocs.extend(read_rel(
            lay,
            o,
            machine,
            r,
            get(DT_PLTRELSZ).unwrap_or(0),
            explicit,
            RelocTable::Plt,
        ));
    }
    if let Some(r) = get(DT_RELR) {
        relocs.extend(read_relr(lay, o, r, get(DT_RELRSZ).unwrap_or(0)));
    }
    o.relocations = relocs;
    o.dynamic = Some(d);
    Ok(())
}

/// The symbols of a table of entries of the class's size. The symbol
/// table of a file skips its empty first entry and the section and file
/// entries; the dynamic table keeps every entry so relocation indexes
/// address it.
fn symbols(lay: Layout, table: &[u8], strs: &[u8], dynamic: bool) -> Vec<Symbol> {
    let mut out = Vec::new();
    let ent = lay.sym_size();
    for i in 0..table.len() / ent {
        let o = i * ent;
        let name = lay.u32(table, o);
        let (info, shndx, value, size) = if lay.wide {
            (
                table.get(o + 4).copied(),
                lay.u16(table, o + 6),
                lay.u64(table, o + 8),
                lay.u64(table, o + 16),
            )
        } else {
            (
                table.get(o + 12).copied(),
                lay.u16(table, o + 14),
                lay.u32(table, o + 4).map(u64::from),
                lay.u32(table, o + 8).map(u64::from),
            )
        };
        let (Some(name), Some(info), Some(shndx), Some(value), Some(size)) =
            (name, info, shndx, value, size)
        else {
            break;
        };
        if !dynamic && (i == 0 || matches!(info & 0xf, 3 | 4)) {
            continue;
        }
        let kind = match info & 0xf {
            1 => SymbolKind::Object,
            2 => SymbolKind::Function,
            6 => SymbolKind::Tls,
            10 => SymbolKind::Indirect,
            _ => SymbolKind::Other,
        };
        let bind = match info >> 4 {
            0 => Binding::Local,
            2 => Binding::Weak,
            _ => Binding::Global,
        };
        out.push(Symbol {
            name: cstr(strs, name as usize).unwrap_or_default(),
            value,
            size,
            kind,
            bind,
            defined: shndx != 0,
        });
    }
    out
}

fn gnu_hash_count(lay: Layout, o: &Object, at: u64, word: u64) -> u64 {
    let word32 = |a: u64| o.read(a, 4).and_then(|b| lay.u32(b, 0));
    let (Some(nbuckets), Some(symoffset), Some(bloom)) =
        (word32(at), word32(at + 4), word32(at + 8))
    else {
        return 0;
    };
    let buckets = at + 16 + u64::from(bloom) * word;
    let chains = buckets + u64::from(nbuckets) * 4;
    let last = (0..u64::from(nbuckets))
        .filter_map(|i| word32(buckets + i * 4))
        .max()
        .unwrap_or(0);
    if last < symoffset {
        return u64::from(symoffset);
    }
    let mut i = u64::from(last);
    loop {
        let Some(h) = word32(chains + (i - u64::from(symoffset)) * 4) else {
            return i + 1;
        };
        i += 1;
        if h & 1 != 0 {
            return i;
        }
    }
}

/// An unsigned LEB128 number at `b[*at..]`, moving `at` past it.
fn uleb(b: &[u8], at: &mut usize) -> Option<u64> {
    let mut v = 0u64;
    for shift in (0..64).step_by(7) {
        let x = *b.get(*at)?;
        *at += 1;
        v |= u64::from(x & 0x7f) << shift;
        if x & 0x80 == 0 {
            return Some(v);
        }
    }
    None
}

/// `Tag_CPU_arch` (6) of the file attributes in the `aeabi` subsection of a
/// `.ARM.attributes` section (the AAELF's build attributes).
fn arm_cpu_arch(b: &[u8]) -> Option<u8> {
    if b.first() != Some(&b'A') {
        return None;
    }
    let mut sub = 1;
    while sub + 4 <= b.len() {
        let len = u32::from_le_bytes(b[sub..sub + 4].try_into().ok()?) as usize;
        let end = sub.checked_add(len)?.min(b.len());
        let name_end = sub + 4 + b.get(sub + 4..end)?.iter().position(|&c| c == 0)?;
        if &b[sub + 4..name_end] == b"aeabi" {
            let mut at = name_end + 1;
            while at + 5 <= end {
                let tag = b[at];
                let size = u32::from_le_bytes(b[at + 1..at + 5].try_into().ok()?) as usize;
                let stop = at.checked_add(size)?.min(end);
                if tag == 1 {
                    let mut p = at + 5;
                    while p < stop {
                        let t = uleb(b, &mut p)?;
                        if t == 4 || t == 5 || t == 67 || (t > 32 && t % 2 == 1) {
                            p += b.get(p..stop)?.iter().position(|&c| c == 0)? + 1;
                        } else {
                            let v = uleb(b, &mut p)?;
                            if t == 6 {
                                return u8::try_from(v).ok();
                            }
                        }
                    }
                }
                at = stop.max(at + 5);
            }
        }
        sub = end.max(sub + 4);
    }
    None
}

fn reloc_kind(machine: Machine, r#type: u32) -> RelocKind {
    if machine == Machine::X86 {
        return match r#type {
            R_386_32 => RelocKind::Absolute,
            R_386_PC32 => RelocKind::PcRelative,
            R_386_COPY => RelocKind::Copy,
            R_386_GLOB_DAT => RelocKind::GlobalData,
            R_386_JMP_SLOT => RelocKind::JumpSlot,
            R_386_RELATIVE => RelocKind::Relative,
            R_386_GOTOFF => RelocKind::GotOffset,
            R_386_GOTPC => RelocKind::GotPcRelative,
            R_386_TLS_TPOFF => RelocKind::TlsThreadOffset,
            R_386_TLS_DTPMOD32 => RelocKind::TlsModule,
            R_386_TLS_DTPOFF32 => RelocKind::TlsOffset,
            R_386_TLS_TPOFF32 => RelocKind::TlsThreadOffsetNegated,
            R_386_TLS_GOTDESC => RelocKind::TlsGotDescriptor,
            R_386_TLS_DESC => RelocKind::TlsDescriptor,
            R_386_IRELATIVE => RelocKind::Indirect,
            t => RelocKind::Other(t),
        };
    }
    if machine == Machine::Ppc {
        return match r#type {
            R_PPC_ADDR32 | R_PPC_UADDR32 => RelocKind::Absolute,
            R_PPC_COPY => RelocKind::Copy,
            R_PPC_GLOB_DAT => RelocKind::GlobalData,
            R_PPC_JMP_SLOT => RelocKind::JumpSlot,
            R_PPC_RELATIVE => RelocKind::Relative,
            R_PPC_DTPMOD32 => RelocKind::TlsModule,
            R_PPC_DTPREL32 => RelocKind::TlsOffset,
            R_PPC_TPREL32 => RelocKind::TlsThreadOffset,
            R_PPC_IRELATIVE => RelocKind::Indirect,
            t => RelocKind::Other(t),
        };
    }
    if machine == Machine::Arm {
        return match r#type {
            R_ARM_ABS32 => RelocKind::Absolute,
            R_ARM_COPY => RelocKind::Copy,
            R_ARM_GLOB_DAT => RelocKind::GlobalData,
            R_ARM_JUMP_SLOT => RelocKind::JumpSlot,
            R_ARM_RELATIVE => RelocKind::Relative,
            R_ARM_TLS_DTPMOD32 => RelocKind::TlsModule,
            R_ARM_TLS_DTPOFF32 => RelocKind::TlsOffset,
            R_ARM_TLS_TPOFF32 => RelocKind::TlsThreadOffset,
            R_ARM_TLS_DESC => RelocKind::TlsDescriptor,
            R_ARM_IRELATIVE => RelocKind::Indirect,
            t => RelocKind::Other(t),
        };
    }
    if machine == Machine::X86_64 {
        return match r#type {
            R_X86_64_64 => RelocKind::Absolute,
            R_X86_64_PC32 => RelocKind::PcRelative,
            R_X86_64_COPY => RelocKind::Copy,
            R_X86_64_GLOB_DAT => RelocKind::GlobalData,
            R_X86_64_JUMP_SLOT => RelocKind::JumpSlot,
            R_X86_64_RELATIVE => RelocKind::Relative,
            R_X86_64_DTPMOD64 => RelocKind::TlsModule,
            R_X86_64_DTPOFF64 => RelocKind::TlsOffset,
            R_X86_64_TPOFF64 => RelocKind::TlsThreadOffset,
            R_X86_64_TLSDESC => RelocKind::TlsDescriptor,
            R_X86_64_IRELATIVE => RelocKind::Indirect,
            t => RelocKind::Other(t),
        };
    }
    match r#type {
        R_AARCH64_RELATIVE => RelocKind::Relative,
        R_AARCH64_ABS64 => RelocKind::Absolute,
        R_AARCH64_GLOB_DAT => RelocKind::GlobalData,
        R_AARCH64_JUMP_SLOT => RelocKind::JumpSlot,
        R_AARCH64_IRELATIVE => RelocKind::Indirect,
        R_AARCH64_TLS_DTPMOD => RelocKind::TlsModule,
        R_AARCH64_TLS_DTPREL => RelocKind::TlsOffset,
        R_AARCH64_TLS_TPREL => RelocKind::TlsThreadOffset,
        R_AARCH64_TLSDESC => RelocKind::TlsDescriptor,
        R_AARCH64_COPY => RelocKind::Copy,
        t => RelocKind::Other(t),
    }
}

/// The entries of a relocation table. With `explicit` the entries carry
/// addends; without, the addend is the word at the relocated address,
/// which the file stores as the loader will find it (zero when the word
/// is not in file data, as for a copy relocation in `.bss`).
fn read_rel(
    lay: Layout,
    o: &Object,
    machine: Machine,
    at: u64,
    size: u64,
    explicit: bool,
    table: RelocTable,
) -> Vec<Relocation> {
    let w = lay.word();
    let ent = if explicit { w * 3 } else { w * 2 };
    let mut out = Vec::new();
    for i in 0..size / ent {
        let a = at + i * ent;
        let (Some(offset), Some(info)) = (o.read_word(a), o.read_word(a + w)) else {
            break;
        };
        let (sym, kind) = if lay.wide {
            ((info >> 32) as usize, info as u32)
        } else {
            ((info >> 8) as usize, (info & 0xff) as u32)
        };
        let addend = if explicit {
            let Some(v) = o.read_word(a + 2 * w) else {
                break;
            };
            if lay.wide {
                v as i64
            } else {
                i64::from(v as u32 as i32)
            }
        } else {
            o.read_word(offset).map_or(0, |v| v as i64)
        };
        out.push(Relocation {
            offset,
            kind: reloc_kind(machine, kind),
            symbol: (sym != 0).then_some(sym),
            addend,
            table,
        });
    }
    out
}

fn read_relr(lay: Layout, o: &Object, at: u64, size: u64) -> Vec<Relocation> {
    let w = lay.word();
    let bits = w * 8;
    let mut out = Vec::new();
    let mut next = 0u64;
    let mut add = |offset: u64| {
        if let Some(v) = o.read_word(offset) {
            out.push(Relocation {
                offset,
                kind: RelocKind::Relative,
                symbol: None,
                addend: v as i64,
                table: RelocTable::Packed,
            });
        }
    };
    for i in 0..size / w {
        let Some(e) = o.read_word(at + i * w) else {
            break;
        };
        if e & 1 == 0 {
            add(e);
            next = e + w;
        } else {
            for bit in 1..bits {
                if e >> bit & 1 == 1 {
                    add(next + (bit - 1) * w);
                }
            }
            next += (bits - 1) * w;
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::SeedKind;
    use crate::synth::{Builder, SectionSpec, SegmentSpec, SymbolSpec};

    fn words(w: &[u64]) -> Vec<u8> {
        w.iter().flat_map(|x| x.to_le_bytes()).collect()
    }

    fn text(addr: u64) -> SegmentSpec {
        SegmentSpec {
            addr,
            data: [0x1f, 0x20, 0x03, 0xd5].repeat(64),
            mem_size: 256,
            flags: 5,
        }
    }

    #[test]
    fn a_static_executable_has_segments_entry_and_symbols() {
        let b = Builder {
            entry: 0x1000,
            segments: vec![
                text(0x1000),
                SegmentSpec {
                    addr: 0x2000,
                    data: vec![1, 2, 3],
                    mem_size: 0x100,
                    flags: 6,
                },
            ],
            stack: Some(0x80_0000),
            sections: vec![SectionSpec {
                name: ".text".into(),
                kind: 1,
                flags: 6,
                addr: 0x1000,
                size: 256,
            }],
            symbols: vec![SymbolSpec {
                name: "main".into(),
                value: 0x1010,
                size: 8,
                kind: 2,
                bind: 1,
            }],
            ..Builder::default()
        };
        let o = parse(&b.build()).expect("parses");
        assert_eq!(o.kind, Kind::Fixed);
        assert_eq!(o.machine, Machine::Aarch64);
        assert_eq!(o.entry, 0x1000);
        assert_eq!(o.segments.len(), 2);
        assert!(o.segments[0].perm.exec && !o.segments[0].perm.write);
        assert!(o.segments[1].perm.write);
        assert_eq!(o.read(0x2001, 2), Some(&[2u8, 3][..]));
        assert_eq!(o.stack_size, 0x80_0000);
        assert!(!o.exec_stack);
        assert_eq!(o.functions().len(), 1);
        assert_eq!(o.functions()[0].name, "main");
        assert!(o.is_code(0x1010));
        assert!(!o.is_code(0x2000));
        let seeds = o.seeds();
        assert_eq!(
            seeds.iter().map(|s| (s.addr, s.kind)).collect::<Vec<_>>(),
            [(0x1000, SeedKind::Entry), (0x1010, SeedKind::Symbol)]
        );
        assert_eq!(
            o.image(1 << 20).expect("image").bytes.len(),
            0x2003 - 0x1000
        );
        assert!(o.image(16).is_err());
    }

    #[test]
    fn a_file_without_sections_takes_code_from_executable_segments() {
        let b = Builder {
            entry: 0x1004,
            segments: vec![text(0x1000)],
            ..Builder::default()
        };
        let o = parse(&b.build()).expect("parses");
        assert!(o.sections.is_empty());
        assert!(o.is_code(0x10fc));
        assert!(!o.is_code(0x1100));
    }

    fn dynamic_file() -> Vec<u8> {
        dynamic_file_with(true, None)
    }

    fn dynamic_file_with(shared: bool, pointer: Option<u64>) -> Vec<u8> {
        let strtab = b"\0libc.so\0main\0puts\0";
        let mut sym = vec![0u8; 24];
        for (name, info, shndx, value) in [(9u32, 0x12u8, 1u16, 0x1010u64), (14, 0x12, 0, 0)] {
            sym.extend_from_slice(&name.to_le_bytes());
            sym.push(info);
            sym.push(0);
            sym.extend_from_slice(&shndx.to_le_bytes());
            sym.extend_from_slice(&value.to_le_bytes());
            sym.extend_from_slice(&0u64.to_le_bytes());
        }
        let mut data = vec![0u8; 0x400];
        let mut put = |at: usize, b: &[u8]| data[at..at + b.len()].copy_from_slice(b);
        put(0x100, strtab);
        put(0x120, &sym);
        let rela: Vec<u8> = [
            [0x2008u64, 1027, 0x1020],
            [0x2010, (2u64 << 32) | 1025, 0],
            [0x2018, 1032, 0x1030],
        ]
        .iter()
        .flat_map(|r| words(r))
        .collect();
        put(0x180, &rela);
        put(0x1e0, &words(&[0x1040, 0]));
        put(0x1f0, &[1, 0, 0, 0, 3, 0, 0, 0]);
        put(0x200, &words(&[0x2008, 0b101]));
        let dynamic = words(&[
            1,
            1,
            5,
            0x2100,
            6,
            0x2120,
            10,
            strtab.len() as u64,
            7,
            0x2180,
            8,
            72,
            36,
            0x2200,
            35,
            16,
            25,
            0x21e0,
            27,
            8,
            12,
            0x1040,
            4,
            0x21f0,
            0,
            0,
        ]);
        put(0x300, &dynamic);
        if let Some(p) = pointer {
            put(0x380, &p.to_le_bytes());
        }
        let b = Builder {
            shared,
            entry: 0x1000,
            segments: vec![
                text(0x1000),
                SegmentSpec {
                    addr: 0x2000,
                    data,
                    mem_size: 0x400,
                    flags: 6,
                },
            ],
            dynamic: Some((0x2300, 16 * 14)),
            interpreter: Some("/lib/ld.so".into()),
            tls: Some((0x2000, 8, 16, 8)),
            ..Builder::default()
        };
        b.build()
    }

    #[test]
    fn the_dynamic_section_gives_needed_libraries_symbols_and_relocations() {
        let mut o = parse(&dynamic_file()).expect("parses");
        assert_eq!(o.kind, Kind::Relocatable);
        assert_eq!(o.interpreter.as_deref(), Some("/lib/ld.so"));
        assert_eq!(o.tls.map(|t| (t.mem_size, t.align)), Some((16, 8)));
        let d = o.dynamic.clone().expect("dynamic");
        assert_eq!(d.needed, ["libc.so"]);
        assert_eq!(d.init, Some(0x1040));
        assert_eq!(o.dynamic_symbols.len(), 3);
        assert_eq!(o.dynamic_symbols[1].name, "main");
        assert!(o.dynamic_symbols[1].defined);
        assert_eq!(o.exports().count(), 1);
        assert_eq!(
            o.imports().map(|s| s.name.as_str()).collect::<Vec<_>>(),
            ["puts"]
        );
        let kinds: Vec<RelocKind> = o.relocations.iter().map(|r| r.kind).collect();
        assert_eq!(
            kinds,
            [
                RelocKind::Relative,
                RelocKind::GlobalData,
                RelocKind::Indirect,
                RelocKind::Relative,
                RelocKind::Relative
            ]
        );
        assert_eq!(o.relocations[1].symbol, Some(2));
        let packed: Vec<u64> = o
            .relocations
            .iter()
            .filter(|r| r.table == RelocTable::Packed)
            .map(|r| r.offset)
            .collect();
        assert_eq!(packed, [0x2008, 0x2018]);
        let before: Vec<u64> = o.seeds().iter().map(|s| s.addr).collect();
        assert_eq!(before, [0x1000, 0x1010, 0x1020, 0x1030, 0x1040]);
        o.rebase(0x10_0000).expect("moves");
        assert_eq!(o.entry, 0x10_1000);
        assert_eq!(o.segments[1].addr, 0x10_2000);
        let after: Vec<u64> = o.seeds().iter().map(|s| s.addr).collect();
        assert_eq!(
            after,
            before.iter().map(|a| a + 0x10_0000).collect::<Vec<_>>()
        );
    }

    #[test]
    fn a_fixed_executable_with_relocations_seeds_the_code_pointers_in_its_data() {
        let o = parse(&dynamic_file_with(false, Some(0x1050))).expect("parses");
        assert_eq!(o.kind, Kind::Fixed);
        assert!(!o.relocations.is_empty());
        let seeds: Vec<u64> = o.seeds().iter().map(|s| s.addr).collect();
        assert!(seeds.contains(&0x1050), "{seeds:x?}");
        let pic = parse(&dynamic_file_with(true, Some(0x1050))).expect("parses");
        let seeds: Vec<u64> = pic.seeds().iter().map(|s| s.addr).collect();
        assert!(
            !seeds.contains(&0x1050),
            "a relocatable file's relocations name its pointers: {seeds:x?}"
        );
    }

    #[test]
    fn a_fixed_executable_does_not_move() {
        let b = Builder {
            entry: 0x1000,
            segments: vec![text(0x1000)],
            ..Builder::default()
        };
        let mut o = parse(&b.build()).expect("parses");
        assert!(o.rebase(0x1000).is_err());
        assert!(o.rebase(0).is_ok());
    }

    #[test]
    fn malformed_files_are_refused() {
        assert!(parse(b"MZ").is_err());
        assert!(parse(&[0x7f, b'E', b'L', b'F', 1, 1, 1, 0]).is_err());
        let good = Builder {
            entry: 0x1000,
            segments: vec![text(0x1000)],
            ..Builder::default()
        }
        .build();
        assert!(parse(&good[..good.len() - 100]).is_err());
        let mut bad = good.clone();
        bad[16] = 1;
        assert!(parse(&bad).is_err());
        let other = Builder {
            machine: 42,
            entry: 0x1000,
            segments: vec![text(0x1000)],
            ..Builder::default()
        };
        assert_eq!(
            parse(&other.build()).expect("parses").machine,
            Machine::Other(42)
        );
    }

    #[test]
    fn every_i386_relocation_type_maps_to_a_kind() {
        let m = Machine::X86;
        let table = [
            (R_386_32, RelocKind::Absolute),
            (R_386_PC32, RelocKind::PcRelative),
            (R_386_COPY, RelocKind::Copy),
            (R_386_GLOB_DAT, RelocKind::GlobalData),
            (R_386_JMP_SLOT, RelocKind::JumpSlot),
            (R_386_RELATIVE, RelocKind::Relative),
            (R_386_GOTOFF, RelocKind::GotOffset),
            (R_386_GOTPC, RelocKind::GotPcRelative),
            (R_386_TLS_TPOFF, RelocKind::TlsThreadOffset),
            (R_386_TLS_DTPMOD32, RelocKind::TlsModule),
            (R_386_TLS_DTPOFF32, RelocKind::TlsOffset),
            (R_386_TLS_TPOFF32, RelocKind::TlsThreadOffsetNegated),
            (R_386_TLS_GOTDESC, RelocKind::TlsGotDescriptor),
            (R_386_TLS_DESC, RelocKind::TlsDescriptor),
            (R_386_IRELATIVE, RelocKind::Indirect),
            (200, RelocKind::Other(200)),
        ];
        for (t, k) in table {
            assert_eq!(reloc_kind(m, t), k, "type {t}");
        }
        assert_eq!(reloc_kind(Machine::Aarch64, 8), RelocKind::Other(8));
    }

    #[test]
    fn every_x86_64_relocation_type_maps_to_a_kind() {
        let table = [
            (R_X86_64_64, RelocKind::Absolute),
            (R_X86_64_PC32, RelocKind::PcRelative),
            (R_X86_64_COPY, RelocKind::Copy),
            (R_X86_64_GLOB_DAT, RelocKind::GlobalData),
            (R_X86_64_JUMP_SLOT, RelocKind::JumpSlot),
            (R_X86_64_RELATIVE, RelocKind::Relative),
            (R_X86_64_DTPMOD64, RelocKind::TlsModule),
            (R_X86_64_DTPOFF64, RelocKind::TlsOffset),
            (R_X86_64_TPOFF64, RelocKind::TlsThreadOffset),
            (R_X86_64_TLSDESC, RelocKind::TlsDescriptor),
            (R_X86_64_IRELATIVE, RelocKind::Indirect),
            (200, RelocKind::Other(200)),
        ];
        for (t, k) in table {
            assert_eq!(reloc_kind(Machine::X86_64, t), k, "type {t}");
        }
    }

    #[test]
    fn an_x86_64_elf_header_names_the_machine() {
        let b = Builder {
            machine: 62,
            entry: 0x1000,
            segments: vec![text(0x1000)],
            ..Builder::default()
        };
        assert_eq!(parse(&b.build()).expect("parses").machine, Machine::X86_64);
    }

    fn put32(v: &mut [u8], at: usize, vals: &[u32]) {
        for (i, x) in vals.iter().enumerate() {
            v[at + i * 4..at + i * 4 + 4].copy_from_slice(&x.to_le_bytes());
        }
    }

    /// A minimal `ET_DYN` ELF32 file: one RW load segment at 0x1000 that
    /// holds the dynamic section, string and symbol tables, a `.rel.dyn`
    /// with an implicit-addend entry of each runtime kind and a packed
    /// relative table.
    fn elf32_dynamic() -> Vec<u8> {
        let mut f = vec![0u8; 52 + 2 * 32 + 0x400];
        f[..16].copy_from_slice(b"\x7fELF\x01\x01\x01\0\0\0\0\0\0\0\0\0");
        f[16..20].copy_from_slice(&[3, 0, 3, 0]);
        put32(&mut f, 20, &[1, 0x1000, 52, 0]);
        f[40..42].copy_from_slice(&52u16.to_le_bytes());
        f[42..44].copy_from_slice(&32u16.to_le_bytes());
        f[44..46].copy_from_slice(&2u16.to_le_bytes());
        let base = 52 + 64;
        put32(
            &mut f,
            52,
            &[1, base as u32, 0x1000, 0x1000, 0x400, 0x400, 6, 0x1000],
        );
        put32(
            &mut f,
            84,
            &[2, base as u32 + 0x300, 0x1300, 0x1300, 0x60, 0x60, 6, 4],
        );
        let put = |f: &mut Vec<u8>, at: usize, b: &[u8]| {
            f[base + at..base + at + b.len()].copy_from_slice(b)
        };
        let strtab = b"\0libz.so.1\0sym\0";
        put(&mut f, 0x100, strtab);
        let mut syms = vec![0u8; 16];
        syms.extend_from_slice(&[11, 0, 0, 0, 0x10, 0x10, 0, 0, 0x10, 0, 0, 0, 0x12, 0, 1, 0]);
        put(&mut f, 0x120, &syms);
        let rel: Vec<u32> = vec![
            0x1200,
            8,
            0x1204,
            (1 << 8) | 1,
            0x1208,
            (1 << 8) | 6,
            0x120c,
            (1 << 8) | 7,
            0x1210,
            (1 << 8) | 35,
            0x1214,
            (1 << 8) | 36,
            0x1218,
            37,
            0x121c,
            14,
            0x1220,
            42,
            0x1224,
            41,
            0x1228,
            (1 << 8) | 5,
            0x122c,
            2,
        ];
        let mut raw = Vec::new();
        for w in &rel {
            raw.extend_from_slice(&w.to_le_bytes());
        }
        put(&mut f, 0x140, &raw);
        put(&mut f, 0x1c0, &[1, 0, 0, 0, 2, 0, 0, 0]);
        put(&mut f, 0x200, &0x1100u32.to_le_bytes());
        put(&mut f, 0x204, &0x2222u32.to_le_bytes());
        let relr = [0x1230u32, 0b101];
        let mut rr = Vec::new();
        for w in &relr {
            rr.extend_from_slice(&w.to_le_bytes());
        }
        put(&mut f, 0x1a0, &rr);
        let dynamic = [
            1u32,
            1,
            5,
            0x1100,
            6,
            0x1120,
            10,
            strtab.len() as u32,
            17,
            0x1140,
            18,
            96,
            36,
            0x11a0,
            35,
            8,
            15,
            11,
            4,
            0x11c0,
            0,
        ];
        let mut d = Vec::new();
        for w in &dynamic {
            d.extend_from_slice(&w.to_le_bytes());
        }
        put(&mut f, 0x300, &d);
        f
    }

    #[test]
    fn an_elf32_dynamic_file_reads_rel_tables_with_implicit_addends() {
        let o = parse(&elf32_dynamic()).expect("parses");
        assert_eq!((o.machine, o.word_size), (Machine::X86, WordSize::Bits32));
        assert_eq!(o.kind, Kind::Relocatable);
        let d = o.dynamic.clone().expect("dynamic");
        assert_eq!(d.needed, ["libz.so.1"]);
        assert_eq!(d.search_path.as_deref(), Some("sym"));
        assert!(d.rpath);
        assert_eq!(o.dynamic_symbols.len(), 2);
        let s = &o.dynamic_symbols[1];
        assert_eq!((s.name.as_str(), s.value, s.size), ("sym", 0x1010, 0x10));
        assert_eq!(s.kind, SymbolKind::Function);
        let got: Vec<(u64, RelocKind, Option<usize>, RelocTable)> = o
            .relocations
            .iter()
            .map(|r| (r.offset, r.kind, r.symbol, r.table))
            .collect();
        let rel = RelocTable::Implicit;
        let none = None;
        assert_eq!(
            got,
            [
                (0x1200, RelocKind::Relative, none, rel),
                (0x1204, RelocKind::Absolute, Some(1), rel),
                (0x1208, RelocKind::GlobalData, Some(1), rel),
                (0x120c, RelocKind::JumpSlot, Some(1), rel),
                (0x1210, RelocKind::TlsModule, Some(1), rel),
                (0x1214, RelocKind::TlsOffset, Some(1), rel),
                (0x1218, RelocKind::TlsThreadOffsetNegated, none, rel),
                (0x121c, RelocKind::TlsThreadOffset, none, rel),
                (0x1220, RelocKind::Indirect, none, rel),
                (0x1224, RelocKind::TlsDescriptor, none, rel),
                (0x1228, RelocKind::Copy, Some(1), rel),
                (0x122c, RelocKind::PcRelative, none, rel),
                (0x1230, RelocKind::Relative, none, RelocTable::Packed),
                (0x1238, RelocKind::Relative, none, RelocTable::Packed),
            ]
        );
        assert_eq!(o.relocations[0].addend, 0x1100);
        assert_eq!(o.relocations[8].addend, 0);
    }

    #[test]
    fn a_cut_elf32_file_is_refused_not_a_panic() {
        let f = elf32_dynamic();
        for n in [4, 20, 51] {
            assert!(parse(&f[..n]).is_err(), "{n}");
        }
        for n in [52, 80, 120, 400] {
            let _ = parse(&f[..n]);
        }
        let mut big = f.clone();
        big[44] = 200;
        let _ = parse(&big);
    }

    fn gnu_note(props: &[(u32, u32)]) -> Vec<u8> {
        let mut desc = Vec::new();
        for &(ptype, data) in props {
            desc.extend(ptype.to_le_bytes());
            desc.extend(4u32.to_le_bytes());
            desc.extend(data.to_le_bytes());
            desc.extend(0u32.to_le_bytes());
        }
        let mut n = Vec::new();
        n.extend(4u32.to_le_bytes());
        n.extend((desc.len() as u32).to_le_bytes());
        n.extend(NT_GNU_PROPERTY_TYPE_0.to_le_bytes());
        n.extend(b"GNU\0");
        n.extend(desc);
        n
    }

    #[test]
    fn a_gnu_property_note_asks_for_bti_only_through_the_aarch64_feature_bit() {
        let and = GNU_PROPERTY_AARCH64_FEATURE_1_AND;
        assert!(notes_ask_bti(&gnu_note(&[(and, 1)]), true));
        assert!(notes_ask_bti(&gnu_note(&[(and, 3)]), true));
        assert!(notes_ask_bti(
            &gnu_note(&[(0xc000_0002, 0), (and, 1)]),
            true
        ));
        assert!(!notes_ask_bti(&gnu_note(&[(and, 2)]), true));
        assert!(!notes_ask_bti(&gnu_note(&[(0xc000_0002, 1)]), true));
        assert!(!notes_ask_bti(&[], true));
        let mut other = gnu_note(&[(and, 1)]);
        other[12] = b'X';
        assert!(!notes_ask_bti(&other, true));
        let mut cut = gnu_note(&[(and, 1)]);
        cut.truncate(cut.len() - 4);
        assert!(!notes_ask_bti(&cut, true));
        let mut two = vec![0u8; 0];
        two.extend({
            let mut n = Vec::new();
            n.extend(4u32.to_le_bytes());
            n.extend(0u32.to_le_bytes());
            n.extend(1u32.to_le_bytes());
            n.extend(b"GNU\0");
            n
        });
        two.extend(gnu_note(&[(and, 1)]));
        assert!(notes_ask_bti(&two, true));
    }

    #[test]
    fn the_gnu_stack_header_is_told_apart_from_its_absence() {
        let mut b = Builder {
            entry: 0x1000,
            segments: vec![text(0x1000)],
            ..Builder::default()
        };
        let none = parse(&b.build()).expect("parses");
        assert_eq!(none.gnu_stack, None);
        b.stack = Some(0x80_0000);
        let mut file = b.build();
        assert_eq!(parse(&file).expect("parses").gnu_stack, Some(false));
        let at = (0..8)
            .map(|i| 64 + 56 * i)
            .find(|&o| u32_at(&file, o) == Some(PT_GNU_STACK))
            .expect("header");
        file[at + 4] |= 1;
        let o = parse(&file).expect("parses");
        assert_eq!((o.gnu_stack, o.exec_stack), (Some(true), true));
    }

    #[test]
    fn big_endian_powerpc_executables_read_in_their_byte_order() {
        let root =
            std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../cpus/ppc/tests/prog");
        for (name, machine, word) in [
            ("gpr-ppc32", Machine::Ppc, WordSize::Bits32),
            ("gpr-ppc64", Machine::Ppc64, WordSize::Bits64),
        ] {
            let file = std::fs::read(root.join(name)).expect("the test program");
            let o = parse(&file).expect("reads");
            assert_eq!(o.machine, machine, "{name}");
            assert_eq!(o.word_size, word, "{name}");
            assert!(o.big_endian, "{name}");
            assert_eq!(o.entry >> 24, 0x10, "{name}: entry {:#x}", o.entry);
            let first = o.read(o.entry, 4).expect("code at the entry");
            let insn = u32::from_be_bytes(first.try_into().expect("four bytes"));
            assert_ne!(insn >> 26, 0, "{name}: a PowerPC opcode at the entry");
            assert!(o.symbols.iter().any(|s| s.name == "_start_c"), "{name}");
        }
        let pie = std::fs::read(root.join("gpr-ppc32-pie")).expect("the test program");
        let o = parse(&pie).expect("a big-endian position-independent file reads");
        assert!(o.big_endian);
        assert!(o.dynamic.is_some(), "its dynamic section");
        let rel: Vec<(u64, i64)> = o
            .relocations
            .iter()
            .filter(|r| r.kind == RelocKind::Relative)
            .map(|r| (r.offset, r.addend))
            .collect();
        assert_eq!(
            rel,
            [(0x30b70, 0x1c8), (0x30b74, 0x30c20), (0x30b78, 0x30b80)],
            "R_PPC_RELATIVE offsets and addends in big-endian order"
        );
        let mut f = std::fs::read(root.join("gpr-ppc32")).expect("the test program");
        f[5] = 3;
        assert!(parse(&f).is_err(), "an unknown byte order");
    }
}
