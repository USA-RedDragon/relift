//! Teak Loadable Format v0 as documented in BlocksDS libnds `nds/arm9/teak/tlf.h`.

use std::collections::BTreeMap;

fn parse(bytes: &[u8]) -> Option<BTreeMap<u32, u16>> {
    let header = bytes.get(..8)?;
    if header[4] != 0 || header[6..] != [0, 0] {
        return None;
    }
    let end = 8 + 12 * usize::from(header[5]);
    let mut code = BTreeMap::new();
    let mut ranges = Vec::new();
    for item in bytes.get(8..end)?.as_chunks::<12>().0 {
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
        for (addr, pair) in (base..).zip(data.as_chunks::<2>().0) {
            if code.insert(addr, u16::from_le_bytes(*pair)).is_some() {
                return None;
            }
        }
    }
    code.contains_key(&0).then_some(code)
}

/// Read a single bounded Teak resource from its start.
#[must_use]
pub fn discover(resource: &[u8]) -> Option<BTreeMap<u32, u16>> {
    resource
        .starts_with(b"TLF0")
        .then(|| parse(resource))
        .flatten()
}
