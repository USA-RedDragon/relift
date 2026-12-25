//! The SH-4 ELF32 little-endian program header loader for homebrew run
//! outside a disc, over the `object` crate.

use crate::error::{Error, Result};

use object::Endianness;
use object::elf::FileHeader32;
use object::elf::{EM_SH, ET_EXEC, PT_LOAD};
use object::read::elf::{FileHeader, ProgramHeader};

/// A loadable segment.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Segment {
    /// The virtual address.
    pub vaddr: u32,
    /// The physical address.
    pub paddr: u32,
    /// The bytes stored in the file.
    pub data: Vec<u8>,
    /// The size in memory; bytes past `data` are zero.
    pub mem_size: u32,
    /// The `PF_*` flags.
    pub flags: u32,
}

/// A parsed executable.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ElfImage {
    /// The entry point.
    pub entry: u32,
    /// The loadable segments in program header order.
    pub segments: Vec<Segment>,
}

impl ElfImage {
    /// Parses an ELF32 little-endian SH executable with the `object` crate.
    pub fn parse(bytes: &[u8]) -> Result<ElfImage> {
        if bytes.get(..4) != Some(b"\x7FELF") {
            return Err(Error::Elf("missing magic"));
        }
        match bytes.get(4) {
            Some(1) => {}
            Some(_) => return Err(Error::Elf("not 32-bit")),
            None => return Err(Error::Elf("truncated header")),
        }
        match bytes.get(5) {
            Some(1) => {}
            Some(_) => return Err(Error::Elf("not little-endian")),
            None => return Err(Error::Elf("truncated header")),
        }
        let header =
            FileHeader32::<Endianness>::parse(bytes).map_err(|_| Error::Elf("truncated header"))?;
        let endian = header
            .endian()
            .map_err(|_| Error::Elf("not little-endian"))?;
        if header.e_type(endian) != ET_EXEC {
            return Err(Error::Elf("not an executable"));
        }
        if header.e_machine(endian) != EM_SH {
            return Err(Error::Elf("machine is not SH"));
        }
        let headers = header
            .program_headers(endian, bytes)
            .map_err(|_| Error::Elf("program headers run past the end of the file"))?;
        let mut segments = Vec::new();
        for ph in headers {
            if ph.p_type(endian) != PT_LOAD {
                continue;
            }
            let mem_size = ph.p_memsz(endian);
            if ph.p_filesz(endian) > mem_size {
                return Err(Error::Elf("segment file size exceeds memory size"));
            }
            let data = ph
                .data(endian, bytes)
                .map_err(|_| Error::Elf("segment runs past the end of the file"))?;
            segments.push(Segment {
                vaddr: ph.p_vaddr(endian),
                paddr: ph.p_paddr(endian),
                data: data.to_vec(),
                mem_size,
                flags: ph.p_flags(endian).0,
            });
        }
        if segments.is_empty() {
            return Err(Error::Elf("no loadable segment"));
        }
        Ok(ElfImage {
            entry: header.e_entry(endian),
            segments,
        })
    }
}

impl Segment {
    /// The segment as it sits in memory: the file bytes then zeros.
    pub fn memory(&self) -> Vec<u8> {
        let mut out = self.data.clone();
        out.resize(self.mem_size as usize, 0);
        out
    }
}
