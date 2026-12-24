//! PRX relocations.
//!
//! Two encodings exist, both addressing segments by program header index.
//!
//! Type A: sections of type `0x700000A0`, 8-byte records `r_offset`,
//! `r_info`. In `r_info`, bits 0-7 are the MIPS relocation type, bits 8-15
//! the segment whose address `r_offset` is relative to (`ofsbase`) and bits
//! 16-23 the segment whose load address the word is relocated by
//! (`addrbase`). Types: 0 none, 1 `R_MIPS_16`, 2 `R_MIPS_32`, 4
//! `R_MIPS_26`, 5 `R_MIPS_HI16`, 6 `R_MIPS_LO16`, 7 `R_MIPS_GPREL16`.
//!
//! Type B: a program header of type `0x700000A1` holding a compressed
//! program. Bytes 0-1 are zero, byte 2 is the width of the flag index
//! (`part1s`), byte 3 the width of the type index (`part2s`); then a
//! flag table (first byte is its own length, entries indexed from that
//! byte), a type table (same layout) and a stream of little-endian 16-bit
//! commands. A command's low `part1s` bits index the flag table; the next
//! `nbits` bits (the smallest `n >= 1` with `2^n >=` the index of the
//! relocation program header) are a segment index; for a relocation the next
//! `part2s` bits index the type table. Flag bit 0 clear: set the offset
//! segment and the offset (flag bits 1-2: 0 offset in the command, 2 invalid,
//! 4 a 32-bit word follows). Flag bit 0 set: emit a relocation against the
//! address segment; flag bits 1-2 give the offset step (0 signed delta in the
//! command, 2 signed high part in the command and a 16-bit low part follows,
//! 4 absolute 32-bit word follows) and bits 3-5 the HI16 addend (0 none, 8
//! keep the previous one when the last entry was a HI16, 0x10 a 16-bit word
//! follows). Type table values: 0 skipped, 1 and 5 LO16, 2 `R_MIPS_32`, 3
//! `R_MIPS_26`, 4 HI16 (with its addend), 6 and 7 the jump forms of 26.
//!
//! A HI16 pairs with the LO16 that follows it; the combined 32-bit value
//! (`hi << 16` plus the signed low half) is relocated and split again with
//! the carry. `R_MIPS_GPREL16` words are left as they are: `gp` is relative
//! to the module and moves with it.

use crate::bytes::{slice, u16_at, u32_at};
use crate::elf::{Elf, Kind, PT_LOAD, PT_PRX_RELOC2, SHT_PRX_RELOC};
use crate::error::{Error, Result};

/// What a relocation does to its word.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RelocKind {
    /// Nothing.
    None,
    /// Adds the base to the low 16 bits.
    Half16,
    /// Adds the base to the 32-bit word.
    Word32,
    /// Adds the base to a `j` or `jal` target.
    Jump26,
    /// Adds the base to a `lui` immediate pair half.
    Hi16,
    /// Adds the base to the low half of an immediate.
    Lo16,
    /// Left alone.
    GpRel16,
}

/// One resolved relocation.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Reloc {
    /// What to do.
    pub kind: RelocKind,
    /// Index (in the program header table) of the segment `offset` is in.
    pub ofs_seg: u32,
    /// Index of the segment whose load address is added.
    pub addr_seg: u32,
    /// Offset of the word within `ofs_seg`.
    pub offset: u32,
    /// For a type B HI16: the signed low half the pair carries.
    pub addend: Option<i16>,
}

/// A relocated flat image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Relocated {
    /// The runtime address of `bytes[0]`.
    pub addr: u32,
    /// The image: segments at their addresses, the rest zero.
    pub bytes: Vec<u8>,
}

fn type_a(info: u32) -> Result<RelocKind> {
    Ok(match info & 0xff {
        0 => RelocKind::None,
        1 => RelocKind::Half16,
        2 => RelocKind::Word32,
        4 => RelocKind::Jump26,
        5 => RelocKind::Hi16,
        6 => RelocKind::Lo16,
        7 => RelocKind::GpRel16,
        _ => return Err(Error::Unsupported("relocation type")),
    })
}

fn bits(cmd: u32, shift: u32, width: u32) -> u32 {
    (cmd >> shift) & ((1u32 << width) - 1)
}

struct Stream<'a> {
    b: &'a [u8],
    at: usize,
}

