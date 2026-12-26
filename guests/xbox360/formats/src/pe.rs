//! The PE basefile inside an XEX2: a Portable Executable whose headers are
//! big-endian and whose machine is `IMAGE_FILE_MACHINE_POWERPCBE`.
//!
//! The DOS header, NT headers, optional header and section table use the
//! standard PE layout from the Microsoft PE/COFF specification, with every
//! multi-byte field stored big-endian.
//!
//! The exception directory (data directory 3, `.pdata`) holds the function
//! table in the Windows CE / PowerPC `IMAGE_CE_RUNTIME_FUNCTION_ENTRY` shape:
//! eight bytes per function, the first word the begin address (an absolute
//! virtual address as stored in the file), the second a bit field allocated
//! from the least significant bit: prolog length in 8 bits, function length
//! in instructions in 22 bits, a 32-bit-code flag in one bit and an
//! exception flag in the top bit.

use crate::bytes::{slice, u16_at, u32_at};
use crate::error::{Result, pe};

/// `Machine` of a big-endian PowerPC PE (`IMAGE_FILE_MACHINE_POWERPCBE`).
pub const MACHINE_POWERPCBE: u16 = 0x01F2;
/// Section flag: the section holds code.
pub const SCN_CNT_CODE: u32 = 0x0000_0020;
/// Section flag: the section holds initialized data.
pub const SCN_CNT_INITIALIZED_DATA: u32 = 0x0000_0040;
/// Section flag: the section holds uninitialized data.
pub const SCN_CNT_UNINITIALIZED_DATA: u32 = 0x0000_0080;
/// Section flag: the section can be executed.
pub const SCN_MEM_EXECUTE: u32 = 0x2000_0000;
/// Section flag: the section can be read.
pub const SCN_MEM_READ: u32 = 0x4000_0000;
/// Section flag: the section can be written.
pub const SCN_MEM_WRITE: u32 = 0x8000_0000;
/// The largest image size the loader accepts (512 MiB, the console's RAM).
pub const MAX_IMAGE_SIZE: u32 = 0x2000_0000;

const MAX_SECTIONS: usize = 96;

/// One section header.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PeSection {
    /// Name, up to eight bytes, NUL padding removed.
    pub name: String,
    /// Size in memory.
    pub virtual_size: u32,
    /// Address relative to the image base.
    pub virtual_address: u32,
    /// Size of the stored bytes in the basefile.
    pub raw_size: u32,
    /// Offset of the stored bytes in the basefile.
    pub raw_offset: u32,
    /// Characteristics flags.
    pub characteristics: u32,
}

impl PeSection {
    /// The bytes the section occupies in memory.
    pub fn extent(&self) -> u32 {
        if self.virtual_size == 0 {
            self.raw_size
        } else {
            self.virtual_size
        }
    }

    /// Whether the section holds code.
    pub fn is_code(&self) -> bool {
        self.characteristics & (SCN_CNT_CODE | SCN_MEM_EXECUTE) != 0
    }

    /// Whether the section has no stored bytes and is zero-filled in memory.
    pub fn is_bss(&self) -> bool {
        self.raw_size == 0 || self.characteristics & SCN_CNT_UNINITIALIZED_DATA != 0
    }

    /// Whether the section is readable.
    pub fn readable(&self) -> bool {
        self.characteristics & SCN_MEM_READ != 0
    }

    /// Whether the section is writable.
    pub fn writable(&self) -> bool {
        self.characteristics & SCN_MEM_WRITE != 0
    }

    /// Whether the section is executable.
    pub fn executable(&self) -> bool {
        self.characteristics & SCN_MEM_EXECUTE != 0
    }
}

/// One `.pdata` entry: where a function begins and how long it is.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct RuntimeFunction {
    /// Absolute begin address.
    pub begin: u32,
    /// Prolog length in instructions (8 bits).
    pub prolog_len: u8,
    /// Function length in instructions (22 bits).
    pub length: u32,
    /// The 32-bit-code flag.
    pub is_32bit: bool,
    /// The exception flag.
    pub has_exception: bool,
}

impl RuntimeFunction {
    /// Decodes the two words of an entry.
    pub fn decode(begin: u32, word: u32) -> RuntimeFunction {
        RuntimeFunction {
            begin,
            prolog_len: (word & 0xFF) as u8,
            length: (word >> 8) & 0x3F_FFFF,
            is_32bit: word >> 30 & 1 != 0,
            has_exception: word >> 31 != 0,
        }
    }

    /// Encodes the entry as its two words.
    pub fn encode(&self) -> (u32, u32) {
        let word = u32::from(self.prolog_len)
            | (self.length & 0x3F_FFFF) << 8
            | u32::from(self.is_32bit) << 30
            | u32::from(self.has_exception) << 31;
        (self.begin, word)
    }

    /// Size of the function in bytes.
    pub fn size(&self) -> u32 {
        self.length.wrapping_mul(4)
    }

    /// Address one past the last byte.
    pub fn end(&self) -> u32 {
        self.begin.wrapping_add(self.size())
    }
}

/// The headers of a PE basefile.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Pe {
    /// `Machine`.
    pub machine: u16,
    /// File header characteristics.
    pub characteristics: u16,
    /// `ImageBase` of the optional header.
    pub image_base: u32,
    /// Entry point relative to the image base.
    pub entry_rva: u32,
    /// `SizeOfImage`.
    pub size_of_image: u32,
    /// `SizeOfHeaders`.
    pub size_of_headers: u32,
    /// `SectionAlignment`.
    pub section_alignment: u32,
    /// `FileAlignment`.
    pub file_alignment: u32,
    /// `Subsystem`.
    pub subsystem: u16,
    /// `SizeOfStackReserve`.
    pub stack_reserve: u32,
    /// `SizeOfStackCommit`.
    pub stack_commit: u32,
    /// Relative address of the exception directory (`.pdata`).
    pub exception_rva: u32,
    /// Size in bytes of the exception directory.
    pub exception_size: u32,
    /// The section table.
    pub sections: Vec<PeSection>,
}

