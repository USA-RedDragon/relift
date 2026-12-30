//! RDNA 2 §7.2.1 and rl_orbis_indirect version 1.

use super::Inst;
use std::fmt::{self, Write};

#[derive(Clone, Copy, Default, Eq, PartialEq, Ord, PartialOrd)]
struct Offset {
    kind: u32,
    user: u32,
    mask: u32,
    right: u32,
    left: u32,
}

#[derive(Clone, Copy, Default, Eq, PartialEq, Ord, PartialOrd)]
struct Path {
    pair: u32,
    scalar: u32,
    word: u32,
    immediate: u32,
    words: u32,
    offset: Offset,
}

impl fmt::Display for Path {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let o = self.offset;
        write!(
            f,
            "{{ {}, {}, {}, {}, {}, {}, {}, {}, {}, {} }}",
            self.pair,
            self.scalar,
            self.word,
            self.immediate,
            self.words,
            o.kind,
            o.user,
            o.mask,
            o.right,
            o.left
        )
    }
}

#[derive(Clone, Copy, Eq, PartialEq, Ord, PartialOrd)]
pub(super) struct Record {
    image: Path,
    sampler: Path,
    guard: u32,
    value: u32,
    snapshot_equal: Option<(bool, Comparison)>,
    inline_sampler: Option<[u32; 4]>,
    pub(super) planes: Option<PlaneSnapshot>,
    indexed: Option<Indexed>,
}

#[derive(Clone, Copy, Debug, Eq, Ord, PartialEq, PartialOrd)]
enum Comparison {
    Source,
    Immediate,
    Masked(u32),
}

#[derive(Clone, Copy, Debug, Eq, Ord, PartialEq, PartialOrd)]
enum Indexed {
    Single(u32),
    Layered,
    Pair([u32; 2]),
}

impl Record {
    pub(super) fn indexed(offset: u32) -> Self {
        Self::sampler_record(Indexed::Single(offset))
    }

    pub(super) fn layered() -> Self {
        Self::sampler_record(Indexed::Layered)
    }

    pub(super) fn indexed_pair(self) -> bool {
        matches!(self.indexed, Some(Indexed::Pair(_)))
    }

    fn sampler_record(indexed: Indexed) -> Self {
        Self {
            image: Path::default(),
            sampler: Path::default(),
            guard: 0,
            snapshot_equal: None,
            value: 0,
            inline_sampler: None,
            planes: None,
            indexed: Some(indexed),
        }
    }

    pub(super) fn emit(self, c: &mut String, row: usize) -> fmt::Result {
        if let Some(indexed) = self.indexed {
            let (version, offset, halves) = match indexed {
                Indexed::Single(offset) => (4, offset, String::new()),
                Indexed::Layered => (5, 48, String::new()),
                Indexed::Pair([a, b]) => (6, 8, format!(", .image_halves = {{ {a}, {b} }}")),
            };
            return writeln!(
                c,
                "    {{ .row = {row}, .version = {version}, .sampler_vsharp = {{ .buffer_root_sgpr = 0, .index_sgpr = 4, .image_root_sgpr = 2,  .image_byte_offset = {offset}{halves} }} }},"
            );
        }
        if let Some(p) = self.planes {
            return p.emit(c, row);
        }
        if let Some((equal, comparison)) = self.snapshot_equal {
            let (version, suffix) = match comparison {
                Comparison::Source => (9, String::new()),
                Comparison::Immediate => (10, String::new()),
                Comparison::Masked(mask) => (11, format!(", .guard_mask = {mask}u")),
            };
            return writeln!(
                c,
                "    {{ .row = {row}, .version = {version}, .image = {}, .sampler = {}, .guard = {}, .guard_value = {}, .snapshot_equal = {equal}{suffix} }},",
                self.image, self.sampler, self.guard, self.value
            );
        }
        if let Some([a, b, d, e]) = self.inline_sampler {
            writeln!(
                c,
                "    {{ .row = {row}, .version = 2, .image = {}, .inline_sampler = {{ {a:#010x}, {b:#010x}, {d:#010x}, {e:#010x} }} }},",
                self.image
            )
        } else {
            writeln!(
                c,
                "    {{ .row = {row}, .version = 1, .image = {}, .sampler = {}, .guard = {}, .guard_value = {} }},",
                self.image, self.sampler, self.guard, self.value
            )
        }
    }
}

