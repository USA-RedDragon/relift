//! AGC v24 compute header reading. Launch admission is deliberately separate.

use super::{BoxError, at, word};
use std::collections::{BTreeMap, BTreeSet};

#[derive(Debug, PartialEq)]
pub(super) struct Extent {
    pub bytes: usize,
    pub wave64: Option<bool>,
}

pub(super) struct Header<'a> {
    pub code: &'a [u8],
    pub rsrc1: u32,
    pub rsrc2: u32,
    pub rsrc3: u32,
    pub threads: [u32; 3],
    pub wave64: Option<bool>,
    legacy_unique: bool,
}

impl Header<'_> {
    pub(super) fn live_options(&self) -> Option<relift_gpu_amdgpu::lower::Options> {
        let wave64 = self.wave64?;
        let lanes = self.threads.into_iter().try_fold(1u32, u32::checked_mul)?;
        let users = (self.rsrc2 >> 1) & 31;
        let groups = (self.rsrc2 >> 7) & 7;
        let components = (self.rsrc2 >> 11) & 3;
        let blocks = (self.rsrc2 >> 15) & 0x1ff;
        let multiwave = self.threads == [128, 1, 1] && self.rsrc2 == 0x88;
        if !self.legacy_unique
            || self.rsrc3 != 0
            || self.rsrc2 & !0x00ff_9bbe != 0
            || !(2..=16).contains(&users)
            || components > 2
            || blocks > 128
            || (!multiwave && !(1..=if wave64 { 64 } else { 32 }).contains(&lanes))
        {
            return None;
        }
        let mut o = relift_gpu_amdgpu::lower::Options::compute_wave(
            users,
            self.threads,
            groups,
            components,
        );
        o.workgroup.as_mut()?.lds_blocks = blocks;
        o.wave64 = wave64;
        o.float_mode = (self.rsrc1 >> 12) as u8;
        o.ieee = self.rsrc1 & 0x800000 != 0;
        Some(o)
    }

    pub(super) fn legacy(&self) -> bool {
        self.legacy_unique
            && self.rsrc3 == 0
            && self.threads[1..] == [1, 1]
            && self.rsrc2 & !0xbe == 0
            && self.rsrc2 & 0x3e <= 32
            && (self.threads == [1, 1, 1]
                || self.rsrc2 == 0x88 && matches!(self.threads, [2..=64, 1, 1]))
    }
}

/// Kyty 4733b7e1 Shader.h:947–952,974–995 and Graphics.cpp:1445–1457:
/// `specials` is a self-relative field and its third member is dispatch_modifier.
fn wave64(data: &[u8]) -> Option<bool> {
    let size = usize::from(u16::from_le_bytes(data[88..90].try_into().ok()?));
    let extent = word(&data[64..]) as usize;
    let offset = i64::from_le_bytes(data[40..48].try_into().ok()?);
    let start = 40usize.checked_add_signed(isize::try_from(offset).ok()?)?;
    let end = start.checked_add(size)?;
    if size < 20 || start < 96 || start % 4 != 0 || end > extent {
        return None;
    }
    let specials = data.get(start..end)?;
    Some(word(&specials[16..]) & 0x8000 == 0)
}

pub(super) fn header<'a>(loads: &[(u64, &'a [u8])], addr: u64, pc: u64) -> Option<Header<'a>> {
    let data = at(loads, addr)?;
    let h = data.get(..96)?;
    if &h[..8] != b"1234\x18\0\0\0" || h[90] != 0 || !pc.is_multiple_of(256) {
        return None;
    }
    let len = word(&h[68..]) as usize;
    if len == 0 || !len.is_multiple_of(4) {
        return None;
    }
    let code = at(loads, pc)?.get(..len)?;
    let offset = i64::from_le_bytes(h[32..40].try_into().ok()?);
    let table = addr.checked_add(32)?.checked_add_signed(offset)?;
    let count = usize::from(h[92]);
    let table = at(loads, table)?.get(..count * 8)?;
    let mut regs = BTreeMap::new();
    let mut legacy_unique = true;
    for pair in table.as_chunks::<8>().0 {
        let reg = word(pair);
        if reg != 0x22a {
            let v = word(&pair[4..]);
            if let Some(old) = regs.insert(reg, v) {
                if old != v {
                    return None;
                }
                legacy_unique = false;
            }
        }
    }
    if regs.get(&0x20c) != Some(&0) || regs.get(&0x20d) != Some(&0) {
        return None;
    }
    Some(Header {
        code,
        rsrc1: *regs.get(&0x212)?,
        rsrc2: *regs.get(&0x213)?,
        rsrc3: *regs.get(&0x228)?,
        threads: [*regs.get(&0x207)?, *regs.get(&0x208)?, *regs.get(&0x209)?],
        wave64: wave64(data),
        legacy_unique,
    })
}

#[derive(Default)]
struct Rows {
    wave: u8,
    states: BTreeSet<[u32; 6]>,
}

#[derive(Default)]
pub(super) struct Widths(BTreeMap<(u64, Vec<u8>), Rows>);

impl Widths {
    pub(super) fn resolve(&self, pc: u64, code: &[u8]) -> Option<bool> {
        Self::unique(self.0.get(&(pc, code.to_vec()))?.wave)
    }

    pub(super) fn at_entry(&self, pc: u64, data: &[u8]) -> Result<Option<Extent>, String> {
        let mut found = None;
        for ((_, code), row) in self
            .0
            .range((pc, Vec::new())..)
            .take_while(|((addr, _), _)| *addr == pc)
        {
            if data.starts_with(code) {
                if found.is_some() {
                    return Err("ambiguous compute header extent".into());
                }
                found = Some(Extent {
                    bytes: code.len(),
                    wave64: Self::unique(row.wave),
                });
            }
        }
        Ok(found)
    }

    fn unique(bits: u8) -> Option<bool> {
        match bits {
            1 => Some(false),
            2 => Some(true),
            _ => None,
        }
    }

    pub(super) fn insert(&mut self, pc: u64, h: &Header<'_>) {
        let row = self.0.entry((pc, h.code.to_vec())).or_default();
        row.wave |= match h.wave64 {
            Some(false) => 1,
            Some(true) => 2,
            None => 4,
        };
        let [x, y, z] = h.threads;
        row.states.insert([x, y, z, h.rsrc1, h.rsrc2, h.rsrc3]);
    }

    /// Little endian: signature, group count, then per group PGM, full byte
    /// extent, width bits (1=W32, 2=W64, 4=unreadable; any mixed bits are
    /// ambiguous), SH state count, exact
    /// code bytes, then XYZ and RSRC1/2/3 dwords for every distinct state.
    pub(super) fn emit(&self) -> Result<Vec<u8>, BoxError> {
        let mut out = b"RLWID\x01\0\0".to_vec();
        out.extend(u32::try_from(self.0.len())?.to_le_bytes());
        for ((pc, code), rows) in &self.0 {
            out.extend(pc.to_le_bytes());
            out.extend(u32::try_from(code.len())?.to_le_bytes());
            out.extend(u32::from(rows.wave).to_le_bytes());
            out.extend(u32::try_from(rows.states.len())?.to_le_bytes());
            out.extend(code);
            for state in &rows.states {
                for value in state {
                    out.extend(value.to_le_bytes());
                }
            }
        }
        Ok(out)
    }
}