impl Stream<'_> {
    fn u16(&mut self) -> Result<u32> {
        let v = u16_at(self.b, self.at, "relocation program")?;
        self.at += 2;
        Ok(u32::from(v))
    }

    fn u32(&mut self) -> Result<u32> {
        let v = u32_at(self.b, self.at, "relocation program")?;
        self.at += 4;
        Ok(v)
    }
}

fn sext16(v: u32) -> i32 {
    i32::from(v as u16 as i16)
}

fn decode_b(data: &[u8], index: usize, out: &mut Vec<Reloc>) -> Result<()> {
    if data.len() < 6 || data[0] != 0 || data[1] != 0 {
        return Err(Error::Invalid("type B relocation program header"));
    }
    let part1s = u32::from(data[2]);
    let part2s = u32::from(data[3]);
    if part1s == 0 || part1s > 8 || part2s == 0 || part2s > 8 {
        return Err(Error::Invalid("type B index widths"));
    }
    let block1 = &data[4..];
    let block1s = usize::from(block1[0]);
    let block1 = slice(block1, 0, block1s, "type B flag table")?;
    let rest = &data[4 + block1s..];
    let block2s = usize::from(*rest.first().ok_or(Error::TooShort("type B type table"))?);
    let block2 = slice(rest, 0, block2s, "type B type table")?;
    let mut nbits = 1u32;
    while (1usize << nbits) < index {
        nbits += 1;
        if nbits > 16 {
            return Err(Error::Invalid("type B segment index width"));
        }
    }
    if part1s + nbits > 16 {
        return Err(Error::Invalid("type B command wider than 16 bits"));
    }
    let mut s = Stream {
        b: data,
        at: 4 + block1s + block2s,
    };
    let (mut offset, mut ofs_seg, mut addend) = (0u32, u32::MAX, 0i32);
    let mut last_type = block2s as u32;
    while s.at < data.len() {
        let cmd = s.u16()?;
        let flag_ix = bits(cmd, 0, part1s) as usize;
        if flag_ix >= block1s {
            return Err(Error::Invalid("type B flag index"));
        }
        let flag = u32::from(block1[flag_ix]);
        let seg = bits(cmd, part1s, nbits);
        if seg as usize >= index {
            return Err(Error::Invalid("type B segment index"));
        }
        if flag & 1 == 0 {
            ofs_seg = seg;
            offset = match flag & 6 {
                0 => cmd >> (part1s + nbits),
                4 => s.u32()?,
                _ => return Err(Error::Invalid("type B offset size")),
            };
            continue;
        }
        let ty_ix = bits(cmd, part1s + nbits, part2s) as usize;
        if ty_ix >= block2s {
            return Err(Error::Invalid("type B type index"));
        }
        let ty = u32::from(block2[ty_ix]);
        let shift = part1s + part2s + nbits;
        match flag & 6 {
            0 => offset = offset.wrapping_add((sext16(cmd) >> shift) as u32),
            2 => {
                let high = (sext16(cmd) >> shift) << 16;
                let low = s.u16()?;
                offset = offset.wrapping_add((high as u32) | low);
            }
            4 => offset = s.u32()?,
            _ => return Err(Error::Invalid("type B offset size")),
        }
        if ofs_seg == u32::MAX {
            return Err(Error::Invalid("type B relocation before an offset segment"));
        }
        match flag & 0x38 {
            0x00 => addend = 0,
            0x08 => {
                if last_type != 4 {
                    addend = 0;
                }
            }
            0x10 => addend = sext16(s.u16()?),
            0x18 => addend = s.u32()? as i32,
            _ => return Err(Error::Invalid("type B addend size")),
        }
        last_type = ty;
        let kind = match ty {
            0 => continue,
            1 | 5 => RelocKind::Lo16,
            2 => RelocKind::Word32,
            3 | 6 | 7 => RelocKind::Jump26,
            4 => RelocKind::Hi16,
            _ => return Err(Error::Invalid("type B relocation type")),
        };
        out.push(Reloc {
            kind,
            ofs_seg,
            addr_seg: seg,
            offset,
            addend: (kind == RelocKind::Hi16).then_some(addend as i16),
        });
    }
    Ok(())
}

