//! A checked binding is selected once per active Wave64 image issue.
use super::fast_entry::{Hooks, Wave, lower};
pub(in crate::lower) use super::structured::image_forms::address_bytes;
pub(super) use super::structured::image_forms::result_words;
use super::structured::image_forms::{decode_geometry, emit_lane, fast_class};
use super::{
    DECO_BINDING, DECO_DESCRIPTOR_SET, EXEC_LO, Inst, LowerError, Options, Register, Res, Tx,
    fast_scalar, op,
};
use crate::{Decode, Isa};

mod typed;

pub(super) const MAX: u32 = 4;
const FAULT: u32 = 1 << 10;
const WIDTH: u32 = 12;

#[derive(Default)]
pub(super) struct Table {
    start: u32,
    classes: u32,
    capacity: u32,
    bindings: [[Option<u32>; MAX as usize]; 9],
}

fn stop(reason: &str) -> LowerError {
    LowerError::Unsupported(reason.into())
}

fn sample(i: &Inst) -> bool {
    candidate(i) && i.name() != "IMAGE_LOAD"
}

pub(in crate::lower) fn candidate(i: &Inst) -> bool {
    super::structured::image_forms::fast_kind(i).is_some()
}

pub(super) fn key(code: &[Inst]) -> Result<u32, &'static str> {
    code.iter().filter(|i| candidate(i)).try_fold(0, |bits, i| {
        let id = fast_class(i).ok_or("FAST image class")?;
        Ok(bits | (1 << id))
    })
}

pub(super) fn words(classes: u32, capacity: u32) -> Res<u32> {
    if classes == 0 {
        return Ok(0);
    }
    if classes & !0x1ff != 0 {
        return Err(stop("FAST image class"));
    }
    if !(1..=MAX).contains(&capacity) {
        return Err(stop("FAST image capacity"));
    }
    Ok(2 + WIDTH * capacity * classes.count_ones())
}

pub(super) fn init(t: &mut Tx, wave: Wave, start: u32, classes: u32, capacity: u32) {
    for (at, expected) in [(start, 1), (start + 1, classes)] {
        let value = t.load_word(at);
        let bad = t.testk(op::I_NOT_EQUAL, value, expected);
        wave.fail(t, bad, FAULT);
    }
    t.image_table.start = start + 2;
    t.image_table.classes = classes;
    t.image_table.capacity = capacity;
}

pub(super) fn addresses(i: &Inst) -> Result<Vec<u32>, &'static str> {
    decode_geometry(i)
        .map(|f| f.regs)
        .map_err(|_| "FAST image operands")
}

pub(in crate::lower) fn check(i: &Inst) -> Result<Vec<u32>, &'static str> {
    if sample(i) {
        return super::fast_sample::check(i);
    }
    let [w, z, ..] = i.raw;
    if i.isa != Isa::Ps5
        || i.name() != "IMAGE_LOAD"
        || !matches!(i.encoding().name, "ENC_MIMG" | "MIMG_NSA1")
    {
        return Err("FAST image opcode");
    }
    if fast_class(i).is_none() {
        return Err("FAST LOAD dimension");
    }
    if w & !0xf3e != 0xf000_0000 || z >> 21 != 0 {
        return Err("FAST LOAD controls");
    }
    let mask = w >> 8 & 15;
    if mask == 0 {
        return Err("FAST LOAD mask");
    }
    if (z >> 16 & 31) > 24 || (z >> 8 & 255) + mask.count_ones() > 256 {
        return Err("FAST LOAD register span");
    }
    addresses(i)
}

fn registers(i: &Inst) -> impl Iterator<Item = u32> {
    let base = (i.raw[1] >> 16 & 31) * 4;
    let sampler = (i.raw[1] >> 21 & 31) * 4;
    let width = if sample(i) { 4 } else { 0 };
    (base..base + 8).chain(sampler..sampler + width)
}

