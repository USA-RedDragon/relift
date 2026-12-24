//! PSP ELF files: plain ELF32 little-endian MIPS (`e_machine` 8), either a
//! static `ET_EXEC` (type 2) or a relocatable PRX module (type `0xFFA0`).
//!
//! In a PRX the program headers carry the load layout (addresses start at
//! 0), the first header's `p_paddr` is the file offset of the module info
//! when there are no section headers, and two vendor program-header types
//! hold relocations (see [`crate::reloc`]).

use object::LittleEndian;
use object::elf::FileHeader32;
use object::read::elf::FileHeader;

use crate::bytes::{cstr, guard_encrypted, slice};
use crate::error::{Error, Result};

/// `e_type` of a static executable.
pub const ET_EXEC: u16 = 2;
/// `e_type` of a PSP relocatable module.
pub const ET_PRX: u16 = 0xFFA0;
/// A loadable segment.
pub const PT_LOAD: u32 = 1;
/// A program header holding uncompressed eight-byte relocations.
pub const PT_PRX_RELOC: u32 = 0x7000_00A0;
/// A program header holding compressed relocations.
pub const PT_PRX_RELOC2: u32 = 0x7000_00A1;
/// A section of eight-byte PRX relocations.
pub const SHT_PRX_RELOC: u32 = 0x7000_00A0;

/// Static executable or relocatable module.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// `ET_EXEC`: fixed addresses.
    Exec,
    /// `ET_PRX`: addresses relative to a load base.
    Prx,
}

/// A program header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Phdr {
    /// `p_type`.
    pub kind: u32,
    /// File offset.
    pub offset: u32,
    /// Virtual address.
    pub vaddr: u32,
    /// Physical address (the module info offset in the first PRX header).
    pub paddr: u32,
    /// Bytes in the file.
    pub filesz: u32,
    /// Bytes in memory.
    pub memsz: u32,
    /// `p_flags`.
    pub flags: u32,
    /// `p_align`.
    pub align: u32,
}

/// A section header with its name resolved.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Shdr {
    /// Section name.
    pub name: String,
    /// `sh_type`.
    pub kind: u32,
    /// `sh_addr`.
    pub addr: u32,
    /// File offset.
    pub offset: u32,
    /// Size in bytes.
    pub size: u32,
}

/// A parsed PSP ELF over its bytes.
#[derive(Clone, Debug)]
pub struct Elf<'a> {
    pub(crate) bytes: &'a [u8],
    /// Executable or module.
    pub kind: Kind,
    /// `e_entry`.
    pub entry: u32,
    /// Program headers.
    pub phdrs: Vec<Phdr>,
    /// Section headers (empty when the file has none).
    pub shdrs: Vec<Shdr>,
}

impl<'a> Elf<'a> {
    /// Parses the headers.
    ///
    /// # Errors
    ///
    /// [`Error::Encrypted`] for `~PSP`, [`Error::SceWrapper`] for `~SCE`,
    /// otherwise the bytes are not a PSP ELF.
    pub fn parse(b: &'a [u8]) -> Result<Self> {
        guard_encrypted(b)?;
        if b.len() < 52 {
            return Err(Error::TooShort("ELF header"));
        }
        let header = FileHeader32::<LittleEndian>::parse(b).map_err(|_| Error::BadMagic("ELF"))?;
        let e = header.endian().map_err(|_| Error::BadMagic("ELF"))?;
        if header.e_machine(e).0 != 8 {
            return Err(Error::Unsupported("ELF machine is not MIPS"));
        }
        let kind = match header.e_type(e).0 {
            ET_EXEC => Kind::Exec,
            ET_PRX => Kind::Prx,
            _ => return Err(Error::Unsupported("ELF type is neither ET_EXEC nor PRX")),
        };
        let raw = header
            .program_headers(e, b)
            .map_err(|_| Error::TooShort("program header"))?;
        let mut phdrs = Vec::with_capacity(raw.len());
        for p in raw {
            let ph = Phdr {
                kind: p.p_type.get(e).0,
                offset: p.p_offset.get(e),
                vaddr: p.p_vaddr.get(e),
                paddr: p.p_paddr.get(e),
                filesz: p.p_filesz.get(e),
                memsz: p.p_memsz.get(e),
                flags: p.p_flags.get(e).0,
                align: p.p_align.get(e),
            };
            if ph.filesz > ph.memsz && ph.kind == PT_LOAD {
                return Err(Error::Invalid("segment file size exceeds memory size"));
            }
            slice(b, ph.offset as usize, ph.filesz as usize, "segment")?;
            phdrs.push(ph);
        }
        let table = header
            .sections(e, b)
            .map_err(|_| Error::Invalid("section headers"))?;
        let mut shdrs = Vec::new();
        for s in table.iter() {
            let name = table
                .section_name(e, s)
                .map_err(|_| Error::TooShort("section name"))?;
            let sh = Shdr {
                name: cstr(name),
                kind: s.sh_type.get(e).0,
                addr: s.sh_addr.get(e),
                offset: s.sh_offset.get(e),
                size: s.sh_size.get(e),
            };
            if sh.kind != 8 {
                slice(b, sh.offset as usize, sh.size as usize, "section")?;
            }
            shdrs.push(sh);
        }
        Ok(Self {
            bytes: b,
            kind,
            entry: header.e_entry(e),
            phdrs,
            shdrs,
        })
    }

    /// The file bytes of a program header.
    pub fn segment_data(&self, ph: &Phdr) -> &'a [u8] {
        &self.bytes[ph.offset as usize..(ph.offset + ph.filesz) as usize]
    }

    /// The loadable segments in header order.
    pub fn loads(&self) -> impl Iterator<Item = &Phdr> {
        self.phdrs.iter().filter(|p| p.kind == PT_LOAD)
    }

    /// The first section called `name`.
    pub fn section(&self, name: &str) -> Option<&Shdr> {
        self.shdrs.iter().find(|s| s.name == name)
    }

    /// The file bytes of a section.
    pub fn section_data(&self, sh: &Shdr) -> &'a [u8] {
        if sh.kind == 8 {
            return &[];
        }
        &self.bytes[sh.offset as usize..(sh.offset + sh.size) as usize]
    }

    /// `len` file-backed bytes at the module address `addr`.
    pub fn read_va(&self, addr: u32, len: usize) -> Option<&'a [u8]> {
        let end = u64::from(addr) + len as u64;
        let ph = self
            .loads()
            .find(|p| addr >= p.vaddr && end <= u64::from(p.vaddr) + u64::from(p.filesz))?;
        let at = (addr - ph.vaddr) as usize;
        self.segment_data(ph).get(at..at + len)
    }

    /// The NUL-terminated string at the module address `addr`.
    pub fn cstr_va(&self, addr: u32) -> Option<String> {
        let ph = self
            .loads()
            .find(|p| addr >= p.vaddr && addr - p.vaddr < p.filesz)?;
        Some(cstr(&self.segment_data(ph)[(addr - ph.vaddr) as usize..]))
    }
}