impl Elf<'_> {
    /// Every relocation of the file, type A sections first, then type B
    /// programs, in file order.
    ///
    /// # Errors
    ///
    /// A section or program is malformed or names an unknown type.
    pub fn relocations(&self) -> Result<Vec<Reloc>> {
        let mut out = Vec::new();
        for sh in self.shdrs.iter().filter(|s| s.kind == SHT_PRX_RELOC) {
            let data = self.section_data(sh);
            if !data.len().is_multiple_of(8) {
                return Err(Error::Invalid("relocation section size"));
            }
            for rec in data.as_chunks::<8>().0 {
                let info = u32_at(rec, 4, "relocation")?;
                out.push(Reloc {
                    kind: type_a(info)?,
                    ofs_seg: (info >> 8) & 0xff,
                    addr_seg: (info >> 16) & 0xff,
                    offset: u32_at(rec, 0, "relocation")?,
                    addend: None,
                });
            }
        }
        for (i, ph) in self.phdrs.iter().enumerate() {
            if ph.kind == PT_PRX_RELOC2 {
                decode_b(self.segment_data(ph), i, &mut out)?;
            }
        }
        Ok(out)
    }

    /// Lays the loadable segments out in one buffer and relocates it for a
    /// load at `load_base` (the address of module address 0).
    ///
    /// # Errors
    ///
    /// A relocation names a missing segment or lies outside the image, or a
    /// static executable is asked to move.
    pub fn apply(&self, load_base: u32) -> Result<Relocated> {
        if self.kind == Kind::Exec && load_base != 0 {
            return Err(Error::Unsupported(
                "a static executable has fixed addresses",
            ));
        }
        let lo = self
            .loads()
            .map(|p| p.vaddr)
            .min()
            .ok_or(Error::Invalid("no loadable segment"))?;
        let hi = self
            .loads()
            .map(|p| u64::from(p.vaddr) + u64::from(p.memsz))
            .max()
            .unwrap_or(0);
        if hi - u64::from(lo) > 1 << 28 {
            return Err(Error::Invalid("image larger than 256 MiB"));
        }
        let mut img = vec![0u8; (hi - u64::from(lo)) as usize];
        for p in self.loads() {
            let at = (p.vaddr - lo) as usize;
            img[at..at + p.filesz as usize].copy_from_slice(self.segment_data(p));
        }
        let relocs = self.relocations()?;
        let seg = |i: u32| {
            self.phdrs
                .get(i as usize)
                .filter(|p| p.kind == PT_LOAD)
                .ok_or(Error::Invalid(
                    "relocation names a segment that is not loadable",
                ))
        };
        let word = |img: &[u8], at: usize| -> Result<u32> { u32_at(img, at, "relocated word") };
        for (n, r) in relocs.iter().enumerate() {
            let at = u64::from(seg(r.ofs_seg)?.vaddr) + u64::from(r.offset) - u64::from(lo);
            let at =
                usize::try_from(at).map_err(|_| Error::Invalid("relocation outside the image"))?;
            let base = load_base.wrapping_add(seg(r.addr_seg)?.vaddr);
            let w = word(&img, at)?;
            let new = match r.kind {
                RelocKind::None | RelocKind::GpRel16 => w,
                RelocKind::Word32 => w.wrapping_add(base),
                RelocKind::Half16 => (w & 0xffff_0000) | (w.wrapping_add(base) & 0xffff),
                RelocKind::Lo16 => (w & 0xffff_0000) | ((w & 0xffff).wrapping_add(base) & 0xffff),
                RelocKind::Jump26 => {
                    let target = ((w & 0x03ff_ffff) << 2).wrapping_add(base);
                    (w & 0xfc00_0000) | ((target >> 2) & 0x03ff_ffff)
                }
                RelocKind::Hi16 => {
                    let low = match r.addend {
                        Some(a) => i32::from(a),
                        None => {
                            let pair = relocs[n + 1..]
                                .iter()
                                .find(|q| q.kind == RelocKind::Lo16 && q.addr_seg == r.addr_seg)
                                .ok_or(Error::Invalid("HI16 without a following LO16"))?;
                            let pat = u64::from(seg(pair.ofs_seg)?.vaddr) + u64::from(pair.offset)
                                - u64::from(lo);
                            let pat = usize::try_from(pat)
                                .map_err(|_| Error::Invalid("relocation outside the image"))?;
                            sext16(word(&img, pat)?)
                        }
                    };
                    let sum = ((w & 0xffff) << 16)
                        .wrapping_add(low as u32)
                        .wrapping_add(base);
                    (w & 0xffff_0000) | (sum.wrapping_add(0x8000) >> 16)
                }
            };
            img[at..at + 4].copy_from_slice(&new.to_le_bytes());
        }
        Ok(Relocated {
            addr: load_base.wrapping_add(lo),
            bytes: img,
        })
    }
}