pub(super) fn quad(
    program: &[Inst],
    users: u32,
    dx10: bool,
    plan: &mut Option<super::snapshot::Plan>,
) -> Result<(Record, Vec<u32>), String> {
    use relift_gpu_amdgpu::lower::{lower_quad_snapshot, lower_quad_texture};
    let end = program
        .iter()
        .position(|i| i.name().starts_with("S_CBRANCH_"))
        .unwrap_or(program.len());
    let prefix = &program[..end];
    let proof = if prefix.iter().any(|i| {
        matches!(
            i.name(),
            "S_LOAD_DWORD" | "S_BUFFER_LOAD_DWORD" | "S_BITCMP1_B32" | "S_AND_B32"
        )
    }) {
        let proof = lower_quad_snapshot(program, users, dx10)?;
        if matches!(
            program[proof.guard].name(),
            "S_CMP_EQ_U32" | "S_BITCMP1_B32"
        ) || prefix
            .iter()
            .skip_while(|i| i.name() != "S_WQM_B64")
            .any(|i| i.name() == "S_AND_B32")
        {
            let mut pair = [0; 2];
            *plan = Some(super::snapshot::prove_join(prefix, users, &mut pair)?);
            let equal = program[end].name() == "S_CBRANCH_SCC1";
            return paths(program, proof, Some((pair, equal)));
        }
        *plan = Some(super::snapshot::prove(prefix, users)?);
        proof
    } else {
        lower_quad_texture(program, users, dx10)?
    };
    paths(program, proof, None)
}

pub(super) fn discard(
    program: &[Inst],
    users: u32,
    dx10: bool,
) -> Result<(Record, Vec<u32>), String> {
    let proof = relift_gpu_amdgpu::lower::lower_guarded_discard(program, users, dx10)?;
    paths(program, proof, None)
}

fn paths(
    program: &[Inst],
    proof: relift_gpu_amdgpu::lower::QuadTexture,
    frozen: Option<([u32; 2], bool)>,
) -> Result<(Record, Vec<u32>), String> {
    let [right, image_scale, image_load] = proof.image;
    let [mask, sampler_scale, sampler_load] = proof.sampler;
    let table = proof.table;
    let cmp = &program[proof.guard];
    let pair = (program[table].raw[0] & 63) * 2;
    let scalar = program[table].raw[1] & 0xfffff;
    let image = Path {
        pair,
        scalar,
        word: proof.image_word,
        immediate: program[image_load].raw[1] & 0xfffff,
        words: 8,
        offset: Offset {
            kind: 2,
            user: program[right].raw[0] & 255,
            right: program[right].raw[0] >> 8 & 31,
            left: program[image_scale].raw[0] >> 8 & 31,
            mask: 0,
        },
    };
    let sampler = Path {
        pair,
        scalar,
        word: proof.sampler_word,
        immediate: program[sampler_load].raw[1] & 0xfffff,
        words: 4,
        offset: Offset {
            kind: 1,
            user: program[mask].raw[0] & 255,
            mask: program[mask].raw[1],
            right: 0,
            left: program[sampler_scale].raw[0] >> 8 & 31,
        },
    };
    let (guard, value, snapshot_equal) = if let Some(([left, right], equal)) = frozen {
        if cmp.name() == "S_BITCMP1_B32" {
            (left, 0, Some((!equal, Comparison::Masked(right))))
        } else if cmp.name() == "S_CMP_LG_U32" || right == 0 {
            let bits = cmp.raw[0];
            let inline = |code| guard_constant(cmp, code);
            let value = inline(bits & 255)
                .or_else(|| inline(bits >> 8 & 255))
                .ok_or("guarded quad comparison")?;
            if cmp.name() == "S_CMP_LG_U32" {
                (left, value, Some((!equal, Comparison::Masked(right))))
            } else {
                (left, value, Some((equal, Comparison::Immediate)))
            }
        } else {
            (left, right, Some((equal, Comparison::Source)))
        }
    } else {
        let guard = 1 + (cmp.raw[0] >> 8 & 255);
        let value = constant(cmp, cmp.raw[0] & 255).ok_or("guarded quad comparison")?;
        (guard, value, None)
    };
    Ok((
        Record {
            image,
            sampler,
            guard,
            value,
            snapshot_equal,
            inline_sampler: None,
            planes: None,
            indexed: None,
        },
        proof.spv,
    ))
}

#[derive(Clone, Copy, Default, Eq, PartialEq, Ord, PartialOrd)]
pub(super) struct PlaneSnapshot {
    loads: [[u32; 7]; 6],
    samples: [[u32; 7]; 4],
}
impl PlaneSnapshot {
    fn emit(self, c: &mut String, row: usize) -> fmt::Result {
        writeln!(c, "    {{ .row={row}, .version=3, .load_count=6, .loads={{")?;
        for [root, off, n, dst, guard, value, equal] in self.loads {
            writeln!(
                c,
                "{{.root_sgpr={root},.byte_offset={off},.words={n},.dst_sgpr={dst},.guard_sgpr_plus1={guard},.guard_value={value}u,.guard_when_equal={equal}}},"
            )?;
        }
        writeln!(c, "}}, .samples={{")?;
        for [image, dim, a, b, d, e, skip] in self.samples {
            writeln!(
                c,
                "{{.image_sgpr={image},.dimension={dim},.inline_sampler={{{a}u,{b}u,{d}u,{e}u}},.allow_skipped={skip}}},"
            )?;
        }
        writeln!(c, "}} }},")
    }
}

