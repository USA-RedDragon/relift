//! RDNA 2 §§3.9, 7.2.1 and 13.3: uniform descriptor guard inside WQM.
use super::{Masks, Sdwa, Value};
use crate::{
    Inst, Isa,
    lower::{
        Options, Stage, guarded_pixel_user_sgprs, pixel_primitive_mask_move, tx, validate_target,
    },
};

#[derive(Clone, Copy, PartialEq, Eq)]
enum Scalar {
    Unknown,
    User,
    Saved,
    Pending,
    Opaque,
    Frozen,
    EntryWord,
    Table(u32),
    Image,
    Sampler,
    Shift(usize),
    Mask(usize),
    Offset {
        image: bool,
        source: usize,
        scale: usize,
    },
    Literal,
    Extract,
    Masked,
    Select(u32),
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Lane {
    Missing,
    I,
    J,
    Partial(u32),
    Center(u32),
    Zero,
    Size,
    Sample,
    Integer,
    Whole,
    Alpha,
    Packed,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Exec {
    Entry,
    Whole,
    Restored,
}

#[derive(Clone)]
struct State {
    s: [Scalar; 108],
    v: [Lane; 256],
    exec: Exec,
    outstanding: u8,
}

impl State {
    fn join(&mut self, other: &Self) -> Result<(), String> {
        if self.exec != other.exec || self.outstanding != 0 || other.outstanding != 0 {
            return Err("guarded quad incomplete join".into());
        }
        for (x, y) in self.s.iter_mut().zip(other.s) {
            if *x != y {
                *x = Scalar::Unknown
            }
        }
        for (x, y) in self.v.iter_mut().zip(other.v) {
            if *x != y {
                *x = Lane::Missing
            }
        }
        Ok(())
    }

    /// Scalar memory ignores EXEC. Keep nonvolatile results unavailable to the
    /// joined emitter: only a dead load (or a dead address chain) may disappear.
    fn entry_load(&mut self, i: &Inst) -> Result<(), String> {
        let [w, z, ..] = i.raw;
        let (dst, count) = tx::Tx::pixel_snapshot_span(i).map_err(|e| e.to_string())?;
        let base = (w & 63) as usize * 2;
        let end = (dst + count) as usize;
        if w & !0x1fff != 0xf400_0000 | count.trailing_zeros() << 18
            || z & 0xfff0_0003 != 0xfa00_0000
            || end > 106
        {
            return Err("guarded quad scalar entry load controls".into());
        }
        if !matches!(
            self.s.get(base..base + 2),
            Some([Scalar::User, Scalar::User] | [Scalar::Opaque, Scalar::Opaque])
        ) {
            return Err("guarded quad scalar entry pointer".into());
        }
        let target = &mut self.s[dst as usize..end];
        if target.contains(&Scalar::Saved) || target.contains(&Scalar::Pending) {
            return Err("guarded quad scalar entry overwrite".into());
        }
        target.fill(Scalar::Pending);
        Ok(())
    }

    fn integer(&self, k: usize) -> bool {
        matches!(
            self.s.get(k),
            Some(Scalar::User | Scalar::Extract | Scalar::Frozen)
        )
    }

    fn vector(&self, k: usize) -> Result<(), String> {
        match self.v[k] {
            Lane::Whole | Lane::Center(_) => Ok(()),
            Lane::Size | Lane::Sample => Err("guarded quad outstanding image result".into()),
            _ => Err("guarded quad undefined helper or bypass value".into()),
        }
    }

    fn arithmetic(&mut self, i: &Inst) -> Result<(), String> {
        let w = i.raw[0];
        let z = i.raw[1];
        let wide = matches!(i.encoding().name, "ENC_VOP3" | "VOP3_INST_LITERAL");
        let d = if wide { w & 255 } else { w >> 17 & 255 } as usize;
        let a = if wide { z & 511 } else { w & 511 } as usize;
        let b = if wide {
            z >> 9 & 511
        } else {
            256 + (w >> 9 & 255)
        } as usize;
        let c = (z >> 18 & 511) as usize;
        if wide && (w & 0xff00 != 0 || z >> 27 != 0) {
            return Err("guarded quad arithmetic controls".into());
        }
        if matches!(self.v[d], Lane::Size | Lane::Sample) {
            return Err("guarded quad outstanding image result".into());
        }
        let read = |x: usize| self.vector(x.checked_sub(256).ok_or("guarded quad vector operand")?);
        let inline = matches!(a, 128..=208 | 240..=248);
        match (i.name(), i.encoding().name) {
            (
                "V_CVT_F32_UBYTE0" | "V_CVT_F32_UBYTE1" | "V_CVT_F32_UBYTE2" | "V_CVT_F32_UBYTE3",
                "ENC_VOP1",
            ) => {
                if !matches!(
                    self.s.get(a),
                    Some(Scalar::User | Scalar::Frozen | Scalar::EntryWord)
                ) {
                    return Err("guarded quad overwritten user".into());
                }
            }
            ("V_MUL_F32", "ENC_VOP2") if self.s.get(a) == Some(&Scalar::Frozen) => {
                read(b)?;
            }
            ("V_CNDMASK_B32", "ENC_VOP2" | "ENC_VOP3") => {
                let pair = if wide { c } else { 106 };
                if !matches!(pair, 0 | 2 | 4 | 106)
                    || self.s[pair] != Scalar::Select(pair as u32)
                    || self.s[pair + 1] != self.s[pair]
                {
                    return Err("guarded quad stale mask".into());
                }
                read(a)?;
                read(b)?;
            }
            ("V_MADAK_F32", "VOP2_INST_LITERAL" | "ENC_VOP2")
                if i.words() == 2 && (inline || self.s.get(a) == Some(&Scalar::Literal)) =>
            {
                read(b)?
            }
            ("V_MADAK_F32", _) => return Err("guarded quad scalar multiply source".into()),
            _ => {
                let mut values = self.v.map(|v| {
                    if matches!(v, Lane::Center(_) | Lane::Whole | Lane::Alpha) {
                        Value::Ready
                    } else {
                        Value::Undefined
                    }
                });
                Masks::default().arithmetic(i, &mut values, 0)?;
            }
        }
        self.v[d] = Lane::Whole;
        Ok(())
    }
}

pub struct QuadTexture {
    pub spv: Vec<u32>,
    pub guard: usize,
    pub table: usize,
    pub image: [usize; 3],
    pub sampler: [usize; 3],
    pub image_word: u32,
    pub sampler_word: u32,
}

impl QuadTexture {
    /// Raw SOPC operand bits shared with scalar shader emission (RDNA 2 §6.2).
    pub fn inline_guard(code: u32) -> Option<u32> {
        match code {
            128..=192 => Some(code - 128),
            193..=208 => Some(192u32.wrapping_sub(code)),
            240..=248 => Some(crate::lower::salu::F32_INLINE[(code - 240) as usize]),
            _ => None,
        }
    }
}

/// RDNA 2 ISA pp. 29, 217: VM_CNT retires image operations in issue order.
pub fn lower_quad_texture(p: &[Inst], users: u32, dx10: bool) -> Result<QuadTexture, String> {
    lower(p, users, dx10, false)
}

/// As `lower_quad_texture`, with all scalar loads before the first SCC branch
/// supplied in issue order at set 1 binding 7 by the pixel snapshot proof.
pub fn lower_quad_snapshot(p: &[Inst], users: u32, dx10: bool) -> Result<QuadTexture, String> {
    lower(p, users, dx10, true)
}

fn lower(p: &[Inst], users: u32, dx10: bool, frozen: bool) -> Result<QuadTexture, String> {
    if !guarded_pixel_user_sgprs(users) {
        return Err(format!(
            "guarded quad launch SPI_SHADER_PGM_RSRC2_PS.USER_SGPR={users:#x}"
        ));
    }
    validate_target(Isa::Ps5, p, Stage::Pixel).map_err(|e| e.to_string())?;
    let targets = p.iter().filter(|i| i.name() == "EXP").count() as u32;
    if !(1..=8).contains(&targets) || !p.iter().any(|i| i.encoding().name.ends_with("DPP16")) {
        return Err("guarded quad exports or DPP".into());
    }
    let mut state = State {
        s: [Scalar::Unknown; 108],
        v: [Lane::Missing; 256],
        exec: Exec::Entry,
        outstanding: 0,
    };
    state.s[..users as usize].fill(Scalar::User);
    state.v[..2].copy_from_slice(&[Lane::I, Lane::J]);
    let mut bypass: Option<(usize, usize, State)> = None;
    let mut guard = None;
    let mut masked = false;
    let immediate = |s: usize| s == 255 || QuadTexture::inline_guard(s as u32).is_some();
    let mut joined = false;
    let mut primitive = false;
    let mut table = None;
    let mut image = None;
    let mut sampler = None;
    let mut pending = false;
    let mut query = false;
    let mut sampled = false;
    let mut compared = false;
    let mut alpha = false;
    let mut packed_alpha = false;
    let mut exports = 0;
    let mut pc = 0;
    let mut body: Vec<Inst> = Vec::new();
    let mut saved = None;
    let mut image_word = 0;
    let mut sampler_word = 0;
    let mut clamp = false;
    for (k, i) in p.iter().enumerate() {
        let [w, z, ..] = i.raw;
        let a = (w & 255) as usize;
        let b = (w >> 8 & 255) as usize;
        let d = (w >> 16 & 127) as usize;
        let v = (w >> 17 & 255) as usize;
        let x = (z & 255) as usize;
        let y = (z >> 8 & 255) as usize;
        let r = (z >> 16 & 31) as usize * 4;
        if let Some((target, branch, ref entry)) = bypass
            && pc >= target
        {
            if pc != target || !sampled || pending || !alpha {
                return Err("guarded quad incomplete join".into());
            }
            let span = body[branch + 1..].iter().map(Inst::words).sum::<usize>();
            body[branch].raw[0] = body[branch].raw[0] & !65535 | span as u32;
            state.join(entry)?;
            joined = true;
            bypass = None;
        }
        pc += i.words();
        let inside = bypass.is_some();
        match i.name() {
            "S_INST_PREFETCH" if state.exec == Exec::Entry => (),
            _ if frozen && !inside && !joined && i.encoding().name == "ENC_SMEM" => {
                let (dst, n) = tx::Tx::pixel_snapshot_span(i).map_err(|e| e.to_string())?;
                let regs = &mut state.s[dst as usize..(dst + n) as usize];
                if regs.contains(&Scalar::Saved) || regs.contains(&Scalar::Pending) {
                    return Err("guarded quad snapshot overwrite".into());
                }
                regs.fill(Scalar::Pending);
            }
            "S_LOAD_DWORDX2" | "S_LOAD_DWORDX4" | "S_LOAD_DWORDX8" if state.exec == Exec::Entry => {
                state.entry_load(i)?;
                continue;
            }
            "S_WAITCNT" if w & 0x3f00 == 0 && state.s.contains(&Scalar::Pending) => {
                for s in &mut state.s {
                    if *s == Scalar::Pending {
                        *s = if frozen {
                            Scalar::Frozen
                        } else {
                            Scalar::Opaque
                        };
                    }
                }
                continue;
            }
            "S_AND_B32" if frozen && state.exec == Exec::Entry => {
                if !matches!(state.s.get(a), Some(Scalar::User | Scalar::Frozen))
                    || !(matches!(b, 128..=208) || b == 255 && i.words() == 2)
                {
                    return Err("guarded quad entry mask source".into());
                }
                if d >= state.s.len()
                    || matches!(state.s[d], Scalar::Saved | Scalar::Pending)
                    || !primitive && d == users as usize
                {
                    return Err("guarded quad entry mask destination".into());
                }
                state.s[d] = Scalar::EntryWord;
            }
            "S_MOV_B32"
                if state.exec == Exec::Entry
                    && primitive
                    && d < state.s.len()
                    && d != users as usize
                    && (a == 255 && i.words() == 2
                        || QuadTexture::inline_guard(a as u32).is_some()) =>
            {
                if matches!(state.s[d], Scalar::Saved | Scalar::Pending) {
                    return Err("guarded quad scalar entry constant overwrite".into());
                }
                state.s[d] = Scalar::Literal;
            }
            "S_MOV_B32" if state.exec == Exec::Entry => {
                if !pixel_primitive_mask_move(i, users)
                    || saved.is_some()
                    || matches!(
                        state.s[users as usize],
                        Scalar::Pending | Scalar::Opaque | Scalar::Frozen
                    )
                {
                    return Err("guarded quad primitive mask USER_SGPR".into());
                }
                primitive = true;
            }
            "S_MOV_B64"
                if state.exec == Exec::Entry
                    && primitive
                    && saved.is_none()
                    && w & 0xff80ffff == 0xbe80047e
                    && (6..=104).contains(&d)
                    && d.is_multiple_of(2) =>
            {
                if state.s[d..d + 2].contains(&Scalar::Pending) {
                    return Err("guarded quad scalar entry EXEC overwrite".into());
                }
                saved = Some(d);
                state.s[d..d + 2].fill(Scalar::Saved);
            }
            "S_WQM_B64" if state.exec == Exec::Entry && saved.is_some() && w == 0xbefe0a7e => {
                state.exec = Exec::Whole
            }
            "EXP" if state.exec == Exec::Restored && k + 1 < p.len() => {
                let target = exports;
                exports += 1;
                let flags = 0xf8000400
                    | (target << 4)
                    | (u32::from(target == 0) << 12)
                    | (u32::from(k + 2 == p.len()) << 11);
                let mask = w & 15;
                if w & !15 != flags
                    || !(mask == 15 || targets > 1 && mask == 3)
                    || state.v[x] != Lane::Packed
                    || mask == 15 && state.v[y] != Lane::Packed
                {
                    return Err("guarded quad packed export".into());
                }
            }
            "S_ENDPGM" if k + 1 == p.len() && exports == targets && clamp => (),
            _ if state.exec != Exec::Whole => return Err("guarded quad inactive helper".into()),
            "S_BITCMP1_B32" | "S_AND_B32" if frozen && guard.is_none() && !inside && !joined => {
                if state.s.get(a) != Some(&Scalar::Frozen) || !immediate(b) {
                    return Err("guarded quad masked guard pending or nonuniform source".into());
                }
                if i.name() == "S_BITCMP1_B32" {
                    guard = Some(k);
                } else {
                    if d >= state.s.len()
                        || matches!(state.s[d], Scalar::Saved | Scalar::Pending)
                        || masked
                    {
                        return Err("guarded quad masked guard destination".into());
                    }
                    masked = true;
                    state.s[d] = Scalar::Masked;
                }
            }
            "S_CMP_LG_U32"
                if guard.is_none()
                    && (state.s.get(a) == Some(&Scalar::Masked) && immediate(b)
                        || state.s.get(b) == Some(&Scalar::Masked) && immediate(a)) =>
            {
                guard = Some(k);
            }
            "S_CMP_EQ_U32" if frozen && guard.is_none() => {
                let operand = |s| state.integer(s) || QuadTexture::inline_guard(s as u32).is_some();
                if !operand(a)
                    || !operand(b)
                    || state.s.get(a) != Some(&Scalar::Frozen)
                        && state.s.get(b) != Some(&Scalar::Frozen)
                {
                    return Err("guarded quad snapshot guard source".into());
                }
                guard = Some(k);
            }
            "S_CMP_LG_U32" if guard.is_none() && (128..=208).contains(&a) => {
                if state.s.get(b) != Some(&Scalar::User) || masked {
                    return Err("guarded quad uniform guard source".into());
                }
                guard = Some(k);
            }
            "S_CSELECT_B64"
                if !inside
                    && !joined
                    && guard.is_some_and(|site| p[site].name() == "S_CMP_EQ_U32")
                    && w & 65535 == 0x807e
                    && d <= 106
                    && d.is_multiple_of(2) =>
            {
                let pair = &mut state.s[d..d + 2];
                if pair.contains(&Scalar::Saved) || pair.contains(&Scalar::Pending) {
                    return Err("guarded quad select overwrite".into());
                }
                pair.fill(Scalar::Select(d as u32));
            }
            "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1"
                if !inside
                    && !joined
                    && w & 0x8000 == 0
                    && guard.is_some_and(|site| {
                        i.name() == "S_CBRANCH_SCC0"
                            || masked
                            || matches!(p[site].name(), "S_CMP_EQ_U32" | "S_BITCMP1_B32")
                    }) =>
            {
                if state.s.contains(&Scalar::Pending) {
                    return Err("guarded quad scalar entry wait".into());
                }
                bypass = Some((pc + (w & 65535) as usize, body.len(), state.clone()));
            }
            "V_INTERP_MOV_F32" => {
                let dest = (w >> 18 & 255) as usize;
                if a != 2 || w >> 8 & 255 >= 31 * 4 {
                    return Err("guarded quad requires P0 of a linked parameter".into());
                }
                if matches!(state.v[dest], Lane::Size | Lane::Sample) {
                    return Err("guarded quad outstanding image result".into());
                }
                state.v[dest] = Lane::Whole;
            }
            "V_INTERP_P1_F32" | "V_INTERP_P2_F32" if !inside && !joined => {
                let dest = (w >> 18 & 255) as usize;
                let channel = w >> 8 & 255;
                if channel >= 31 * 4 {
                    return Err("guarded quad parameter".into());
                }
                state.v[dest] = match (i.name(), a, state.v[dest]) {
                    ("V_INTERP_P1_F32", 0, _) if state.v[0] == Lane::I => Lane::Partial(channel),
                    ("V_INTERP_P2_F32", 1, Lane::Partial(c))
                        if c == channel && state.v[1] == Lane::J =>
                    {
                        Lane::Center(c)
                    }
                    _ => return Err("guarded quad center provenance".into()),
                };
            }
            "V_MUL_F32"
                if !inside
                    && !joined
                    && i.encoding().name == "VOP2_INST_LITERAL"
                    && w & 511 == 255 =>
            {
                state.arithmetic(i)?;
                state.v[v] = Lane::Alpha;
            }
            "V_MAC_F32" if inside => {
                if state.v[v] != Lane::Alpha {
                    return Err("guarded quad missing incoming alpha".into());
                }
                state.arithmetic(i)?;
                state.v[v] = Lane::Alpha;
                alpha = true;
            }
            "V_MOV_B32" if inside && !query && !sampled && w & !(255 << 17) == 0x7e000280 => {
                state.v[v] = Lane::Zero
            }
            "S_LSHR_B32" | "S_AND_B32" if inside && matches!(d, 106 | 107) => {
                if state.s.get(a) != Some(&Scalar::User) {
                    return Err("guarded quad descriptor offset source".into());
                }
                state.s[d] = match (i.name(), b) {
                    ("S_LSHR_B32", 128..=159) => Scalar::Shift(k),
                    ("S_AND_B32", 255) if i.words() == 2 => Scalar::Mask(k),
                    _ => return Err("guarded quad descriptor offset".into()),
                };
                continue;
            }
            "S_LSHL_B32" if inside && matches!(d, 106 | 107) && (128..=159).contains(&b) => {
                let (image, source) = match state.s.get(a) {
                    Some(&Scalar::Shift(source)) => (true, source),
                    Some(&Scalar::Mask(source)) => (false, source),
                    _ => return Err("guarded quad descriptor shift".into()),
                };
                state.s[d] = Scalar::Offset {
                    image,
                    source,
                    scale: k,
                };
                continue;
            }
            "S_LOAD_DWORDX8" | "S_BUFFER_LOAD_DWORDX8" | "S_BUFFER_LOAD_DWORDX4" if inside => {
                if pending {
                    return Err("guarded quad descriptor wait".into());
                }
                pending = true;
                let is_image = i.name() == "S_BUFFER_LOAD_DWORDX8";
                let dst = (w >> 6 & 127) as usize;
                let src = (w & 63) as usize * 2;
                let offset = (z >> 25) as usize;
                let len = if i.name() == "S_BUFFER_LOAD_DWORDX4" {
                    4
                } else {
                    8
                };
                if dst + len > 106
                    || !dst.is_multiple_of(4)
                    || z & 0x01f00003 != 0
                    || state.s[dst..dst + len].contains(&Scalar::Saved)
                {
                    return Err("guarded quad descriptor destination or controls".into());
                }
                if i.name() == "S_LOAD_DWORDX8" {
                    if table.replace(k).is_some() {
                        return Err("guarded quad repeated table".into());
                    }
                    if w & !0x1fff != 0xf40c0000
                        || offset != 125
                        || state.s.get(src..src + 2) != Some(&[Scalar::User; 2])
                    {
                        return Err("guarded quad table pointer".into());
                    }
                    for j in 0..8 {
                        state.s[dst + j] = Scalar::Table(j as u32)
                    }
                } else {
                    let Some(&Scalar::Table(word @ (0 | 4))) = state.s.get(src) else {
                        return Err("guarded quad table overwrite".into());
                    };
                    if !(0..4).all(|j| state.s[src + j] == Scalar::Table(word + j as u32))
                        || w & !0x1fff != if is_image { 0xf42c0000 } else { 0xf4280000 }
                    {
                        return Err("guarded quad descriptor dependency".into());
                    }
                    let Some(&Scalar::Offset {
                        image: is_offset_image,
                        source,
                        scale,
                    }) = state.s.get(offset)
                    else {
                        return Err("guarded quad descriptor dependency".into());
                    };
                    let path = if is_image { &mut image } else { &mut sampler };
                    if is_offset_image != is_image || path.replace([source, scale, k]).is_some() {
                        return Err("guarded quad descriptor dependency".into());
                    }
                    let kind = if is_image {
                        image_word = word;
                        Scalar::Image
                    } else {
                        sampler_word = word;
                        Scalar::Sampler
                    };
                    state.s[dst..dst + len].fill(kind);
                }
                continue;
            }
            "S_WAITCNT" if inside && w == 0xbf8cc07f => {
                pending = false;
                continue;
            }
            "S_NOP" if pending => return Err("guarded quad descriptor wait".into()),
            "IMAGE_GET_RESINFO"
                if inside
                    && !query
                    && !sampled
                    && !pending
                    && w == 0xf0380308
                    && z >> 21 == 0
                    && y < 255
                    && state.v[x] == Lane::Zero
                    && state.s.get(r..r + 8) == Some(&[Scalar::Image; 8]) =>
            {
                state.v[y..y + 2].fill(Lane::Size);
                query = true;
                state.outstanding = 1
            }
            "IMAGE_SAMPLE"
                if inside
                    && !pending
                    && !sampled
                    && w == 0xf0800109
                    && z >> 26 == 0
                    && x < 255
                    && matches!(state.v[x..x + 2], [Lane::Center(u), Lane::Center(v)] if u.is_multiple_of(2) && v == u + 1)
                    && state.v[y] != Lane::Size =>
            {
                let s = (z >> 21 & 31) as usize * 4;
                if state.s.get(r..r + 8) != Some(&[Scalar::Image; 8])
                    || state.s.get(s..s + 4) != Some(&[Scalar::Sampler; 4])
                {
                    return Err("guarded quad image or sampler overwrite".into());
                }
                state.v[y] = Lane::Sample;
                sampled = true;
                state.outstanding += 1
            }
            "S_WAITCNT" if w == 0xbf8c3f71 && state.outstanding == 2 => {
                for l in &mut state.v {
                    if *l == Lane::Size {
                        *l = Lane::Integer
                    }
                }
                state.outstanding = 1
            }
            "V_CVT_F32_I32"
                if i.encoding().name == "ENC_VOP1"
                    && w & 256 != 0
                    && state.v[a] == Lane::Integer
                    && !matches!(state.v[v], Lane::Size | Lane::Sample) =>
            {
                state.v[v] = Lane::Whole
            }
            "S_WAITCNT" if w == 0xbf8c3f70 && state.outstanding != 0 => {
                for l in &mut state.v {
                    *l = match *l {
                        Lane::Sample => Lane::Whole,
                        Lane::Size => Lane::Integer,
                        value => value,
                    };
                }
                state.outstanding = 0
            }
            "V_MOV_B32" | "V_SUB_F32"
                if state.outstanding == 0 && i.encoding().name.ends_with("DPP16") =>
            {
                state.vector(x)?;
                match (i.name(), z & !255) {
                    ("V_MOV_B32", 0xff080000) => (),
                    ("V_SUB_F32", 0xff085500 | 0xff08aa00) => {
                        state.vector((w >> 9 & 255) as usize)?
                    }
                    _ => return Err("guarded quad DPP controls".into()),
                }
                state.v[v] = Lane::Whole
            }
            "V_ADD_F32" | "V_MUL_F32"
                if state.outstanding == 0 && i.encoding().name == "VOP2_VOP_SDWA" =>
            {
                clamp |= matches!(Sdwa::decode(i)?, Sdwa::MulClamp);
                state.vector(x)?;
                state.vector((w >> 9 & 255) as usize)?;
                state.v[v] = Lane::Whole
            }
            "S_WAITCNT" => return Err("guarded quad image wait".into()),
            "S_MOV_B32" if joined && d < 6 && a == 255 && i.words() == 2 => {
                state.s[d] = Scalar::Literal
            }
            "S_AND_B32" | "S_BFE_U32"
                if joined
                    && matches!(d, 0..=5 | 106 | 107)
                    && b == 255
                    && i.words() == 2
                    && matches!(
                        state.s.get(a),
                        Some(Scalar::User | Scalar::Frozen | Scalar::EntryWord)
                    ) =>
            {
                compared = false;
                state.s[d] = Scalar::Extract;
            }
            "S_CMP_LE_U32" if joined => {
                if !state.integer(a) || !(128..=192).contains(&b) {
                    return Err("guarded quad scalar comparison source".into());
                }
                compared = true;
            }
            "S_CSELECT_B64" if compared && w & 65535 == 0x807e && matches!(d, 0 | 2 | 4 | 106) => {
                state.s[d..d + 2].fill(Scalar::Select(d as u32));
            }
            "V_CVT_PKRTZ_F16_F32" if joined && i.encoding().name == "ENC_VOP2" && w & 256 != 0 => {
                state.vector(a)?;
                let second = (w >> 9 & 255) as usize;
                if state.v[second] == Lane::Alpha {
                    packed_alpha = true;
                } else {
                    state.vector(second)?;
                }
                state.v[v] = Lane::Packed;
            }
            "S_MOV_B64" if joined => {
                if w & !255 != 0xbefe0400
                    || Some(a) != saved
                    || state.s[a..a + 2] != [Scalar::Saved; 2]
                {
                    return Err("guarded quad EXEC restore".into());
                }
                if !packed_alpha {
                    return Err("guarded quad bypass alpha".into());
                }
                state.exec = Exec::Restored;
            }
            name if name.starts_with("V_") => state.arithmetic(i)?,
            _ => return Err(format!("guarded quad {} dependency or controls", i.name())),
        }
        body.push(*i);
    }
    if exports != targets || p.last().is_none_or(|i| i.name() != "S_ENDPGM") {
        return Err("guarded quad clamp or end".into());
    }
    let mut options = Options::graphics(Stage::Pixel, users, 2);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.color_format = 0x4444_4444 >> (4 * (8 - targets));
    options.combined_sampler = true;
    options.dx10_clamp = Some(dx10);
    let spv = tx::lower_join(&body, &options).map_err(|e| e.to_string())?;
    Ok(QuadTexture {
        spv,
        guard: guard.ok_or("guarded quad uniform branch")?,
        table: table.ok_or("guarded quad missing table")?,
        image: image.ok_or("guarded quad missing image")?,
        sampler: sampler.ok_or("guarded quad missing sampler")?,
        image_word,
        sampler_word,
    })
}
