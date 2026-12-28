//! Teak Loadable Format v0 as documented in BlocksDS libnds `nds/arm9/teak/tlf.h`.

use std::collections::{BTreeMap, BTreeSet};

fn parse(bytes: &[u8]) -> Option<BTreeMap<u32, u16>> {
    let header = bytes.get(..8)?;
    if header[4] != 0 || header[6..] != [0, 0] {
        return None;
    }
    let end = 8 + 12 * usize::from(header[5]);
    let mut code = BTreeMap::new();
    let mut ranges = Vec::new();
    for item in bytes.get(8..end)?.chunks_exact(12) {
        let base = u32::from(u16::from_le_bytes([item[0], item[1]]));
        let size = usize::from(u16::from_le_bytes([item[2], item[3]]));
        let start = usize::try_from(u32::from_le_bytes(item[8..].try_into().ok()?)).ok()?;
        let limit = start.checked_add(size)?;
        if item[4] > 1
            || item[5..8] != [0, 0, 0]
            || start < end
            || size == 0
            || ranges.iter().any(|&(a, b)| a < limit && start < b)
        {
            return None;
        }
        let data = bytes.get(start..limit)?;
        ranges.push((start, limit));
        if item[4] == 1 {
            continue;
        }
        if !size.is_multiple_of(2) || base + u32::try_from(size / 2).ok()? > 0x10000 {
            return None;
        }
        for (addr, pair) in (base..).zip(data.chunks_exact(2)) {
            if code
                .insert(addr, u16::from_le_bytes([pair[0], pair[1]]))
                .is_some()
            {
                return None;
            }
        }
    }
    code.contains_key(&0).then_some(code)
}

/// Find distinct reset images in a clear cartridge resource or decompressed CPU unit.
/// Addresses are program words. Data sections remain the ARM loader's responsibility.
#[must_use]
pub fn discover(rom: &[u8]) -> Vec<BTreeMap<u32, u16>> {
    rom.windows(4)
        .enumerate()
        .filter(|(_, w)| *w == b"TLF0")
        .filter_map(|(i, _)| parse(&rom[i..]))
        .collect::<BTreeSet<_>>()
        .into_iter()
        .collect()
}