pub(super) fn plane_snapshot(p: &[Inst]) -> Result<Record, String> {
    super::pixel::planes::prove(p)?;
    let mut record = PlaneSnapshot::default();
    let mut scalar = [None; 108];
    let mut origin = [None; 108];
    let mut pairs = [None; 256];
    let mut mask = 0u32;
    let mut pending = None;
    let mut guard = None;
    let mut pc = 0usize;
    let mut loads = 0;
    let mut samples = 0;
    let mut flat = 0u32;
    let mut channels = 0;
    let mut primitives = false;
    let mut vcc_pointer = false;
    let mut root_live = true;
    let mut volume = false;
    let mut joined = false;
    for i in p {
        if let Some((end, _, _)) = guard
            && pc >= end
        {
            if pc != end || !volume || pairs.iter().any(Option::is_some) {
                return Err("planes branch boundary".into());
            }
            guard = None;
            joined = true;
        }
        pc += i.words();
        let [w, x, ..] = i.raw;
        let dst = ((w >> 16) & 127) as usize;
        let src = w & 255;
        match i.name() {
            "S_INST_PREFETCH" | "S_WAITCNT" | "S_ENDPGM" => {}
            "S_MOV_B32" if w == 0xbefc0302 => primitives = true,
            "S_WQM_B64" if w == 0xbefe0a7e => {}
            "S_MOV_B64" if matches!(w, 0xbeea047e | 0xbefe046a) => {
                if dst == 106 {
                    vcc_pointer = false;
                }
            }
            "S_LOAD_DWORDX2" | "S_LOAD_DWORDX8" | "S_LOAD_DWORDX16" => {
                let (n, op) = match i.name() {
                    "S_LOAD_DWORDX2" => (2, 0xf4040000),
                    "S_LOAD_DWORDX8" => (8, 0xf40c0000),
                    _ => (16, 0xf4100000),
                };
                let d = (w >> 6) & 127;
                let root = (w & 63) * 2;
                if w & !0x1fff != op
                    || x >> 25 != 125
                    || x & 0x1f00003 != 0
                    || d + n > 108
                    || d % 2 != 0
                    || loads >= 6
                {
                    return Err("planes load fields".into());
                }
                if !((root == 0 && root_live && matches!(n, 2 | 8 | 16))
                    || (root == 106 && vcc_pointer && n != 2))
                {
                    return Err("planes pointer provenance".into());
                }
                if d == 0 {
                    root_live = false;
                }
                if d + n > 106 {
                    vcc_pointer = d == 106 && n == 2 && root == 0;
                }
                let (_, g, v) = guard.unwrap_or_default();
                record.loads[loads] = [root, x & 0xfffff, n, d, g, v, 0];
                for j in 0..n {
                    let k = (d + j) as usize;
                    scalar[k] = None;
                    origin[k] = Some((flat + j, root, g));
                }
                flat += n;
                loads += 1;
            }
            "S_MOV_B64" | "S_MOVK_I32" | "S_BFM_B32" if dst < 106 => {
                let value = match i.name() {
                    "S_MOVK_I32" => w as i16 as i32 as u32,
                    "S_BFM_B32" => {
                        let len = constant(i, src).ok_or("planes sampler width")?;
                        let pos = constant(i, w >> 8 & 255).ok_or("planes sampler shift")?;
                        ((1u32 << (len & 31)) - 1) << (pos & 31)
                    }
                    _ if src == 255 && i.words() == 2 && dst.is_multiple_of(2) => {
                        scalar[dst + 1] = Some(0);
                        origin[dst + 1] = None;
                        x
                    }
                    _ => return Err("planes sampler scalar".into()),
                };
                if dst < 2 {
                    root_live = false;
                }
                scalar[dst] = Some(value);
                origin[dst] = None;
            }
            "S_CMP_LG_U32" => {
                let reg = (w >> 8) & 255;
                if !matches!(origin.get(reg as usize), Some(Some((_, 106, 0)))) {
                    return Err("planes uniform guard source".into());
                }
                pending = Some((reg + 1, constant(i, src).ok_or("planes guard immediate")?));
            }
            "S_CBRANCH_SCC0" if guard.is_none() && !joined && w & 0x8000 == 0 => {
                if pairs.iter().any(Option::is_some) {
                    return Err("planes P1 crosses SCC0".into());
                }
                let (g, v) = pending.take().ok_or("planes SCC definition")?;
                guard = Some((pc + (w & 65535) as usize, g, v));
            }
            "V_INTERP_P1_F32" | "V_INTERP_P2_F32" if primitives => {
                let first = i.name() == "V_INTERP_P1_F32";
                let attr = w >> 8 & 255;
                let d = (w >> 18 & 255) as usize;
                if attr >= 8 || (w & 255) != u32::from(!first) {
                    return Err("planes center channel".into());
                }
                if first {
                    if pairs[d].replace(attr).is_some() {
                        return Err("planes second P1".into());
                    }
                } else if pairs[d].take() == Some(attr) {
                    mask |= 1 << attr;
                    channels += 1;
                } else {
                    return Err("planes unmatched P2".into());
                }
            }
            "IMAGE_SAMPLE" | "IMAGE_SAMPLE_LZ" if samples < 4 => {
                let dim = i.field("DIM").ok_or("planes missing DIM")?;
                let vol = i.name() == "IMAGE_SAMPLE_LZ";
                if i.words() != 2
                    || x >> 26 != 0
                    || (!vol && (w & !1 != 0xf0800108 || guard.is_some()))
                    || (vol
                        && (volume
                            || dim != 2
                            || i.field("DMASK") != Some(7)
                            || [
                                "NSA", "DLC", "GLC", "DA", "R128", "TFE", "LWE", "SLC", "A16",
                                "D16",
                            ]
                            .iter()
                            .any(|f| i.field(f) != Some(0))))
                {
                    return Err("planes image form".into());
                }
                volume |= vol;
                let t = (x >> 16 & 31) as usize * 4;
                let s = (x >> 21 & 31) as usize * 4;
                let Some(Some((base, 0, g))) = origin.get(t).copied() else {
                    return Err("planes direct T#".into());
                };
                if g != 0 && (!vol || guard.is_none())
                    || (0..8).any(|j| {
                        origin.get(t + j).copied().flatten() != Some((base + j as u32, 0, g))
                    })
                {
                    return Err("planes descriptor span".into());
                }
                let Some([Some(a), Some(b), Some(c), Some(d)]) = scalar.get(s..s + 4) else {
                    return Err("planes constant S#".into());
                };
                record.samples[samples] = [
                    base,
                    dim,
                    *a,
                    *b,
                    *c,
                    *d,
                    u32::from(g != 0 && guard.is_some()),
                ];
                samples += 1;
            }
            "V_MUL_F32" | "V_MAC_F32" | "V_MAD_F32" | "V_MAX_F32" | "V_CVT_PKRTZ_F16_F32" => {}
            "EXP" if w == 0xf8001c0f => {}
            _ => return Err(format!("planes operation {}", i.name())),
        }
    }
    if loads != 6
        || samples != 4
        || !volume
        || !joined
        || channels != 8
        || mask != 255
        || pairs.iter().any(Option::is_some)
    {
        return Err("planes incomplete snapshot or channel coverage".into());
    }
    Ok(Record {
        image: Path::default(),
        sampler: Path::default(),
        guard: 0,
        snapshot_equal: None,
        value: 0,
        inline_sampler: None,
        planes: Some(record),
        indexed: None,
    })
}

