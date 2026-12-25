//! Maps the loadable segments of a Vita ELF at given bases and applies its
//! SCE relocations.

use crate::bytes::cstr;
use crate::elf::{PT_SCE_RELA, VitaElf};
use crate::error::{Error, Result};
use crate::reloc::{self, NO_SEGMENT};

/// One mapped segment.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Mapped {
    /// The address of `data[0]`.
    pub base: u32,
    /// The segment: file bytes then zeros up to the memory size.
    pub data: Vec<u8>,
}

/// A relocated module image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Image {
    /// The loadable segments in header order.
    pub segments: Vec<Mapped>,
}

impl Image {
    /// `len` bytes at the address `addr`, when one segment holds them.
    pub fn read(&self, addr: u32, len: usize) -> Option<&[u8]> {
        let end = u64::from(addr) + len as u64;
        let seg = self
            .segments
            .iter()
            .find(|s| addr >= s.base && end <= u64::from(s.base) + s.data.len() as u64)?;
        let at = (addr - seg.base) as usize;
        seg.data.get(at..at + len)
    }

    /// The word at `addr`.
    pub fn u32_at(&self, addr: u32) -> Option<u32> {
        self.read(addr, 4)
            .map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }

    /// The NUL-terminated string at `addr`.
    pub fn cstr_at(&self, addr: u32) -> Option<String> {
        let seg = self.segments.iter().find(|s| {
            addr >= s.base && u64::from(addr) < u64::from(s.base) + s.data.len() as u64
        })?;
        Some(cstr(&seg.data[(addr - seg.base) as usize..]))
    }
}

/// Maps the loadable segments, `bases[i]` being the address of loadable
/// segment `i`, and applies every entry of every `PT_SCE_RELA` segment.
///
/// # Errors
///
/// `bases` does not match the segment count, a relocation names a segment or
/// offset that does not exist, or a relocation cannot be applied.
pub fn load(elf: &VitaElf<'_>, bases: &[u32]) -> Result<Image> {
    let loads: Vec<_> = elf.loads().collect();
    if loads.len() != bases.len() {
        return Err(Error::Invalid("one base per loadable segment"));
    }
    let mut segments = Vec::with_capacity(loads.len());
    for (ph, &base) in loads.iter().zip(bases) {
        let mut data = elf.segment_data(ph).to_vec();
        data.resize(ph.memsz as usize, 0);
        segments.push(Mapped { base, data });
    }
    for ph in elf.phdrs.iter().filter(|p| p.kind == PT_SCE_RELA) {
        for r in reloc::parse(elf.segment_data(ph))? {
            let target = if r.symseg == NO_SEGMENT {
                r.addend
            } else {
                bases
                    .get(usize::from(r.symseg))
                    .ok_or(Error::Invalid("relocation symbol segment"))?
                    .wrapping_add(r.addend)
            };
            let seg = segments
                .get_mut(usize::from(r.datseg))
                .ok_or(Error::Invalid("relocation data segment"))?;
            let place = seg.base.wrapping_add(r.offset);
            reloc::apply(r.code, &mut seg.data, r.offset as usize, target, place)?;
        }
    }
    Ok(Image { segments })
}
