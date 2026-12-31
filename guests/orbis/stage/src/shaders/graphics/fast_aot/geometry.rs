//! Owned FAST point identities. No catalog insertion, import, dispatch or live evidence.

use super::super::graphics_reachable;
use super::{Key, Pixel, PointPair, emit_point_pair, word};
use relift_gpu_amdgpu::lower::fast_aot::Obligation;
use relift_gpu_amdgpu::lower::fast_body::EntryLayout;
use std::collections::BTreeMap;

#[cfg(test)]
mod tests;
pub mod unit;

/// The complete per-worker-count executable, not a digest or a lookup index.
#[derive(Clone, PartialEq, Eq)]
pub struct GeometryVariant {
    pub waves: u32,
    pub entry: EntryLayout,
    pub compute: Box<[u32]>,
}

/// Candidate projection. All spans carry their exact element counts. Absent
/// optional keys are distinct from populated keys, including all-zero keys.
/// Only the compiler can turn original inputs into a trusted GeometryPin.
#[derive(Clone, PartialEq, Eq)]
pub struct GeometryRecord {
    pub version: u32,
    pub stage: u8,
    pub wave_size: u32,
    pub header: Box<[u32]>,
    pub payload: Box<[u32]>,
    pub reachable: Box<[u32]>,
    pub sh: BTreeMap<u32, u32>,
    pub context: BTreeMap<u32, u32>,
    /// One group; index, merged s3, EXEC halves, SCC and VCC halves per wave.
    pub groups: u32,
    pub start_valid: u32,
    /// Require every declared user at match, even those omitted from binding 0.
    pub users: Box<[u8]>,
    pub entry_users: Box<[u8]>,
    pub omitted_users: Box<[u8]>,
    pub rows: Box<[(u8, u64)]>,
    pub ranges: Option<u32>,
    pub images: u32,
    pub image_capacity: u32,
    pub publication_abi: u32,
    pub link_key: Option<[u32; 9]>,
    pub link_extension: Option<[u32; 4]>,
    pub scratch_words: u32,
    pub publication_words: u32,
    /// ABI, set, binding for the immutable math bank.
    pub math: Option<[u32; 3]>,
    pub math_required: bool,
    pub nan_stop: bool,
    pub required: Vec<Obligation>,
    pub reader: Box<[u32]>,
    pub variants: [GeometryVariant; 2],
}

/// Independent original and both joined variants. Do not persist private data.
pub struct GeometryPin(GeometryRecord);

pub(super) struct Registers {
    pub(super) sh: BTreeMap<u32, u32>,
    pub(super) context: BTreeMap<u32, u32>,
}

/// Mirror the relative spans accepted by the detached AGC relocation check.
/// A non-null pointer with no entries still needs an aligned in-header target.
pub(super) fn check_header(h: &[u8], code: &[u8]) -> Result<Registers, &'static str> {
    header_for(h, code, Launch::Point)
}

/// Identity only. Neither these register fields nor the amplification factor
/// establish the number of groups, waves, invocations or available slots.
fn check_unit_header(h: &[u8], code: &[u8]) -> Result<Registers, &'static str> {
    header_for(h, code, Launch::Unit)
}

enum Launch {
    Point,
    Unit,
}

