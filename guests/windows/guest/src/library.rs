//! A closed, nonidentity AMD64 image for a host library (no OS PE merge).

use crate::program::Image;
use relift_guest::{Mapping, ModulePlan};
use std::collections::BTreeMap;

/// Leave the low guard and import range unmapped.
pub const BASE: u64 = 0x10000;

/// Place a DLL and collect its standalone loader obligations.
///
/// # Errors
/// Unsupported relocation, import, TLS or mapping.
pub fn plan(file: Vec<u8>, gates: &BTreeMap<String, u64>) -> Result<(Image, ModulePlan), String> {
    let mut img = Image::parse("library.dll", file)?;
    if !img.pe.is_dll() || img.pe.is_managed() {
        return Err("expected native AMD64 DLL".into());
    }
    let alignment = img.pe.section_alignment;
    let high = img
        .pe
        .sections
        .iter()
        .map(|s| u64::from(s.rva) + u64::from(s.mem_size()))
        .max()
        .unwrap_or(0);
    if !alignment.is_power_of_two()
        || high == 0
        || high > i32::MAX as u64
        || high.next_multiple_of(u64::from(alignment)) != u64::from(img.pe.size_of_image)
    {
        return Err("invalid PE image extent or alignment".into());
    }
    for (rva, ty) in img.pe.relocations() {
        if ty != 0 && (ty != 10 || img.pe.at(rva).is_none_or(|v| v.len() < 8)) {
            return Err(format!("unsupported PE relocation {ty} at RVA {rva:#x}"));
        }
    }
    img.rebase(BASE)?;
    let pe = &img.pe;
    let mut mappings = vec![Mapping {
        range: BASE..BASE + pe.headers.len() as u64,
        bytes: pe.headers.clone(),
        writable: false,
        executable: false,
    }];
    for s in &pe.sections {
        let lo = BASE + u64::from(s.rva);
        let hi = lo + u64::from(s.mem_size());
        if lo == hi {
            continue;
        }
        if hi > BASE + u64::from(pe.size_of_image) || s.write() && s.exec() {
            return Err(format!("invalid PE section at {lo:#x}"));
        }
        mappings.push(Mapping {
            range: lo..hi,
            bytes: s.raw[..s.raw.len().min(s.mem_size() as usize)].to_vec(),
            writable: s.write(),
            executable: s.exec(),
        });
    }
    mappings.sort_by_key(|m| m.range.start);
    if mappings
        .windows(2)
        .any(|p| p[0].range.end > p[1].range.start)
    {
        return Err("overlapping PE sections".into());
    }
    for import in pe.imports().into_iter().chain(pe.delay_imports()) {
        let dll = import.dll.to_ascii_lowercase();
        for entry in import.entries {
            let symbol = match entry.name {
                relift_objfile::pe::ImportName::Name(_, name) => name,
                relift_objfile::pe::ImportName::Ordinal(n) => format!("#{n}"),
            };
            let name = format!("{dll}!{symbol}");
            let gate = gates
                .get(&name)
                .ok_or_else(|| format!("unbound PE import {name}"))?;
            let va = BASE + u64::from(entry.iat);
            let m = mappings
                .iter_mut()
                .find(|m| m.range.contains(&va) && !m.executable)
                .ok_or_else(|| format!("invalid IAT address {va:#x}"))?;
            let offset = (va - m.range.start) as usize;
            m.bytes
                .get_mut(offset..offset + 8)
                .ok_or("truncated IAT slot")?
                .copy_from_slice(&gate.to_le_bytes());
        }
    }
    let (tls, tp_relative, init) = match pe.tls() {
        Some(t) => thread_block(pe, &t, &mut mappings)?,
        None => (vec![], vec![], vec![]),
    };
    let mut exports = BTreeMap::new();
    for export in pe.exports().1 {
        let pc = BASE + u64::from(export.rva);
        if let Some(name) = export.name
            && export.forward.is_none()
            && img.is_code(pc)
            && exports.insert(name.clone(), pc).is_some()
        {
            return Err(format!("ambiguous PE export {name}"));
        }
    }
    let entry = (pe.entry != 0).then(|| BASE + u64::from(pe.entry));
    if entry.is_some_and(|pc| !img.is_code(pc)) || init.iter().any(|&pc| !img.is_code(pc)) {
        return Err("invalid PE entry or TLS callback".into());
    }
    Ok((
        img,
        ModulePlan {
            mappings,
            tls,
            tp_relative,
            entry,
            fini: init.clone(),
            init,
            exports,
        },
    ))
}

/// TEB fields a no-CRT image reads through `gs`.
const TEB_SELF: u32 = 0x30;
const TEB_TLS: u32 = 0x58;
/// The one-slot `ThreadLocalStoragePointer` array follows the TEB prefix.
const SLOTS: u32 = 0x60;
/// Keep each thread's block inside its 64 KiB thread-pointer window.
const BLOCK_LIMIT: usize = 0x8000;

/// Thread template, its thread-pointer-relative words, TLS callbacks.
type ThreadBlock = (Vec<u8>, Vec<u32>, Vec<u64>);

/// A thread block: TEB prefix, slot array, then the module's static TLS,
/// with `_tls_index` fixed at slot 0.
fn thread_block(
    pe: &relift_objfile::pe::Pe,
    t: &relift_objfile::pe::Tls,
    mappings: &mut [Mapping],
) -> Result<ThreadBlock, String> {
    let align = match (t.characteristics >> 20) & 15 {
        0 => 16,
        n => 1usize << (n - 1),
    }
    .max(16);
    let size = t
        .end
        .checked_sub(t.start)
        .ok_or("invalid PE TLS template")?;
    let data = (SLOTS as usize + 8).next_multiple_of(align);
    let total = (size as usize)
        .checked_add(t.zero_fill as usize)
        .and_then(|n| n.checked_add(data))
        .filter(|&n| n <= BLOCK_LIMIT && align <= 4096)
        .ok_or("unsupported PE TLS size or alignment")?;
    let mut block = vec![0u8; total];
    if size != 0 {
        let bytes = pe
            .at(pe.rva_of(t.start))
            .filter(|b| b.len() as u64 >= size)
            .ok_or("PE TLS template outside the image")?;
        block[data..data + size as usize].copy_from_slice(&bytes[..size as usize]);
    }
    block[TEB_TLS as usize..][..8].copy_from_slice(&u64::from(SLOTS).to_le_bytes());
    block[SLOTS as usize..][..8].copy_from_slice(&(data as u64).to_le_bytes());
    let index = mappings
        .iter_mut()
        .find(|m| m.writable && m.range.start <= t.index && t.index + 4 <= m.range.end)
        .ok_or("PE _tls_index outside writable data")?;
    let offset = (t.index - index.range.start) as usize;
    let filled = (offset + 4).min(index.bytes.len());
    if let Some(slot) = index.bytes.get_mut(offset..filled) {
        slot.fill(0);
    }
    Ok((block, vec![TEB_SELF, TEB_TLS, SLOTS], t.callbacks.clone()))
}
