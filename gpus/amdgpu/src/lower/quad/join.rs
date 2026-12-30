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
    Table(u32),
    Image,
    Sampler,
    Shift,
    Mask,
    Offset(u32),
    Literal,
    Extract,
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

    fn integer(&self, k: usize) -> bool {
        matches!(self.s.get(k), Some(Scalar::User | Scalar::Extract))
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
        let read = |x: usize| self.vector(x.checked_sub(256).ok_or("guarded quad vector operand")?);
        let inline = matches!(a, 128..=208 | 240..=248);
        match (i.name(), i.encoding().name) {
            (
                "V_CVT_F32_UBYTE0" | "V_CVT_F32_UBYTE1" | "V_CVT_F32_UBYTE2" | "V_CVT_F32_UBYTE3",
                "ENC_VOP1",
            ) => {
                if self.s.get(a) != Some(&Scalar::User) {
                    return Err("guarded quad overwritten user".into());
                }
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
    pub image_word: u32,
    pub sampler_word: u32,
}

/// RDNA 2 ISA pp. 29, 217: VM_CNT retires image operations in issue order.
pub fn lower_quad_texture(p: &[Inst], users: u32, dx10: bool) -> Result<QuadTexture, String> {
    if !guarded_pixel_user_sgprs(users) {
        return Err(format!(
            "guarded quad launch SPI_SHADER_PGM_RSRC2_PS.USER_SGPR={users:#x}"
        ));
    }
    validate_target(Isa::Ps5, p, Stage::Pixel).map_err(|e| e.to_string())?;
    if !(91..=98).contains(&p.len()) {
        return Err("guarded quad schedule".into());
    }
    let targets = p.len() - 90;
    let mut state = State {
        s: [Scalar::Unknown; 108],
        v: [Lane::Missing; 256],
        exec: Exec::Entry,
        outstanding: 0,
    };
    state.s[..users as usize].fill(Scalar::User);
    state.v[..2].copy_from_slice(&[Lane::I, Lane::J]);
    let mut bypass = None;
    let mut body: Vec<Inst> = Vec::new();
    let mut saved = 0;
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
        if k == 55 {
            let span = body[12..].iter().map(Inst::words).sum::<usize>();
            body[11].raw[0] = body[11].raw[0] & !65535 | span as u32;
            state.join(bypass.as_ref().ok_or("guarded quad missing bypass")?)?;
        }
        if (4..88).contains(&k) && state.exec != Exec::Whole {
            return Err("guarded quad inactive helper".into());
        }
        match (k, i.name()) {
            (0, "S_INST_PREFETCH") => (),
            (1, "S_MOV_B32") if pixel_primitive_mask_move(i, users) => (),
            (1, _) => return Err("guarded quad primitive mask USER_SGPR".into()),
            (2, "S_MOV_B64")
                if w & 0xff80ffff == 0xbe80047e
                    && (6..=104).contains(&d)
                    && d.is_multiple_of(2) =>
            {
                saved = d;
                state.s[d..d + 2].fill(Scalar::Saved)
            }
            (3, "S_WQM_B64") if w == 0xbefe0a7e => state.exec = Exec::Whole,
            (4, "S_CMP_LG_U32") if (128..=208).contains(&a) => {
                if state.s.get(b) != Some(&Scalar::User) {
                    return Err("guarded quad uniform guard source".into());
                }
            }
            (5 | 6, "V_INTERP_P1_F32") | (8 | 9, "V_INTERP_P2_F32") => {
                let dest = (w >> 18 & 255) as usize;
                let channel = w >> 8 & 255;
                if channel > 1 {
                    return Err("guarded quad parameter".into());
                }
                state.v[dest] = match (k, a, state.v[dest]) {
                    (5 | 6, 0, _) if state.v[0] == Lane::I => Lane::Partial(channel),
                    (8 | 9, 1, Lane::Partial(c)) if c == channel && state.v[1] == Lane::J => {
                        Lane::Center(c)
                    }
                    _ => return Err("guarded quad center provenance".into()),
                };
            }
            (10, "V_MUL_F32") if i.encoding().name == "VOP2_INST_LITERAL" && w & 511 == 255 => {
                state.arithmetic(i)?;
                state.v[v] = Lane::Alpha;
            }
            (54, "V_MAC_F32") if state.v[v] == Lane::Alpha => {
                state.arithmetic(i)?;
                state.v[v] = Lane::Alpha;
            }
            (11, "S_CBRANCH_SCC0")
                if (w & 65535) as usize == p[12..55].iter().map(Inst::words).sum::<usize>() =>
            {
                bypass = Some(state.clone())
            }
            (12, "V_MOV_B32") if w & !(255 << 17) == 0x7e000280 => state.v[v] = Lane::Zero,
            (13, "S_LSHR_B32") | (16, "S_AND_B32") if matches!(d, 106 | 107) => {
                if state.s.get(a) != Some(&Scalar::User) {
                    return Err("guarded quad descriptor offset source".into());
                }
                state.s[d] = match (k, b) {
                    (13, 128..=159) => Scalar::Shift,
                    (16, 255) if i.words() == 2 => Scalar::Mask,
                    _ => return Err("guarded quad descriptor offset".into()),
                };
                continue;
            }
            (15 | 21, "S_LSHL_B32") if matches!(d, 106 | 107) && (128..=159).contains(&b) => {
                if !matches!(
                    (k, state.s.get(a)),
                    (15, Some(Scalar::Shift)) | (21, Some(Scalar::Mask))
                ) {
                    return Err("guarded quad descriptor shift".into());
                }
                state.s[d] = Scalar::Offset(k as u32);
                continue;
            }
            (14, "S_LOAD_DWORDX8")
            | (18, "S_BUFFER_LOAD_DWORDX8")
            | (22, "S_BUFFER_LOAD_DWORDX4") => {
                let dst = (w >> 6 & 127) as usize;
                let src = (w & 63) as usize * 2;
                let offset = (z >> 25) as usize;
                let len = if k == 22 { 4 } else { 8 };
                if dst + len > 106
                    || !dst.is_multiple_of(4)
                    || z & 0x01f00003 != 0
                    || state.s[dst..dst + len].contains(&Scalar::Saved)
                {
                    return Err("guarded quad descriptor destination or controls".into());
                }
                if k == 14 {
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
                        || state.s.get(offset)
                            != Some(&Scalar::Offset(if k == 18 { 15 } else { 21 }))
                        || w & !0x1fff != if k == 18 { 0xf42c0000 } else { 0xf4280000 }
                    {
                        return Err("guarded quad descriptor dependency".into());
                    }
                    let kind = if k == 18 {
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
            (17 | 19 | 23, "S_WAITCNT") if w == 0xbf8cc07f => continue,
            (20, "IMAGE_GET_RESINFO")
                if w == 0xf0380308
                    && z >> 21 == 0
                    && y < 255
                    && state.v[x] == Lane::Zero
                    && state.s.get(r..r + 8) == Some(&[Scalar::Image; 8]) =>
            {
                state.v[y..y + 2].fill(Lane::Size);
                state.outstanding = 1
            }
            (24, "IMAGE_SAMPLE")
                if w == 0xf0800109
                    && z >> 26 == 0
                    && x < 255
                    && state.v[x..x + 2] == [Lane::Center(0), Lane::Center(1)]
                    && state.v[y] != Lane::Size =>
            {
                let s = (z >> 21 & 31) as usize * 4;
                if state.s.get(r..r + 8) != Some(&[Scalar::Image; 8])
                    || state.s.get(s..s + 4) != Some(&[Scalar::Sampler; 4])
                {
                    return Err("guarded quad image or sampler overwrite".into());
                }
                state.v[y] = Lane::Sample;
                state.outstanding = 2
            }
            (25, "S_WAITCNT") if w == 0xbf8c3f71 && state.outstanding == 2 => {
                for l in &mut state.v {
                    if *l == Lane::Size {
                        *l = Lane::Integer
                    }
                }
                state.outstanding = 1
            }
            (26 | 27, "V_CVT_F32_I32")
                if i.encoding().name == "ENC_VOP1"
                    && w & 256 != 0
                    && state.v[a] == Lane::Integer
                    && state.v[v] != Lane::Sample =>
            {
                state.v[v] = Lane::Whole
            }
            (28, "S_WAITCNT") if w == 0xbf8c3f70 && state.outstanding == 1 => {
                for l in &mut state.v {
                    if *l == Lane::Sample {
                        *l = Lane::Whole
                    }
                }
                state.outstanding = 0
            }
            (32..=42, "V_MOV_B32" | "V_SUB_F32") if i.encoding().name.ends_with("DPP16") => {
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
            (39..=51, "V_ADD_F32" | "V_MUL_F32") if i.encoding().name == "VOP2_VOP_SDWA" => {
                clamp |= matches!(Sdwa::decode(i)?, Sdwa::MulClamp);
                state.vector(x)?;
                state.vector((w >> 9 & 255) as usize)?;
                state.v[v] = Lane::Whole
            }
            (58, "S_MOV_B32") if d < 6 && a == 255 && i.words() == 2 => {
                state.s[d] = Scalar::Literal
            }
            (59, "S_AND_B32") | (63 | 64, "S_BFE_U32")
                if matches!(d, 0..=5 | 106 | 107)
                    && b == 255
                    && i.words() == 2
                    && state.s.get(a) == Some(&Scalar::User) =>
            {
                state.s[d] = Scalar::Extract
            }
            (68 | 79 | 82, "S_CMP_LE_U32") if state.integer(a) && (128..=192).contains(&b) => (),
            (78 | 81 | 84, "S_CSELECT_B64")
                if w & 65535 == 0x807e && matches!(d, 0 | 2 | 4 | 106) =>
            {
                state.s[d..d + 2].fill(Scalar::Select(d as u32))
            }
            (86 | 87, "V_CVT_PKRTZ_F16_F32") if i.encoding().name == "ENC_VOP2" && w & 256 != 0 => {
                state.vector(a)?;
                let second = (w >> 9 & 255) as usize;
                if k == 87 {
                    if state.v[second] != Lane::Alpha {
                        return Err("guarded quad bypass alpha".into());
                    }
                } else {
                    state.vector(second)?;
                }
                state.v[v] = Lane::Packed
            }
            (88, "S_MOV_B64")
                if w & !255 == 0xbefe0400
                    && a == saved
                    && state.s[a..a + 2] == [Scalar::Saved; 2] =>
            {
                state.exec = Exec::Restored
            }
            (89.., "EXP") if k + 1 < p.len() => {
                let target = (k - 89) as u32;
                let flags = 0xf8000400
                    | (target << 4)
                    | (u32::from(target == 0) << 12)
                    | (u32::from(k + 2 == p.len()) << 11);
                let mask = w & 15;
                if w & !15 != flags
                    || !(mask == 15 || targets > 1 && mask == 3)
                    || state.exec != Exec::Restored
                    || state.v[x] != Lane::Packed
                    || mask == 15 && state.v[y] != Lane::Packed
                {
                    return Err("guarded quad packed export".into());
                }
            }
            (90.., "S_ENDPGM") if k + 1 == p.len() && clamp => (),
            (7 | 29..=53 | 55..=57 | 60..=62 | 65..=67 | 69..=77 | 80 | 83 | 85, name)
                if name.starts_with("V_") =>
            {
                state.arithmetic(i)?
            }
            (2..=3, _) => return Err("guarded quad EXEC save or expansion".into()),
            (4 | 11, _) => return Err("guarded quad uniform branch".into()),
            (12, _) => return Err("guarded quad size LOD".into()),
            (17 | 19 | 23, _) => return Err("guarded quad descriptor wait".into()),
            (20, _) => return Err("guarded quad size resource or controls".into()),
            (24, _) => return Err("guarded quad sample coordinates or controls".into()),
            (25 | 28, _) => return Err("guarded quad image wait".into()),
            (26 | 27, _) => {
                return Err("guarded quad size conversion before completion or alias".into());
            }
            (54, _) => return Err("guarded quad missing incoming alpha".into()),
            (68 | 79 | 82, _) => return Err("guarded quad scalar comparison source".into()),
            (88, _) => return Err("guarded quad EXEC restore".into()),
            (89, _) => return Err("guarded quad packed export".into()),
            (90.., _) => return Err("guarded quad clamp or end".into()),
            _ => {
                return Err(format!(
                    "guarded quad {} schedule, dependency or controls",
                    i.name()
                ));
            }
        }
        body.push(*i);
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
        image_word,
        sampler_word,
    })
}