fn header_for(h: &[u8], code: &[u8], launch: Launch) -> Result<Registers, &'static str> {
    if !(96..=65536).contains(&h.len())
        || !h.len().is_multiple_of(4)
        || &h[..8] != b"1234\x18\0\0\0"
        || h[90] != 2
        || word(&h[64..]) as usize != h.len()
    {
        return Err("header");
    }
    if h[16..24] != [0; 8] {
        return Err("relocated");
    }
    if !(4..=1_048_576).contains(&code.len())
        || !code.len().is_multiple_of(4)
        || word(&h[68..]) as usize != code.len()
    {
        return Err("extent");
    }
    let cx_bytes = 8 * usize::from(h[91]);
    let sh_bytes = 8 * usize::from(h[92]);
    if h[92] < 2 {
        return Err("sh_count");
    }
    let short = |i: usize| usize::from(u16::from_le_bytes([h[i], h[i + 1]]));
    if short(88) < 20 {
        return Err("special_size");
    }
    let mut spans = Vec::new();
    let mut span = |field: usize, bytes: usize, align: usize| {
        let delta = u64::from_le_bytes(h[field..field + 8].try_into().ok()?);
        if delta == 0 {
            return (bytes == 0).then_some(0);
        }
        let at = field.checked_add(usize::try_from(delta).ok()?)?;
        let end = at.checked_add(bytes)?;
        if at < 96 || !at.is_multiple_of(align) || end > h.len() {
            return None;
        }
        if bytes != 0 {
            if spans.iter().any(|&(lo, hi)| at < hi && lo < end) {
                return None;
            }
            spans.push((at, end));
        }
        Some(at)
    };
    let user = span(8, 56, 8).ok_or("user_table")?;
    let cx = span(24, cx_bytes, 4).ok_or("context_table")?;
    let sh = span(32, sh_bytes, 4).ok_or("sh_table")?;
    span(40, short(88), 4).ok_or("special_table")?;
    let inputs = (word(&h[80..]) as usize).checked_mul(4).ok_or("inputs")?;
    span(48, inputs, 4).ok_or("inputs")?;
    span(56, 4 * short(86), 4).ok_or("outputs")?;
    for i in 0..5 {
        span(user + 8 * i, 2 * short(user + 44 + 2 * i), 2).ok_or("user_subtable")?;
    }
    if word(&h[sh..]) != 0xc8 || word(&h[sh + 8..]) != 0xc9 {
        return Err("program_order");
    }
    if word(&h[sh + 4..]) != 0 || word(&h[sh + 12..]) != 0 {
        return Err("program_value");
    }
    let mut result = Registers {
        sh: BTreeMap::new(),
        context: BTreeMap::new(),
    };
    const CHECKSUM: u32 = 0x80;
    let required = [0x1b1, 0x1c2, 0x1c3, 0x207, 0x2d3, 0x2e4];
    let mut extended = false;
    for pair in h[cx..cx + cx_bytes].as_chunks::<8>().0 {
        let reg = word(pair);
        if !required.contains(&reg) && reg != 0x1ff {
            if !matches!(reg, 0x291 | 0x2ce | 0x2ab) {
                return Err("context_unknown");
            }
            extended = true;
        }
        if result.context.insert(reg, word(&pair[4..])).is_some() {
            return Err("context_duplicate");
        }
    }
    if !required.iter().all(|r| result.context.contains_key(r)) {
        return Err("context_missing");
    }
    if matches!(launch, Launch::Unit) {
        if result.context[&0x2d3] != 1 {
            return Err("unit_subgroup");
        }
        if !extended && result.context.get(&0x1ff).is_some_and(|&v| v != 64) {
            return Err("unit_max_output");
        }
    }
    if extended {
        if !result.context.contains_key(&0x2ab) || result.context.len() != 10 {
            return Err("context_missing");
        }
        let fields = match launch {
            Launch::Point => [
                (0x291, 0x400801, "context_launch"),
                (0x1ff, 128, "context_launch"),
                (0x2ce, 128, "context_launch"),
            ],
            Launch::Unit => [
                (0x291, 64 | (64 << 11) | (64 << 22), "unit_onchip"),
                (0x1ff, 64, "unit_max_output"),
                (0x2ce, 0, "unit_max_vertices"),
            ],
        };
        for (reg, expected, reason) in fields {
            if result.context.get(&reg) != Some(&expected) {
                return Err(reason);
            }
        }
    }
    let entries = h[sh..sh + sh_bytes].as_chunks::<8>().0;
    for pair in entries {
        let reg = word(pair);
        if extended && reg == CHECKSUM {
            continue;
        }
        if !matches!(reg, 0xc8 | 0xc9 | 0x8a | 0x8b | CHECKSUM) {
            return Err("sh_unknown");
        }
        if result.sh.insert(reg, word(&pair[4..])).is_some() {
            return Err("sh_duplicate");
        }
    }
    if extended
        && !entries
            .iter()
            .map(|pair| word(pair))
            .eq([0xc8, 0xc9, CHECKSUM, CHECKSUM, 0x8a, 0x8b])
    {
        return Err("checksum_order");
    }
    if !result.sh.contains_key(&0x8a) || !result.sh.contains_key(&0x8b) {
        return Err("sh_missing");
    }
    Ok(result)
}

