//! The fake SELF of the PS4 and PS5: the SELF container (`eboot.bin`,
//! `.prx`, `.sprx`) with every segment stored in the clear, as homebrew
//! tool chains write it and as decryption tools leave it. Both consoles
//! use the same layout under different magics. [`to_elf`] borrows the ELF
//! a fake SELF carries; a container with an encrypted segment is refused
//! with [`Error::Encrypted`], and relift never decrypts one.
//!
//! The layout, all little-endian: a 32-byte header (magic, version, mode,
//! endian, attributes, key type, header size, metadata size, file size,
//! entry count, flags), then 32 bytes per entry (properties, offset, file
//! size, memory size), then the ELF header and program headers of the
//! carried ELF, then the extended information (authority id, program type,
//! firmware version, ELF digest). An entry with the block bit set holds the
//! bytes of program header number `segment` at its offset; the other
//! entries hold digests and are skipped. The `PT_SCE_VERSION` segment has
//! no entry: its bytes follow the container, from the header's file size to
//! the end of the file.

use crate::bytes::{slice, u16_at, u32_at, u64_at};
use crate::elf::{Container, ELF_MAGIC, PT_SCE_VERSION, container};
use crate::error::{Error, Result, format};

/// Bytes in the container header.
pub const HEADER_LEN: u64 = 32;
/// Bytes in one entry.
pub const ENTRY_LEN: u64 = 32;
/// Bytes in the ELF header.
const EHDR_LEN: u64 = 64;
/// Bytes in one program header.
const PHDR_LEN: u64 = 56;
/// Bytes in the extended information block.
pub const EXT_LEN: u64 = 0x40;

/// Entry property: the segment is encrypted.
pub const PROP_ENCRYPTED: u64 = 1 << 1;
/// Entry property: the segment is signed.
pub const PROP_SIGNED: u64 = 1 << 2;
/// Entry property: the segment is compressed.
pub const PROP_COMPRESSED: u64 = 1 << 3;
/// Entry property: the entry holds segment bytes (in blocks).
pub const PROP_BLOCKS: u64 = 1 << 11;
/// Entry property: the entry holds the digests of another entry.
pub const PROP_DIGESTS: u64 = 1 << 16;

/// One entry of the container.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Entry {
    /// The property word.
    pub props: u64,
    /// File offset of the entry's bytes.
    pub offset: u64,
    /// Bytes stored.
    pub filesz: u64,
    /// Bytes once expanded.
    pub memsz: u64,
}

impl Entry {
    /// The program header (for a block entry) or entry (for a digest entry)
    /// this entry belongs to.
    pub fn segment(&self) -> u16 {
        ((self.props >> 20) & 0xFFFF) as u16
    }

    /// Whether the entry holds segment bytes.
    pub fn has_blocks(&self) -> bool {
        self.props & PROP_BLOCKS != 0
    }
}

/// Borrowed ELF header table and file-backed segments at logical offsets.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ElfFile<'a> {
    pub(crate) headers: &'a [u8],
    segments: Vec<(u64, &'a [u8])>,
}

impl<'a> ElfFile<'a> {
    /// An ordinary contiguous file.
    pub fn plain(bytes: &'a [u8]) -> Self {
        Self {
            headers: bytes,
            segments: vec![(0, bytes)],
        }
    }