pub(super) fn guard_constant(i: &Inst, code: u32) -> Option<u32> {
    relift_gpu_amdgpu::lower::QuadTexture::inline_guard(code).or_else(|| constant(i, code))
}

pub(super) fn constant(i: &Inst, code: u32) -> Option<u32> {
    match code {
        128..=192 => Some(code - 128),
        193..=208 => Some(192u32.wrapping_sub(code)),
        255 if i.words() == 2 => Some(i.raw[1]),
        _ => None,
    }
}

fn load(i: &Inst, users: u32, words: u32, op: u32) -> Result<(u32, u32, u32, u32), String> {
    let [w, extra, ..] = i.raw;
    let dst = w >> 6 & 127;
    if w & !0x1fff != op || dst < users || dst % 4 != 0 || dst + words > 106 {
        return Err("indirect load modifiers or destination".into());
    }
    if extra & 0x01f00003 != 0 {
        return Err("indirect load offset".into());
    }
    Ok((dst, (w & 63) * 2, extra & 0xfffff, extra >> 25))
}

fn curve_suffix(program: &[Inst], saved: usize, vcc: Inst) -> Result<Vec<Inst>, String> {
    let reject = || "pixel inline sampler unproved EXECZ curve".to_string();
    let (ops, tail) = program
        .split_at_checked(program.len().checked_sub(3).ok_or_else(reject)?)
        .ok_or_else(reject)?;
    if tail[0].raw[0] != 0xbefe0400 | saved as u32
        || tail[1].name() != "EXP"
        || tail[2].name() != "S_ENDPGM"
        || ops.iter().any(|i| {
            i.name() == "S_MOV_B32"
                && (saved..saved + 2).contains(&((i.raw[0] >> 16 & 127) as usize))
        })
        || ops.iter().filter(|i| i.name() == "V_CMPX_NLE_F32").count() != 3
    {
        return Err(reject());
    }
    let mut suffix = vec![vcc];
    suffix.extend_from_slice(ops);
    suffix.extend_from_slice(&tail[1..]);
    if !relift_gpu_amdgpu::lower::pixel_curve_lane_local(&suffix) {
        return Err(reject());
    }
    Ok(suffix)
}