/// Only the conditional observer can reach this path. Never substitute a
/// memory emulator for the descriptor check, or an ABI slot for a register.
pub(super) fn observe(t: &mut Tx, i: &Inst) -> Res<()> {
    let regs = check(i).map_err(stop)?;
    for r in [EXEC_LO, EXEC_LO + 1].into_iter().chain(registers(i)) {
        t.observe(Register::Scalar(r), false);
    }
    for r in regs {
        t.observe(Register::Vector(r), false);
    }
    let dst = i.raw[1] >> 8 & 255;
    for j in 0..result_words(i) {
        t.observe(Register::Vector(dst + j), true);
    }
    Ok(())
}

/// All active lanes share the same waited scalar tuple. Compare the whole
/// table before entering any lane loop. TYPE zero is deliberately refused,
/// independently of any key match. The host owns exact view correspondence.
pub(super) fn emit(t: &mut Tx, wave: Wave, i: &Inst) -> Res<()> {
    check(i).map_err(stop)?;
    let class_id = fast_class(i).ok_or_else(|| stop("FAST image class"))?;
    let bit = 1 << class_id;
    if t.image_table.classes & bit == 0 || t.sampler_var.is_some() {
        return Err(stop("FAST image binding"));
    }
    let form = decode_geometry(i)?;
    let exec = t.sreg(EXEC_LO);
    let active = t.image_active(exec);
    t.when(active, |t| {
        let mut descriptor = [t.cu(0); 12];
        for (word, r) in descriptor.iter_mut().zip(registers(i)) {
            *word = t.sreg(r);
        }
        let ty = t.opk(op::SHIFT_RIGHT_LOGICAL, descriptor[3], 28);
        let wrong = t.testk(op::I_NOT_EQUAL, ty, 8 + (i.raw[0] >> 3 & 7));
        wave.fail(t, wrong, FAULT);
        let dim = i.raw[0] >> 3 & 7;
        if class_id > 2 {
            typed::domain(t, wave, descriptor, !sample(i), dim);
        } else if sample(i) {
            let [.., a, b, c, d] = descriptor;
            let valid = super::fast_sample::valid(t, [a, b, c, d]);
            let invalid = t.not_b(valid);
            wave.fail(t, invalid, FAULT);
        }
        let capacity = t.image_table.capacity;
        let preceding = (t.image_table.classes & (bit - 1)).count_ones();
        let first = t.image_table.start + preceding * capacity * WIDTH;
        let mut hits = Vec::new();
        let mut count = t.cu(0);
        for j in 0..capacity {
            let mut hit = t.m.c_bool(true);
            for (k, word) in descriptor.into_iter().enumerate() {
                let expected = t.load_word(first + j * WIDTH + k as u32);
                let same = t.test(op::I_EQUAL, expected, word);
                hit = t.and_b(hit, same);
            }
            let add = t.bit(hit);
            count = t.op(op::I_ADD, count, add);
            hits.push(hit);
        }
        let bad = t.testk(op::I_NOT_EQUAL, count, 1);
        wave.fail(t, bad, FAULT);
        if sample(i) {
            let matched = wave.ok(t);
            t.when(matched, |t| {
                t.lanes(exec, |t, lane| {
                    for &reg in &form.regs {
                        let bits = t.vreg(reg, lane);
                        let exponent = t.opk(op::BITWISE_AND, bits, 0x7f80_0000);
                        let undefined = t.testk(op::I_EQUAL, exponent, 0x7f80_0000);
                        wave.fail(t, undefined, FAULT);
                    }
                    if matches!(dim, 3 | 5) {
                        let bits = t.vreg(form.regs[2], lane);
                        typed::layer(t, wave, bits, descriptor[4], dim == 3);
                    }
                    Ok(())
                })
            })?;
        }
        let ok = wave.ok(t);
        let float = t.m.t_f32();
        let (_, sampled) = form.types(t, float);
        for (j, hit) in hits.into_iter().enumerate() {
            let slot = class_id as usize * MAX as usize + j;
            let var = if let Some(var) = t.image_table.bindings[class_id as usize][j] {
                var
            } else {
                let var = t.io_var(0, sampled, None, None);
                t.m.deco(var, DECO_DESCRIPTOR_SET, &[1]);
                t.m.deco(var, DECO_BINDING, &[3 + slot as u32]);
                t.image_table.bindings[class_id as usize][j] = Some(var);
                var
            };
            let selected = t.and_b(ok, hit);
            t.when(selected, |t| {
                t.sampler_var = Some(var);
                let result = t.lanes(exec, |t, lane| emit_lane(t, i, None, &form, float, lane));
                t.sampler_var = None;
                result
            })?;
        }
        Ok(())
    })
}

