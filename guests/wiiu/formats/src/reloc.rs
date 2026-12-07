//! Applying an RPX's relocations.
//!
//! The file is linked at fixed addresses (code at `0x0200_0000`, data at
//! `0x1000_0000`, the loader's own sections at `0xC000_0000`), so every
//! relocation is an absolute-address RELA entry in a section named by
//! `sh_info`; `r_offset` is the address of the word, not an offset in the
//! section. What cannot be known at link time is where the imports live:
//! the caller's resolver gives each its address.

use std::collections::HashMap;

use crate::error::{Error, Result};
use crate::rpx::{Image, Import, Rpx, Segment};

// coverage: wiiu/formats reloc.0
/// `R_PPC_NONE`.
pub const R_PPC_NONE: u32 = 0;
/// `R_PPC_ADDR32`.
pub const R_PPC_ADDR32: u32 = 1;
/// `R_PPC_ADDR16_LO`.
pub const R_PPC_ADDR16_LO: u32 = 4;
/// `R_PPC_ADDR16_HI`.
pub const R_PPC_ADDR16_HI: u32 = 5;
/// `R_PPC_ADDR16_HA`.
pub const R_PPC_ADDR16_HA: u32 = 6;
/// `R_PPC_REL24`.
pub const R_PPC_REL24: u32 = 10;
/// `R_PPC_REL14`.
pub const R_PPC_REL14: u32 = 11;
/// `R_PPC_REL32`.
pub const R_PPC_REL32: u32 = 26;
// coverage: wiiu/formats reloc.68
/// `R_PPC_DTPMOD32` (thread-local module index).
pub const R_PPC_DTPMOD32: u32 = 68;
// coverage: wiiu/formats reloc.78
/// `R_PPC_DTPREL32` (thread-local offset).
pub const R_PPC_DTPREL32: u32 = 78;
/// `R_PPC_EMB_SDA21`.
pub const R_PPC_EMB_SDA21: u32 = 109;
/// `R_PPC_GHS_REL16_HA`.
pub const R_PPC_GHS_REL16_HA: u32 = 251;
/// `R_PPC_GHS_REL16_HI`.
pub const R_PPC_GHS_REL16_HI: u32 = 252;
/// `R_PPC_GHS_REL16_LO`.
pub const R_PPC_GHS_REL16_LO: u32 = 253;

const SHF_WRITE: u32 = 1;
const SHT_RELA: u32 = 4;
const SHT_NOBITS: u32 = 8;

fn fail<T>(at: u32, kind: u32, why: impl Into<String>) -> Result<T> {
    Err(Error::Reloc {
        at,
        kind,
        why: why.into(),
    })
}