impl Pe {
    /// Parses the headers of a basefile.
    pub fn parse(b: &[u8]) -> Result<Pe> {
        if slice(b, 0, 2, "DOS magic")? != b"MZ" {
            return pe("no MZ signature");
        }
        let nt = u32_at(b, 0x3C, "e_lfanew")? as usize;
        if slice(b, nt, 4, "NT signature")? != b"PE\0\0" {
            return pe("no PE signature");
        }
        let machine = u16_at(b, nt + 4, "machine")?;
        if machine != MACHINE_POWERPCBE {
            return pe(format!(
                "machine is {machine:#06x}, not big-endian PowerPC ({MACHINE_POWERPCBE:#06x})"
            ));
        }
        let nsec = u16_at(b, nt + 6, "section count")? as usize;
        let opt_size = u16_at(b, nt + 20, "optional header size")? as usize;
        let characteristics = u16_at(b, nt + 22, "characteristics")?;
        let opt = nt + 24;
        if u16_at(b, opt, "optional header magic")? != 0x010B {
            return pe("optional header is not PE32");
        }
        if opt_size < 96 {
            return pe("optional header too small");
        }
        if nsec > MAX_SECTIONS {
            return pe(format!("{nsec} sections"));
        }
        let ndirs = u32_at(b, opt + 92, "data directory count")? as usize;
        let (exception_rva, exception_size) = if ndirs > 3 && opt_size >= 96 + 4 * 8 {
            (
                u32_at(b, opt + 96 + 24, "exception directory")?,
                u32_at(b, opt + 96 + 28, "exception directory size")?,
            )
        } else {
            (0, 0)
        };
        let table = opt + opt_size;
        let mut sections = Vec::with_capacity(nsec);
        for i in 0..nsec {
            let at = table + i * 40;
            let raw_name = slice(b, at, 8, "section name")?;
            let n = raw_name.iter().position(|&c| c == 0).unwrap_or(8);
            sections.push(PeSection {
                name: String::from_utf8_lossy(&raw_name[..n]).into_owned(),
                virtual_size: u32_at(b, at + 8, "virtual size")?,
                virtual_address: u32_at(b, at + 12, "virtual address")?,
                raw_size: u32_at(b, at + 16, "raw size")?,
                raw_offset: u32_at(b, at + 20, "raw offset")?,
                characteristics: u32_at(b, at + 36, "section characteristics")?,
            });
        }
        let out = Pe {
            machine,
            characteristics,
            image_base: u32_at(b, opt + 28, "image base")?,
            entry_rva: u32_at(b, opt + 16, "entry point")?,
            size_of_image: u32_at(b, opt + 56, "size of image")?,
            size_of_headers: u32_at(b, opt + 60, "size of headers")?,
            section_alignment: u32_at(b, opt + 32, "section alignment")?,
            file_alignment: u32_at(b, opt + 36, "file alignment")?,
            subsystem: u16_at(b, opt + 68, "subsystem")?,
            stack_reserve: u32_at(b, opt + 72, "stack reserve")?,
            stack_commit: u32_at(b, opt + 76, "stack commit")?,
            exception_rva,
            exception_size,
            sections,
        };
        if out.size_of_image > MAX_IMAGE_SIZE {
            return pe(format!("image size {:#x} is too large", out.size_of_image));
        }
        if out.size_of_headers > out.size_of_image {
            return pe("headers are larger than the image");
        }
        Ok(out)
    }

    /// Lays the basefile out as it sits in memory: `size_of_image` bytes,
    /// headers at 0, each section at its relative address, zero elsewhere.
    pub fn memory(&self, b: &[u8]) -> Result<Vec<u8>> {
        let size = self.size_of_image as usize;
        let mut mem = vec![0u8; size];
        let hdr = slice(b, 0, self.size_of_headers as usize, "headers")?;
        mem[..hdr.len()].copy_from_slice(hdr);
        for s in &self.sections {
            let va = s.virtual_address as usize;
            let extent = s.extent() as usize;
            if va.checked_add(extent).is_none_or(|end| end > size) {
                return pe(format!("section {} lies outside the image", s.name));
            }
            if s.raw_size == 0 {
                continue;
            }
            let n = (s.raw_size as usize).min(extent);
            let src = slice(b, s.raw_offset as usize, n, "section data")?;
            mem[va..va + n].copy_from_slice(src);
        }
        Ok(mem)
    }

    /// Reads the function table out of the loaded `memory`.
    pub fn runtime_functions(&self, memory: &[u8]) -> Result<Vec<RuntimeFunction>> {
        if self.exception_size == 0 {
            return Ok(Vec::new());
        }
        let raw = slice(
            memory,
            self.exception_rva as usize,
            self.exception_size as usize,
            "exception directory",
        )?;
        let mut out = Vec::with_capacity(raw.len() / 8);
        for e in raw.as_chunks::<8>().0 {
            let begin = u32::from_be_bytes([e[0], e[1], e[2], e[3]]);
            let word = u32::from_be_bytes([e[4], e[5], e[6], e[7]]);
            if begin == 0 && word == 0 {
                continue;
            }
            out.push(RuntimeFunction::decode(begin, word));
        }
        Ok(out)
    }
}