impl Options {
    /// One-wave audit only, with no publication. Supply one or two operations;
    /// optional leading RESINFO shares the following load's descriptor. T# at
    /// s16, optional S# at s24, operands within v0:7. Users [0,1,2,4,5,6,7],
    /// full v0:7 rows, s0:1 points to successive 12-word records in binding 1.
    /// Use entry v1 with MAX slots per class. Scratch at 16 + 64*reg + lane
    /// exposes all eight rows even after an image fault, not a guest result.
    pub fn fast_image_audit(sites: &[&[u32]]) -> Res<Vec<u32>> {
        if !(1..=2).contains(&sites.len()) {
            return Err(stop("FAST image audit length"));
        }
        let mut words = vec![0xbf8a0000];
        let mut query = false;
        for (k, site) in sites.iter().enumerate() {
            let i = Isa::Ps5
                .decode(site)
                .map_err(|_| stop("FAST image audit decode"))?;
            let prior = query;
            query = k == 0 && sites.len() == 2 && i.name() == "IMAGE_GET_RESINFO";
            let regs = if query {
                vec![i.raw[1] & 255]
            } else {
                check(&i).map_err(stop)?
            };
            let dst = i.raw[1] >> 8 & 255;
            if site.len() != i.words()
                || (i.raw[1] >> 16 & 31) != 4
                || (sample(&i) && (i.raw[1] >> 21 & 31) != 6)
                || regs.iter().any(|&r| r >= 8)
                || dst + result_words(&i) > 8
                || prior && i.name() != "IMAGE_LOAD"
            {
                return Err(stop("FAST image audit registers"));
            }
            if !prior {
                let offset = k as u32 * WIDTH * 4;
                words.extend([0xf40c_0400, 0xfa00_0000 + offset]);
                if sample(&i) {
                    words.extend([0xf408_0600, 0xfa00_0020 + offset]);
                }
                words.push(0xbf8c_0000);
            }
            words.extend_from_slice(site);
            words.push(0xbf8c_0000);
        }
        words.push(0xbf81_0000);
        let program = Isa::Ps5
            .decode_all(&words)
            .map_err(|_| stop("FAST image audit body"))?;
        let hooks = Hooks {
            images: key(&program).map_err(stop)?,
            image_capacity: MAX,
            emit: Some(|t, wave, _, i| match i.name() {
                "S_LOAD_DWORDX8" | "S_LOAD_DWORDX4" => fast_scalar::emit(t, wave.fault, i),
                "S_WAITCNT" => Ok(()),
                "IMAGE_GET_RESINFO" => t.wave_resinfo(i, Some(wave.fault)),
                _ => emit(t, wave, i),
            }),
            commit: Some(snapshot),
            ..Hooks::default()
        };
        let rows = std::array::from_fn::<_, 8, _>(|n| (n as u8, u64::MAX));
        lower(&program, 1, &[0, 1, 2, 4, 5, 6, 7], &rows, hooks)
    }
}

fn snapshot(t: &mut Tx, wave: Wave) -> Res<()> {
    let size = t.m.emit(op::ARRAY_LENGTH, t.u32t, &[wave.scratch, 0]);
    let fits = t.testk(op::U_GREATER_THAN_EQUAL, size, 16 + 8 * 64);
    t.when(fits, |t| {
        let all = t.cu(u32::MAX);
        t.masked_lanes(all, Some(all), |t, lane| {
            for r in 0..8 {
                let value = t.vreg(r, lane);
                let at = t.opk(op::I_ADD, lane, 16 + 64 * r);
                wave.store(t, at, value);
            }
            Ok(())
        })
    })
}