/// A direct image load and constant sampler may be snapshotted outside
/// the shader only when every removed scalar or EXEC effect is private.
pub(super) fn inline_sampler(program: &[Inst], users: u32) -> Result<(Record, Vec<Inst>), String> {
    let mut constants = [None; 106];
    let mut image = None;
    let mut sampler = None;
    let mut saved = None;
    let mut whole = false;
    let mut entered = false;
    let mut smem_ready = false;
    let mut primitive = false;
    let mut body = Vec::new();
    let reject = |why: &str| format!("pixel inline sampler {why}");
    let curve = program.iter().any(|i| i.name() == "V_CMPX_NLE_F32");
    let mut vcc = None;
    let mut literal = None;
    for (index, i) in program.iter().enumerate() {
        if curve
            && i.raw[0] == 0xbeea047e
            && sampler.is_some()
            && whole
            && vcc.is_none()
            && saved != Some(106)
        {
            vcc = Some(*i);
            continue;
        }
        if i.name() == "V_CMPX_NLE_F32" && whole {
            body.extend(curve_suffix(
                &program[index..],
                saved.ok_or_else(|| reject("missing EXEC"))?,
                vcc.ok_or_else(|| reject("missing VCC"))?,
            )?);
            whole = false;
            break;
        }
        let [w, source, ..] = i.raw;
        let dst = (w >> 16 & 127) as usize;
        let src = w & 255;
        match i.name() {
            "S_INST_PREFETCH" | "S_NOP" => {}
            "S_LOAD_DWORDX8" if image.is_none() && sampler.is_none() => {
                let (first, pair, offset, soff) = load(i, 0, 8, 0xf40c0000)?;
                if pair + 1 >= users || soff != 125 || (first <= users && !primitive) || first > 98
                {
                    return Err(reject("image address source"));
                }
                let first = first as usize;
                if saved.is_some_and(|s| {
                    (first..first + 8).contains(&s) || (first..first + 8).contains(&(s + 1))
                }) {
                    return Err(reject("image overwrites saved EXEC"));
                }
                constants[first..first + 8].fill(None);
                image = Some((
                    first,
                    Path {
                        pair,
                        scalar: offset,
                        words: 8,
                        ..Path::default()
                    },
                ));
            }
            "S_WAITCNT" if w == 0xbf8cc07f && image.is_some() && sampler.is_none() => {
                smem_ready = true
            }
            "S_MOV_B64" if w & 0xff80ffff == 0xbe80047e && saved.is_none() && !entered => {
                if dst <= users as usize
                    || (dst >= 105 && dst != 106)
                    || !dst.is_multiple_of(2)
                    || image.is_some_and(|(base, _)| dst < base + 8 && base < dst + 2)
                {
                    return Err(reject("invalid EXEC save pair"));
                }
                if dst < constants.len() {
                    constants[dst..dst + 2].fill(None);
                }
                saved = Some(dst);
            }
            "S_WQM_B64" if w == 0xbefe0a7e && !entered && saved.is_some() => {
                entered = true;
                whole = true;
            }
            "S_MOV_B64"
                if dst == 126
                    && whole
                    && !curve
                    && sampler.is_some()
                    && saved == Some(src as usize) =>
            {
                whole = false
            }
            "S_MOV_B32" if w == (0xbefc0300 | users) => {
                if image.is_some_and(|(s, _)| (s..s + 8).contains(&(users as usize))) {
                    return Err(reject("M0 reads overwritten primitive mask"));
                }
                primitive = true;
                body.push(*i);
            }
            "S_MOV_B32"
                if curve
                    && sampler.is_some()
                    && src == 255
                    && dst < 106
                    && (!whole || saved.is_some_and(|s| dst != s && dst != s + 1)) =>
            {
                body.push(*i)
            }
            "S_MOV_B32" | "S_MOV_B64" | "S_MOVK_I32" | "S_BFM_B32" if sampler.is_none() => {
                let wide = i.name() == "S_MOV_B64";
                let n = if wide { 2 } else { 1 };
                if dst <= users as usize
                    || dst + n > constants.len()
                    || (wide && !dst.is_multiple_of(2))
                    || saved.is_some_and(|s| dst < s + 2 && s < dst + n)
                    || image.is_some_and(|(s, _)| dst < s + 8 && s < dst + n)
                {
                    return Err(reject("scalar destination alias"));
                }
                let get = |value| {
                    constant(i, value).or_else(|| constants.get(value as usize).copied().flatten())
                };
                let lo = match i.name() {
                    "S_MOVK_I32" => Some(w as i16 as i32 as u32),
                    "S_BFM_B32" => get(src)
                        .zip(get(w >> 8 & 255))
                        .map(|(bits, offset)| ((1u32 << (bits & 31)) - 1) << (offset & 31)),
                    _ => get(src),
                }
                .ok_or_else(|| reject("scalar input is not constant"))?;
                let hi = if !wide {
                    None
                } else if src < 106 && src % 2 == 0 {
                    constants.get(src as usize + 1).copied().flatten()
                } else if matches!(src, 128..=208) {
                    Some(if lo >> 31 == 0 { 0 } else { u32::MAX })
                } else if src == 255 && source == lo {
                    Some(0)
                } else {
                    None
                };
                if wide && hi.is_none() {
                    return Err(reject("64-bit scalar input is not constant"));
                }
                if curve
                    && i.name() == "S_MOV_B32"
                    && src == 255
                    && literal.replace((dst, *i)).is_some()
                {
                    return Err(reject("multiple pre-sample literals"));
                }

                constants[dst] = Some(lo);
                if wide {
                    constants[dst + 1] = hi;
                }
            }
            "IMAGE_SAMPLE"
                if i.words() == 2
                    && w & !1 == 0xf0800f08
                    && whole
                    && smem_ready
                    && sampler.is_none() =>
            {
                let (tex, _) = image.ok_or_else(|| reject("image not loaded"))?;
                let samp = ((source >> 21) & 31) as usize * 4;
                if source >> 26 != 0
                    || ((source >> 16) & 31) as usize * 4 != tex
                    || samp + 4 > constants.len()
                {
                    return Err(reject("descriptor bindings"));
                }
                let [Some(a), Some(b), Some(c), Some(d)] = constants[samp..samp + 4] else {
                    return Err(reject("incomplete constant sampler"));
                };
                if let Some((s, op)) = literal {
                    if constants[s] != Some(op.raw[1]) {
                        return Err(reject("overwritten pre-sample literal"));
                    }
                    body.push(op);
                }
                sampler = Some([a, b, c, d]);
                let mut normalized = *i;
                normalized.raw[1] = source & 0xffff | 0x00400000;
                body.push(normalized);
            }
            "V_INTERP_P1_F32"
            | "V_INTERP_P2_F32"
            | "V_MUL_F32"
            | "V_CVT_PKRTZ_F16_F32"
            | "S_WAITCNT" => body.push(*i),
            "EXP" | "S_ENDPGM" if !whole => body.push(*i),
            _ => return Err(reject(i.name())),
        }
    }
    let (_, image) = image.ok_or_else(|| reject("missing image"))?;
    let sampler = sampler.ok_or_else(|| reject("missing sample"))?;
    if whole {
        return Err(reject("missing EXEC restore"));
    }
    Ok((
        Record {
            image,
            sampler: Path::default(),
            guard: 0,
            snapshot_equal: None,
            value: 0,
            inline_sampler: Some(sampler),
            planes: None,
            indexed: None,
        },
        body,
    ))
}