    /// Borrows a range from one file-backed segment.
    ///
    /// # Errors
    ///
    /// Returns [`Error::Range`] for holes and reads beyond the segment.
    pub fn range(&self, offset: u64, len: u64, what: &'static str) -> Result<&'a [u8]> {
        if len == 0 {
            return Ok(&[]);
        }
        let end = self.segments.partition_point(|(at, _)| *at <= offset);
        if let Some(&(start, bytes)) = self.segments[..end].last()
            && let Ok(data) = slice(bytes, offset - start, len, what)
        {
            return Ok(data);
        }
        Err(Error::Range { what, offset, len })
    }
}

fn disjoint(spans: impl IntoIterator<Item = (u64, u64)>) -> Result<()> {
    let mut end = 0;
    for (offset, len) in spans {
        if offset < end {
            return format("overlapping SELF segments");
        }
        end = offset
            .checked_add(len)
            .ok_or_else(|| Error::Format("segment end overflows".into()))?;
    }
    Ok(())
}

/// The parts of a fake SELF that are not the ELF.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FakeSelf<'a> {
    /// Whether the container has the PS5 magic rather than the PS4's.
    pub ps5: bool,
    /// Header `version` byte.
    pub version: u8,
    /// Header `mode` byte.
    pub mode: u8,
    /// Header `attributes` byte.
    pub attributes: u8,
    /// Header `flags`.
    pub flags: u16,
    /// The entries in file order.
    pub entries: Vec<Entry>,
    /// The program authority id of the extended information.
    pub auth_id: u64,
    /// The program type of the extended information.
    pub program_type: u64,
    /// The application version of the extended information.
    pub app_version: u64,
    /// The firmware version of the extended information.
    pub fw_version: u64,
    /// The ELF digest of the extended information, as stored (not checked).
    pub digest: [u8; 32],
    /// The logical ELF file.
    pub elf: ElfFile<'a>,
}

fn ext_at(phoff_end: u64) -> u64 {
    (phoff_end + 15) & !15
}

