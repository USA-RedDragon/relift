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

#[derive(Clone, Copy, Eq, PartialEq, Ord, PartialOrd)]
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
}

impl Record {
    pub(super) fn emit(self, c: &mut String, row: usize) -> fmt::Result {
        writeln!(
            c,
            "    {{ .row = {row}, .version = 1, .image = {}, .sampler = {}, .guard = {}, .guard_value = {} }},",
            self.image, self.sampler, self.guard, self.value
        )
    }
}

pub(super) fn quad(program: &[Inst], dx10: bool) -> Result<(Record, Vec<u32>), String> {
    let proof = relift_gpu_amdgpu::lower::lower_quad_texture(program, dx10)?;
    paths(program, proof, 14, [13, 15, 18], [16, 21, 22])
}

pub(super) fn discard(program: &[Inst], dx10: bool) -> Result<(Record, Vec<u32>), String> {
    let proof = relift_gpu_amdgpu::lower::lower_guarded_discard(program, dx10)?;
    paths(program, proof, 18, [16, 22, 23], [15, 17, 21])
}

fn paths(
    program: &[Inst],
    proof: relift_gpu_amdgpu::lower::QuadTexture,
    table: usize,
    [right, image_scale, image_load]: [usize; 3],
    [mask, sampler_scale, sampler_load]: [usize; 3],
) -> Result<(Record, Vec<u32>), String> {
    let cmp = &program[4];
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
    let guard = 1 + (cmp.raw[0] >> 8 & 255);
    let value = constant(cmp, cmp.raw[0] & 255).ok_or("guarded quad comparison")?;
    Ok((
        Record {
            image,
            sampler,
            guard,
            value,
        },
        proof.spv,
    ))
}

fn constant(i: &Inst, code: u32) -> Option<u32> {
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

pub(super) fn resolve(program: &[Inst], users: u32) -> Result<(Record, Vec<Inst>), String> {
    resolve_inner(program, users, None)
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
    let [cmp, branch, table, wait, rest @ ..] = program else {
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
    if pair + 1 >= users || soff != 125 || wait.raw[0] != 0xbf8cc07f {
        return Err("indirect table dependency".into());
    }
    let mut offsets = [None; 2];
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
            "S_AND_B32" | "S_LSHR_B32" if (106..=107).contains(&dst) && a < users => {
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
                offsets[(dst - 106) as usize] = Some(o);
            }
            "S_LSHL_B32" if (106..=107).contains(&dst) && (106..=107).contains(&a) => {
                let mut offset = offsets[(a - 106) as usize].ok_or("indirect offset source")?;
                if offset.left != 0 {
                    return Err("indirect offset shift".into());
                }
                offset.left = constant(i, b)
                    .filter(|x| *x < 32)
                    .ok_or("indirect offset shift")?;
                offsets[(dst - 106) as usize] = Some(offset);
            }
            "S_BUFFER_LOAD_DWORDX4" | "S_BUFFER_LOAD_DWORDX8" => {
                let (words, op, slot) = if i.name() == "S_BUFFER_LOAD_DWORDX8" {
                    (8, 0xf42c0000, &mut image)
                } else {
                    (4, 0xf4280000, &mut sampler)
                };
                let (dest, source, immediate, code) = load(i, users, words, op)?;
                if slot.is_some()
                    || ![base, base + 4].contains(&source)
                    || (dest < base + 8 && base < dest + words)
                {
                    return Err("indirect table dependency".into());
                }
                let offset = match code {
                    125 => Offset::default(),
                    106 | 107 => offsets[(code - 106) as usize].ok_or("indirect offset source")?,
                    _ => return Err("indirect offset source".into()),
                };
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
            "S_WAITCNT" if w == 0xbf8cc07f => wait_ready = true,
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
                        value,
                    },
                    body,
                ));
            }
            name => return Err(format!("unsupported indirect descriptor operation {name}")),
        }
    }
    Err("indirect point body missing".into())
}