pub(super) fn resolve(program: &[Inst], users: u32) -> Result<(Record, Vec<Inst>), String> {
    if let [first, tail @ ..] = program
        && first.name() == "EXP"
        && first.raw[0] == 0xf8001890
    {
        if tail.iter().any(|i| i.name() == "EXP") {
            return Err("pixel export after NULL DONE".into());
        }
        if let Some(write) = tail.iter().find(|i| {
            let name = i.name();
            name.contains("STORE") || name.contains("ATOMIC")
        }) {
            return Err(format!("pixel NULL DONE requires {} linkage", write.name()));
        }
        return Err("pixel NULL DONE requires colorless draw".into());
    }
    resolve_inner(program, users, None)
}

pub(super) fn indexed_sampler(
    p: &[Inst],
    declared: u32,
    pair: bool,
) -> Result<(Record, Vec<Inst>), String> {
    let [
        prefetch,
        m0,
        shift,
        buffer,
        wait,
        sampler,
        image,
        save,
        wqm,
        ops @ ..,
        restore,
        export,
        end,
    ] = p
    else {
        return Err("indexed sampler shape".into());
    };
    let (image_words, image_op) = if pair {
        (16, 0xf4100000)
    } else {
        (8, 0xf40c0000)
    };
    let (image_sgpr, root, offset, dynamic) = load(image, 8, image_words, image_op)?;
    let (sampler_sgpr, sbase, soffset, sindex) = load(sampler, 8, 4, 0xf4280000)?;
    if prefetch.name() != "S_INST_PREFETCH"
        || m0.raw[0] != 0xbefc0305
        || shift.raw[0] != 0x8f6a8404
        || load(buffer, 0, 4, 0xf4080000)? != (4, 0, 0, 125)
        || wait.raw[0] != 0xbf8cc07f
        || (sbase, soffset, sindex) != (4, 0, 106)
        || (root, offset, dynamic) != (2, 8, 125)
        || (image_sgpr < sampler_sgpr + 4 && sampler_sgpr < image_sgpr + image_words)
        || (!pair && (sampler_sgpr, image_sgpr) != (8, 12))
    {
        return Err("indexed sampler descriptor dependencies".into());
    }
    if save.raw[0] != 0xbeea047e
        || wqm.raw[0] != 0xbefe0a7e
        || restore.raw[0] != 0xbefe046a
        || export.name() != "EXP"
        || end.name() != "S_ENDPGM"
    {
        return Err("indexed sampler whole quad".into());
    }
    let mut body = vec![*m0];
    let mut ready = false;
    let mut halves = Vec::new();
    for i in ops {
        let [w, x, ..] = i.raw;
        match i.name() {
            "S_WAITCNT" if w == 0xbf8cc07f => ready = true,
            "IMAGE_SAMPLE" if pair => {
                let resource = (x >> 16 & 31) * 4;
                let half = match resource.checked_sub(image_sgpr) {
                    Some(0) => 0,
                    Some(8) => 1,
                    _ => return Err("indexed pair sample does not read an X16 image half".into()),
                };
                if !ready
                    || i.words() != 2
                    || w & !0xf01 != 0xf0800008
                    || w & 0xf00 == 0
                    || x >> 21 != sampler_sgpr / 4
                    || halves.contains(&half)
                {
                    return Err("indexed pair sample controls, sampler or reused image half".into());
                }
                halves.push(half);
                body.push(*i);
            }
            "IMAGE_SAMPLE"
                if ready
                    && i.words() == 2
                    && matches!(w & !1, 0xf0800f08 | 0xf0800808)
                    && x >> 16 == 0x43 =>
            {
                let mut sample = *i;
                sample.raw[1] = x & 65535 | 0x00400000;
                body.push(sample);
            }
            "V_INTERP_P1_F32"
            | "V_INTERP_P2_F32"
            | "V_MUL_F32"
            | "V_MAC_F32"
            | "V_MAD_F32"
            | "V_SUB_F32"
            | "V_CVT_PKRTZ_F16_F32"
            | "S_WAITCNT" => body.push(*i),
            other => return Err(format!("indexed sampler {other}")),
        }
    }
    body.extend([*export, *end]);
    let record = if pair {
        let halves = halves
            .try_into()
            .map_err(|_| "indexed pair requires both X16 image halves")?;
        Record::sampler_record(Indexed::Pair(halves))
    } else {
        Record::indexed(8)
    };
    super::pixel::prove_sampler_inputs(&body, 5, declared, if pair { 2 } else { 1 })?;
    Ok((record, body))
}