pub(crate) fn load(rpx: &Rpx, resolve: &mut dyn FnMut(&Import) -> u32) -> Result<Image> {
    let mut data: Vec<Vec<u8>> = rpx.sections.iter().map(|s| s.data.clone()).collect();
    let mut addr_of_import = HashMap::new();
    let mut imports = Vec::with_capacity(rpx.imports.len());
    for im in &rpx.imports {
        let a = resolve(im);
        addr_of_import.insert(im.symbol, a);
        imports.push((im.clone(), a));
    }
    let (sda, sda2) = match &rpx.file_info {
        Some(f) => (f.sda_base(), f.sda2_base()),
        None => (0, 0),
    };
    let mut deferred = Vec::new();

    for rs in rpx.sections.iter().filter(|s| s.kind == SHT_RELA) {
        let target = rs.info as usize;
        let Some(ts) = rpx.sections.get(target) else {
            return fail(
                0,
                0,
                format!(
                    "relocation section {} targets missing section {target}",
                    rs.name
                ),
            );
        };
        if ts.kind == SHT_NOBITS {
            continue;
        }
        for e in rs.data.chunks_exact(12) {
            let place = u32::from_be_bytes([e[0], e[1], e[2], e[3]]);
            let info = u32::from_be_bytes([e[4], e[5], e[6], e[7]]);
            let addend = i32::from_be_bytes([e[8], e[9], e[10], e[11]]);
            let (sym, kind) = (info >> 8, info & 0xff);
            if kind == R_PPC_NONE {
                continue;
            }
            if kind == R_PPC_DTPMOD32 || kind == R_PPC_DTPREL32 {
                deferred.push((place, kind, sym, addend));
                continue;
            }
            let mut weak_undef = false;
            let s = match addr_of_import.get(&sym) {
                Some(&a) => a,
                None => match rpx.symbols.get(sym as usize) {
                    Some(sy) if sy.shndx != 0 || sym == 0 => sy.value,
                    // An undefined weak symbol (STB_WEAK) resolves to 0.
                    Some(sy) if sy.info >> 4 == 2 => {
                        weak_undef = true;
                        0
                    }
                    Some(sy) => {
                        return fail(place, kind, format!("symbol {} is undefined", sy.name));
                    }
                    None => {
                        return fail(place, kind, format!("symbol index {sym} is out of range"));
                    }
                },
            };
            let off = match place.checked_sub(ts.addr) {
                Some(o)
                    if (o as usize) + 4 <= data[target].len()
                        || (kind == R_PPC_ADDR16_LO
                            || kind == R_PPC_ADDR16_HI
                            || kind == R_PPC_ADDR16_HA)
                            && (o as usize) + 2 <= data[target].len() =>
                {
                    o as usize
                }
                _ => return fail(place, kind, format!("outside section {}", ts.name)),
            };
            let v = s.wrapping_add(addend as u32);
            let d = &mut data[target];
            let rel = v.wrapping_sub(place);
            // coverage:region wiiu/formats prefix=reloc.
            match kind {
                R_PPC_ADDR32 => d[off..off + 4].copy_from_slice(&v.to_be_bytes()),
                R_PPC_REL32 => d[off..off + 4].copy_from_slice(&rel.to_be_bytes()),
                R_PPC_ADDR16_LO => d[off..off + 2].copy_from_slice(&(v as u16).to_be_bytes()),
                R_PPC_ADDR16_HI => {
                    d[off..off + 2].copy_from_slice(&((v >> 16) as u16).to_be_bytes())
                }
                R_PPC_ADDR16_HA => {
                    d[off..off + 2]
                        .copy_from_slice(&((v.wrapping_add(0x8000) >> 16) as u16).to_be_bytes());
                }
                R_PPC_GHS_REL16_LO => d[off..off + 2].copy_from_slice(&(rel as u16).to_be_bytes()),
                R_PPC_GHS_REL16_HI => {
                    d[off..off + 2].copy_from_slice(&((rel >> 16) as u16).to_be_bytes())
                }
                R_PPC_GHS_REL16_HA => {
                    d[off..off + 2]
                        .copy_from_slice(&((rel.wrapping_add(0x8000) >> 16) as u16).to_be_bytes());
                }
                // A call to an undefined weak function: the linker's own
                // answer is a no-op in place of the call.
                R_PPC_REL24 if weak_undef => {
                    d[off..off + 4].copy_from_slice(&0x6000_0000u32.to_be_bytes())
                }
                R_PPC_REL24 => {
                    let delta = rel as i32;
                    if rel & 3 != 0 || !(-0x0200_0000..0x0200_0000).contains(&delta) {
                        return fail(
                            place,
                            kind,
                            format!("branch to {v:#010x} is out of reach or unaligned"),
                        );
                    }
                    let w = u32::from_be_bytes([d[off], d[off + 1], d[off + 2], d[off + 3]]);
                    let w = (w & 0xFC00_0003) | (rel & 0x03FF_FFFC);
                    d[off..off + 4].copy_from_slice(&w.to_be_bytes());
                }
                R_PPC_REL14 => {
                    let delta = rel as i32;
                    if rel & 3 != 0 || !(-0x8000..0x8000).contains(&delta) {
                        return fail(
                            place,
                            kind,
                            format!("branch to {v:#010x} is out of reach or unaligned"),
                        );
                    }
                    let w = u32::from_be_bytes([d[off], d[off + 1], d[off + 2], d[off + 3]]);
                    let w = (w & 0xFFFF_0003) | (rel & 0xFFFC);
                    d[off..off + 4].copy_from_slice(&w.to_be_bytes());
                }
                R_PPC_EMB_SDA21 => {
                    let home = rpx
                        .symbols
                        .get(sym as usize)
                        .map(|y| y.shndx as usize)
                        .and_then(|i| rpx.sections.get(i));
                    let name = home.map_or("", |h| h.name.as_str());
                    let (reg, base) = if name.starts_with(".sdata2") || name.starts_with(".sbss2") {
                        (2u32, sda2)
                    } else if name.starts_with(".sdata") || name.starts_with(".sbss") {
                        (13, sda)
                    } else if v < 0x8000 {
                        (0, 0)
                    } else {
                        return fail(
                            place,
                            kind,
                            format!("{v:#010x} is in neither small-data area"),
                        );
                    };
                    let delta = v.wrapping_sub(base) as i32;
                    if !(-0x8000..0x8000).contains(&delta) {
                        return fail(place, kind, format!("{v:#010x} is out of reach of r{reg}"));
                    }
                    let w = u32::from_be_bytes([d[off], d[off + 1], d[off + 2], d[off + 3]]);
                    let w = (w & !0x001F_FFFF) | (reg << 16) | (delta as u32 & 0xFFFF);
                    d[off..off + 4].copy_from_slice(&w.to_be_bytes());
                }
                _ => return fail(place, kind, "unsupported relocation type"),
            }
            // coverage:end
        }
    }

    let mut segments: Vec<Segment> = rpx
        .sections
        .iter()
        .enumerate()
        .filter(|(_, s)| s.loads())
        .map(|(i, s)| Segment {
            name: s.name.clone(),
            addr: s.addr,
            data: if s.kind == SHT_NOBITS {
                vec![0; s.size as usize]
            } else {
                std::mem::take(&mut data[i])
            },
            exec: s.is_exec(),
            write: s.flags & SHF_WRITE != 0,
        })
        .collect();
    segments.sort_by_key(|s| s.addr);
    Ok(Image {
        entry: rpx.entry,
        segments,
        imports,
        deferred,
    })
}
