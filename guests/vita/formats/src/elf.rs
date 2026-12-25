//! Vita ELF files: ELF32 little-endian ARM (`e_machine` 40) of an SCE type.
//!
//! Reuse: the `object` crate (MIT OR Apache-2.0) reads the ELF header and the
//! program header table and supplies the `EM_ARM` constant; the 3DS and PSP
//! readers carry no ARM ELF code that fits, so nothing there is shared. The
//! SCE types and program header type are the vendor extensions:
//! `ET_SCE_EXEC` 0xFE00, `ET_SCE_RELEXEC` 0xFE04, `ET_SCE_PSP2RELEXEC`
//! 0xFFA5 and `PT_SCE_RELA` 0x60000000.
//!
//! `e_entry` holds the place of the module info: the two top bits are the
//! index of its segment among the loadable segments, the low thirty bits the
//! offset inside that segment.

use object::LittleEndian;
use object::elf::{EM_ARM, FileHeader32};
use object::read::elf::FileHeader;

use crate::bytes::slice;
use crate::error::{Error, Result};
use crate::self_hdr::SelfFile;

/// `ET_SCE_EXEC`.
pub const ET_SCE_EXEC: u16 = 0xFE00;
/// `ET_SCE_RELEXEC`.
pub const ET_SCE_RELEXEC: u16 = 0xFE04;
/// `ET_SCE_PSP2RELEXEC`.
pub const ET_SCE_PSP2RELEXEC: u16 = 0xFFA5;
/// A loadable segment.
pub const PT_LOAD: u32 = 1;
/// A program header holding SCE relocations.
pub const PT_SCE_RELA: u32 = 0x6000_0000;

/// The SCE flavor of an ELF.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// `ET_SCE_EXEC`.
    Exec,
    /// `ET_SCE_RELEXEC`.
    RelExec,
    /// `ET_SCE_PSP2RELEXEC`.
    Psp2RelExec,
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
    /// Bytes in the file.
    pub filesz: u32,
    /// Bytes in memory.
    pub memsz: u32,
    /// `p_flags`.
    pub flags: u32,
    /// `p_align`.
    pub align: u32,
}

/// A parsed Vita ELF over its bytes.
#[derive(Clone, Debug)]
pub struct VitaElf<'a> {
    bytes: &'a [u8],
    /// The SCE flavor.
    pub kind: Kind,
    /// `e_entry`, the encoded place of the module info.
    pub entry: u32,
    /// Program headers.
    pub phdrs: Vec<Phdr>,
}

impl<'a> VitaElf<'a> {
    /// Parses a decrypted ELF, or a SELF that wraps one.
    ///
    /// # Errors
    ///
    /// [`Error::Encrypted`] for a SELF that is not a decrypted dump,
    /// otherwise the bytes are not a Vita ELF.
    pub fn parse(file: &'a [u8]) -> Result<Self> {
        let b = if SelfFile::is_self(file) {
            SelfFile::parse(file)?.elf()
        } else {
            file
        };
        if b.len() < 52 {
            return Err(Error::TooShort("ELF header"));
        }
        let header = FileHeader32::<LittleEndian>::parse(b).map_err(|_| Error::BadMagic("ELF"))?;
        let e = header.endian().map_err(|_| Error::BadMagic("ELF"))?;
        if header.e_machine(e) != EM_ARM {
            return Err(Error::Unsupported("ELF machine is not ARM"));
        }
        let kind = match header.e_type(e).0 {
            ET_SCE_EXEC => Kind::Exec,
            ET_SCE_RELEXEC => Kind::RelExec,
            ET_SCE_PSP2RELEXEC => Kind::Psp2RelExec,
            _ => return Err(Error::Unsupported("ELF type is not an SCE executable type")),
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
                filesz: p.p_filesz.get(e),
                memsz: p.p_memsz.get(e),
                flags: p.p_flags.get(e).0,
                align: p.p_align.get(e),
            };
            if ph.kind == PT_LOAD && ph.filesz > ph.memsz {
                return Err(Error::Invalid("segment file size exceeds memory size"));
            }
            slice(b, ph.offset as usize, ph.filesz as usize, "segment")?;
            phdrs.push(ph);
        }
        Ok(Self {
            bytes: b,
            kind,
            entry: header.e_entry(e),
            phdrs,
        })
    }

    /// The loadable segments in header order; a segment index in module info
    /// and relocations counts these.
    pub fn loads(&self) -> impl Iterator<Item = &Phdr> {
        self.phdrs.iter().filter(|p| p.kind == PT_LOAD)
    }

    /// The file bytes of a program header.
    pub fn segment_data(&self, ph: &Phdr) -> &'a [u8] {
        &self.bytes[ph.offset as usize..ph.offset as usize + ph.filesz as usize]
    }

    /// The segment index and offset that `e_entry` encodes for the module info.
    pub fn module_info_place(&self) -> (usize, u32) {
        ((self.entry >> 30) as usize, self.entry & 0x3fff_ffff)
    }
}