pub(super) fn joined(program: &[Inst], users: u32) -> Result<(Record, Vec<Inst>), String> {
    let [fallback, cmp, branch, rest @ ..] = program else {
        return Err("pixel guard prefix".into());
    };
    if !matches!(fallback.name(), "V_MOV_B32" | "S_NOP") || branch.name() != "S_CBRANCH_SCC0" {
        return Err("pixel guard prefix".into());
    }
    let span = branch.field("SIMM16").ok_or("pixel join target")? as usize;
    let mut total = 0;
    let join = rest
        .iter()
        .position(|i| {
            let at = total;
            total += i.words();
            at == span
        })
        .ok_or("pixel join target")?;
    if rest[join..].iter().any(|i| i.name().starts_with("IMAGE_")) {
        return Err("pixel image access outside guard".into());
    }
    if rest[join].name() != "V_CVT_PKRTZ_F16_F32"
        || rest[join..]
            .iter()
            .any(|i| !matches!(i.name(), "V_CVT_PKRTZ_F16_F32" | "EXP" | "S_ENDPGM"))
    {
        return Err("pixel join tail".into());
    }
    let (record, mut body) = resolve_inner(&program[1..], users, Some(rest.len() - join))?;
    let mut skip = *branch;
    let width = body[..body.len() - (rest.len() - join)]
        .iter()
        .map(Inst::words)
        .sum::<usize>();
    skip.raw[0] = skip.raw[0] & !0xffff | width as u32;
    body.splice(..0, [*fallback, *cmp, skip]);
    Ok((record, body))
}