impl GeometryPin {
    /// Compile from the complete pre-relocation record and explicit conditional
    /// launch and pixel keys. No evidence, callback, row or module is accepted.
    pub fn compile(
        header: &[u8],
        code: &[u8],
        users: &[u8],
        math_bank: bool,
        pixel: Option<Pixel<'_>>,
        ranges: Option<u32>,
    ) -> Result<Self, String> {
        let regs = check_header(header, code)?;
        let key = Key::from_tables(header, code, users, math_bank, regs.sh, regs.context)?;
        let (reachable, _) = graphics_reachable(code)?;
        emit_point_pair(&key, pixel, ranges, |pair| {
            let [a, _] = &pair.variants;
            if reachable.is_empty() || !a.original.starts_with(&reachable) {
                return Err("FAST reachable identity".into());
            }
            let publication_abi = match (a.link_key, a.link_extension, pixel) {
                (None, None, None) => 1,
                (Some([2, ..]), None, Some(_)) => 2,
                (Some([3, ..]), Some(_), Some(_)) => 3,
                _ => return Err("FAST publication key".into()),
            };
            let header = header
                .as_chunks::<4>()
                .0
                .iter()
                .copied()
                .map(u32::from_le_bytes)
                .collect();
            Ok(Self(GeometryRecord {
                version: PointPair::VERSION,
                stage: 2,
                wave_size: 64,
                header,
                payload: a.original.into(),
                reachable: reachable.into_boxed_slice(),
                sh: pair.sh.clone(),
                context: pair.context.clone(),
                groups: 1,
                start_valid: 127,
                users: a.users.as_slice().into(),
                entry_users: a.entry_users.as_slice().into(),
                omitted_users: a.unsupplied_users.as_slice().into(),
                rows: a.rows.as_slice().into(),
                ranges: a.ranges,
                images: a.images,
                image_capacity: a.image_capacity,
                publication_abi,
                link_key: a.link_key,
                link_extension: a.link_extension,
                scratch_words: a.scratch_words,
                publication_words: a.publication_words,
                math: a.math_bank.then_some([3, 1, 2]),
                math_required: a.open.math_table_required,
                nan_stop: a.open.runtime_nan_stop_required,
                required: {
                    let mut required = a.open.required.to_vec();
                    if pair.context.contains_key(&0x2ab) {
                        required.push(Obligation::UnknownContextEffect);
                    }
                    required
                },
                reader: a.reader.as_slice().into(),
                variants: pair.variants.each_ref().map(|m| GeometryVariant {
                    waves: m.waves,
                    entry: m.entry_layout,
                    compute: m.compute.as_slice().into(),
                }),
            }))
        })?
    }

    pub fn record(&self) -> &GeometryRecord {
        &self.0
    }

    /// Check a separately supplied, already selected slice. Never deduplicate
    /// or pick the first match. Equality says nothing about live ownership.
    pub fn verify(&self, rows: &[GeometryRecord]) -> Result<(), &'static str> {
        match rows {
            [] => Err("FAST missing geometry record"),
            [row] if row == &self.0 => Ok(()),
            [_] => Err("FAST geometry record mismatch"),
            _ => Err("FAST ambiguous geometry records"),
        }
    }
}
