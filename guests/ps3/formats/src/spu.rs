//! SPU ELF32 big-endian programs: the images a PPU program starts on an
//! SPU, loaded into the 256 KiB local store.

use crate::bytes::{slice, u16_at, u32_at};
use crate::error::{Result, format};

/// Size of an SPU local store.
pub const LOCAL_STORE: usize = 0x4_0000;

/// `e_machine` of an SPU ELF.
pub const EM_SPU: u16 = 23;

/// A loadable segment of an SPU ELF.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SpuSegment {
    /// Local store address.
    pub addr: u32,
    /// Segment flags (`PF_X` 1, `PF_W` 2, `PF_R` 4).
    pub flags: u32,
    /// Bytes in the file.
    pub data: Vec<u8>,
    /// Bytes in the local store (zero-filled past `data`).
    pub memsz: u32,
}

/// A parsed SPU ELF.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SpuElf {
    /// Entry point in the local store.
    pub entry: u32,
    /// The `PT_LOAD` segments in file order.
    pub segments: Vec<SpuSegment>,
    /// Bytes the ELF occupies in its container: the end of its last
    /// segment, program header table or section header table.
    pub size: usize,
}

impl SpuElf {
    /// Whether `b` starts with the identification of a 32-bit big-endian
    /// SPU ELF.
    pub fn looks_like(b: &[u8]) -> bool {
        b.len() >= 20 && b[..7] == *b"\x7fELF\x01\x02\x01" && b[18..20] == EM_SPU.to_be_bytes()
    }

    /// Reads the SPU ELF at the start of `b`; bytes after it are ignored.
    pub fn parse(b: &[u8]) -> Result<SpuElf> {
        if !SpuElf::looks_like(b) {
            return format("not an SPU ELF (32-bit big-endian, machine 23)");
        }
        let kind = u16_at(b, 16, "SPU e_type")?;
        if kind != 2 {
            return format(format!("SPU ELF type {kind}, not an executable"));
        }
        let entry = u32_at(b, 24, "SPU e_entry")?;
        let phoff = u32_at(b, 28, "SPU e_phoff")? as usize;
        let shoff = u32_at(b, 32, "SPU e_shoff")? as usize;
        let phentsize = usize::from(u16_at(b, 42, "SPU e_phentsize")?);
        let phnum = usize::from(u16_at(b, 44, "SPU e_phnum")?);
        let shentsize = usize::from(u16_at(b, 46, "SPU e_shentsize")?);
        let shnum = usize::from(u16_at(b, 48, "SPU e_shnum")?);
        if phnum > 0 && phentsize != 32 {
            return format(format!("SPU program header size {phentsize}, not 32"));
        }
        let mut size = 52;
        if phnum > 0 {
            size = size.max(phoff + phnum * phentsize);
        }
        let mut segments = Vec::new();
        for i in 0..phnum {
            let p = phoff + i * phentsize;
            if u32_at(b, p, "SPU p_type")? != 1 {
                continue;
            }
            let off = u32_at(b, p + 4, "SPU p_offset")? as usize;
            let addr = u32_at(b, p + 8, "SPU p_vaddr")?;
            let filesz = u32_at(b, p + 16, "SPU p_filesz")? as usize;
            let memsz = u32_at(b, p + 20, "SPU p_memsz")?;
            let flags = u32_at(b, p + 24, "SPU p_flags")?;
            if filesz > memsz as usize {
                return format("SPU segment: file size above memory size");
            }
            if u64::from(addr) + u64::from(memsz) > LOCAL_STORE as u64 {
                return format(format!(
                    "SPU segment {addr:#x}+{memsz:#x} does not fit the local store"
                ));
            }
            let data = slice(b, off, filesz, "SPU segment data")?.to_vec();
            size = size.max(off + filesz);
            segments.push(SpuSegment {
                addr,
                flags,
                data,
                memsz,
            });
        }
        if segments.is_empty() {
            return format("SPU ELF has no loadable segment");
        }
        if entry as usize >= LOCAL_STORE {
            return format(format!("SPU entry {entry:#x} is outside the local store"));
        }
        if shoff != 0 && shnum > 0 && shoff + shnum * shentsize <= b.len() {
            size = size.max(shoff + shnum * shentsize);
        }
        Ok(SpuElf {
            entry,
            segments,
            size,
        })
    }

    /// The local store after loading: every segment at its address, the rest
    /// zero.
    pub fn local_store(&self) -> Vec<u8> {
        let mut ls = vec![0u8; LOCAL_STORE];
        for s in &self.segments {
            let a = s.addr as usize;
            ls[a..a + s.data.len()].copy_from_slice(&s.data);
        }
        ls
    }
}