fn resolve_inner(
    program: &[Inst],
    users: u32,
    tail: Option<usize>,
) -> Result<(Record, Vec<Inst>), String> {
    let [cmp, branch, table, rest @ ..] = program else {
        return Err("indirect guard prefix".into());
    };
    let user = cmp.raw[0] >> 8 & 255;
    if cmp.name() != "S_CMP_LG_U32" || user >= users {
        return Err("indirect guard source".into());
    }
    let value = constant(cmp, cmp.raw[0] & 255).ok_or("indirect guard constant")?;
    let span = program[2..].iter().map(Inst::words).sum::<usize>() - 1;
    if branch.name() != "S_CBRANCH_SCC0"
        || span > 32767
        || (tail.is_none() && branch.field("SIMM16") != Some(span as u32))
        || program.last().is_none_or(|i| i.name() != "S_ENDPGM")
    {
        return Err("indirect guard bypass target".into());
    }
    let (base, pair, scalar, soff) = load(table, users, 8, 0xf40c0000)?;
    if pair + 1 >= users || soff != 125 {
        return Err("indirect table dependency".into());
    }
    let mut offsets = [None; 108];
    let mut table_ready = false;
    let mut occupied = [false; 108];
    occupied[..users as usize + usize::from(tail.is_some())].fill(true);
    occupied[base as usize..base as usize + 8].fill(true);
    let mut image = None;
    let mut sampler = None;
    let mut wait_ready = false;
    for (k, i) in rest.iter().enumerate() {
        let w = i.raw[0];
        let dst = w >> 16 & 127;
        let a = w & 255;
        let b = w >> 8 & 255;
        match i.name() {
            "S_NOP" => {}
            "S_OR_B32" => return Err("indirect sampler OR unsupported".into()),
            "S_AND_B32" | "S_LSHR_B32" if dst < 108 && !occupied[dst as usize] && a < users => {
                let operand = constant(i, b).ok_or("indirect offset constant")?;
                let mut o = Offset {
                    user: a,
                    ..Offset::default()
                };
                if i.name() == "S_AND_B32" {
                    o.kind = 1;
                    o.mask = operand;
                } else if operand < 32 {
                    o.kind = 2;
                    o.right = operand;
                } else {
                    return Err("indirect offset shift".into());
                }
                offsets[dst as usize] = Some(o);
            }
            "S_LSHL_B32" if dst < 108 && !occupied[dst as usize] && a < 108 => {
                let mut offset = offsets[a as usize].ok_or("indirect offset source")?;
                if offset.left != 0 {
                    return Err("indirect offset shift".into());
                }
                offset.left = constant(i, b)
                    .filter(|x| *x < 32)
                    .ok_or("indirect offset shift")?;
                offsets[dst as usize] = Some(offset);
            }
            "S_BUFFER_LOAD_DWORDX4" | "S_BUFFER_LOAD_DWORDX8" => {
                let (words, op, slot) = if i.name() == "S_BUFFER_LOAD_DWORDX8" {
                    (8, 0xf42c0000, &mut image)
                } else {
                    (4, 0xf4280000, &mut sampler)
                };
                let (dest, source, immediate, code) = load(i, users, words, op)?;
                if !table_ready
                    || slot.is_some()
                    || ![base, base + 4].contains(&source)
                    || (dest < base + 8 && base < dest + words)
                {
                    return Err("indirect table dependency".into());
                }
                let offset = match code {
                    125 => Offset::default(),
                    0..=107 => offsets[code as usize].ok_or("indirect offset source")?,
                    _ => return Err("indirect offset source".into()),
                };
                let span = dest as usize..(dest + words) as usize;
                offsets[span.clone()].fill(None);
                occupied[span].fill(true);
                *slot = Some((
                    dest,
                    Path {
                        pair,
                        scalar,
                        word: source - base,
                        immediate,
                        words,
                        offset,
                    },
                ));
                wait_ready = false;
            }
            "S_WAITCNT" if w == 0xbf8cc07f => {
                table_ready = true;
                wait_ready = true;
            }
            "S_MOV_B64" | "S_MOV_B32" if (i.name() == "S_MOV_B32") == tail.is_some() => {
                let (tex, image) = image.ok_or("indirect image missing")?;
                let (samp, sampler) = sampler.ok_or("indirect sampler missing")?;
                if !wait_ready || (tex < samp + 4 && samp < tex + 8) {
                    return Err("indirect descriptor dependency".into());
                }
                let mut body = rest[k..].to_vec();
                let saved = body[0].raw[0] >> 16 & 127;
                if let Some(tail) = tail {
                    if base <= users || tex <= users || samp <= users || body.len() <= tail {
                        return Err("pixel primitive mask overwritten".into());
                    }
                    let end = body.len() - tail;
                    let guarded = &mut body[..end];
                    for query in guarded
                        .iter_mut()
                        .filter(|i| i.name() == "IMAGE_GET_RESINFO")
                    {
                        if query.raw[1] >> 16 != tex / 4 {
                            return Err("pixel size resource".into());
                        }
                        query.raw[1] &= 0xffff;
                    }
                    let size = guarded.iter().any(|i| i.name() == "IMAGE_GET_RESINFO");
                    if !size
                        && !guarded.iter().all(|i| {
                            matches!(
                                i.name(),
                                "S_MOV_B32"
                                    | "V_INTERP_P1_F32"
                                    | "V_INTERP_P2_F32"
                                    | "S_NOP"
                                    | "IMAGE_SAMPLE"
                                    | "S_WAITCNT"
                            )
                        })
                    {
                        return Err("pixel guard region".into());
                    }
                    if guarded
                        .iter()
                        .filter(|i| i.name() == "IMAGE_SAMPLE")
                        .count()
                        != 1
                    {
                        return Err("pixel guarded sample count".into());
                    }
                } else if (saved < tex + 8 && tex < saved + 2)
                    || (saved < samp + 4 && samp < saved + 2)
                {
                    return Err("indirect EXEC alias".into());
                }
                let sample = body
                    .iter_mut()
                    .find(|j| j.name() == "IMAGE_SAMPLE")
                    .ok_or("indirect sample missing")?;
                if sample.raw[1] >> 16 != ((tex / 4) | ((samp / 4) << 5)) {
                    return Err("indirect descriptor binding".into());
                }
                sample.raw[1] = sample.raw[1] & 0xffff | 0x00400000;
                return Ok((
                    Record {
                        image,
                        sampler,
                        guard: user + 1,
                        snapshot_equal: None,
                        value,
                        inline_sampler: None,
                        planes: None,
                        indexed: None,
                    },
                    body,
                ));
            }
            name => return Err(format!("unsupported indirect descriptor operation {name}")),
        }
    }
    Err("indirect point body missing".into())
}