impl<'a> FakeSelf<'a> {
    /// Reads a PS4 or PS5 fake SELF and borrows the ELF it carries.
    ///
    /// # Errors
    ///
    /// [`Error::Encrypted`] when any segment is encrypted; [`Error::Format`]
    /// when the magic is wrong, a segment is compressed, the entries do not
    /// match the program headers or the bytes after the container are not
    /// the version segment; [`Error::Range`] when a table runs past the end.
    /// coverage: orbis/formats self.unwrap
    pub fn parse(b: &'a [u8]) -> Result<Self> {
        let ps5 = match container(b) {
            Container::SelfPs4 => false,
            Container::SelfPs5 => true,
            _ => return format("no SELF magic"),
        };
        let head = slice(b, 0, HEADER_LEN, "SELF header")?;
        let (version, mode, endian, attributes) = (head[4], head[5], head[6], head[7]);
        if endian != 1 {
            return format(format!("SELF endian byte {endian}, want 1"));
        }
        let file_size = u64_at(b, 0x10, "SELF file size")?;
        let count = u64::from(u16_at(b, 0x18, "SELF entry count")?);
        let flags = u16_at(b, 0x1A, "SELF flags")?;
        let mut entries = Vec::new();
        for i in 0..count {
            let at = HEADER_LEN + i * ENTRY_LEN;
            entries.push(Entry {
                props: u64_at(b, at, "SELF entry")?,
                offset: u64_at(b, at + 8, "SELF entry")?,
                filesz: u64_at(b, at + 16, "SELF entry")?,
                memsz: u64_at(b, at + 24, "SELF entry")?,
            });
        }
        if entries.iter().any(|e| e.props & PROP_ENCRYPTED != 0) {
            return Err(Error::Encrypted);
        }
        if entries
            .iter()
            .any(|e| e.has_blocks() && e.props & PROP_COMPRESSED != 0)
        {
            return format("a SELF segment is compressed; store it uncompressed");
        }
        let eh = HEADER_LEN + count * ENTRY_LEN;
        let ehdr = slice(b, eh, EHDR_LEN, "ELF header in SELF")?;
        if ehdr[..4] != ELF_MAGIC || ehdr[4] != 2 {
            return format("the SELF does not carry an ELF64 header");
        }
        let phoff = u64_at(b, eh + 0x20, "e_phoff")?;
        let phentsize = u64::from(u16_at(b, eh + 0x36, "e_phentsize")?);
        let phnum = u64::from(u16_at(b, eh + 0x38, "e_phnum")?);
        if phnum != 0 && phentsize != PHDR_LEN {
            return format(format!("program header size {phentsize}, want 56"));
        }
        if phoff != EHDR_LEN {
            return format(format!("e_phoff {phoff:#x} in a SELF, want 0x40"));
        }
        let ph_len = phnum * PHDR_LEN;
        let phdrs = slice(b, eh + phoff, ph_len, "program headers in SELF")?;
        let ext = ext_at(eh + phoff + ph_len);
        let body = slice(b, 0, file_size, "SELF container")?;
        let header_size = u64::from(u16_at(head, 12, "SELF header size")?);
        let header = slice(body, 0, header_size, "SELF header")?;
        let info = slice(header, ext, EXT_LEN, "SELF extended information")?;
        let x = |o: u64| u64_at(info, o, "SELF extended information");
        let (auth_id, program_type, app_version, fw_version) = (x(0)?, x(8)?, x(16)?, x(24)?);
        let mut digest = [0; 32];
        digest.copy_from_slice(&info[32..]);

        let mut placed = Vec::new();
        let mut sources = Vec::new();
        for e in entries.iter().filter(|e| e.has_blocks()) {
            let seg = u64::from(e.segment());
            if seg >= phnum {
                return format(format!("SELF entry names program header {seg} of {phnum}"));
            }
            let ph = (seg * PHDR_LEN) as usize;
            let p_offset = u64::from_le_bytes(phdrs[ph + 8..ph + 16].try_into().unwrap());
            let p_filesz = u64::from_le_bytes(phdrs[ph + 32..ph + 40].try_into().unwrap());
            if e.filesz != p_filesz || e.memsz != p_filesz {
                return format(format!(
                    "SELF entry for program header {seg} holds {:#x} bytes, the header says {p_filesz:#x}",
                    e.filesz
                ));
            }
            if e.filesz != 0 {
                sources.push((e.offset, e.filesz));
                placed.push((p_offset, slice(body, e.offset, e.filesz, "SELF segment")?));
            }
        }
        if let Some(ph) = (0..phnum as usize)
            .map(|i| i * PHDR_LEN as usize)
            .find(|&ph| u32_at(phdrs, ph as u64, "p_type") == Ok(PT_SCE_VERSION))
        {
            let p_offset = u64::from_le_bytes(phdrs[ph + 8..ph + 16].try_into().unwrap());
            let p_filesz = u64::from_le_bytes(phdrs[ph + 32..ph + 40].try_into().unwrap());
            let held = b.len() as u64;
            if p_filesz != 0 {
                if held != file_size.saturating_add(p_filesz) {
                    return format(format!(
                        "the SELF holds {held:#x} bytes; want its size {file_size:#x} plus the {p_filesz:#x}-byte version segment"
                    ));
                }
                placed.push((p_offset, slice(b, file_size, p_filesz, "version segment")?));
            }
        }
        sources.sort_unstable();
        disjoint(sources)?;
        placed.sort_unstable_by_key(|s| s.0);
        disjoint(placed.iter().map(|(at, data)| (*at, data.len() as u64)))?;
        let elf = ElfFile {
            headers: slice(body, eh, EHDR_LEN + ph_len, "ELF headers")?,
            segments: placed,
        };
        Ok(FakeSelf {
            ps5,
            version,
            mode,
            attributes,
            flags,
            entries,
            auth_id,
            program_type,
            app_version,
            fw_version,
            digest,
            elf,
        })
    }
}

/// The ELF file in a plain ELF or a clear PS4 or PS5 SELF.
///
/// # Errors
///
/// As [`FakeSelf::parse`]; [`Error::Format`] when `b` is neither.
pub fn to_elf(b: &[u8]) -> Result<ElfFile<'_>> {
    match container(b) {
        Container::Elf => Ok(ElfFile::plain(b)),
        Container::SelfPs4 | Container::SelfPs5 => Ok(FakeSelf::parse(b)?.elf),
        Container::Unknown => format("neither an ELF nor a SELF"),
    }
}
