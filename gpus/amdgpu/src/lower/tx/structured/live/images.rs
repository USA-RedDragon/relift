//! PIX1 baseline: one typed combined binding per row, no descriptor indexing.
//! Call init once after validating the PIX1 header. The host must apply
//! descriptor_image to every live row and retain its exact authorized view,
//! sampler and backing through completion. This module grants no memory.

use super::super::super::{
    DECO_ARRAY_STRIDE, DECO_BINDING, DECO_BLOCK, DECO_DESCRIPTOR_SET, DECO_OFFSET, STORAGE_BUFFER,
    fast_scalar::{guard, reject},
    inst,
};
use super::super::{Res, Tx, image_forms, op, stop};
use crate::{Inst, Isa};
use std::ops::Range;

mod compare;
#[cfg(test)]
pub(super) mod grad;
#[cfg(test)]
mod tests;
mod views;

const IMAGE: u32 = 1 << 10;
const SAMPLER: u32 = 1 << 11;
const PAIR: u32 = 1 << 12;
const DOMAIN: u32 = 1 << 13;
const DIRECTORY: u32 = 1 << 14;
const WIDTH: u32 = 14;

/// Scalar reads, vector reads and vector writes. The caller proves issue,
/// definitions and waits, including each dynamic visit through a backedge.
pub(in crate::lower::tx::structured) fn access(i: &Inst) -> Res<(Vec<u32>, Vec<u32>, Range<u32>)> {
    operands(i, false)
}

pub(super) fn operands(i: &Inst, gradient: bool) -> Res<(Vec<u32>, Vec<u32>, Range<u32>)> {
    let [w, z, ..] = i.raw;
    if i.isa != Isa::Ps5 || !matches!(i.encoding().name, "ENC_MIMG" | "MIMG_NSA1") {
        return Err(stop("PIX1 image encoding"));
    }
    if gradient && class(i) != 1 {
        return Err(stop("PIX1 derivative view class"));
    }
    let sample_grad = match (i.name(), i.op().opcode) {
        ("IMAGE_SAMPLE", 32) => true,
        ("IMAGE_SAMPLE", 160) => crate::ps5::sample_160(&i.raw),
        _ => false,
    };
    if !gradient || !sample_grad {
        compare::check(i)?;
    }
    let sample = !image_forms::samplerless(i.name());
    let dim = w >> 3 & 7;
    if !matches!(dim, 0..=3 | 5) || (dim != 1 && !matches!(i.op().opcode, 0 | 36 | 39)) {
        return Err(stop("PIX1 image view"));
    }
    let op = u32::from(i.op().opcode);
    let opcode = 0xf000_0000 | ((op & 127) << 18) | (op >> 7);
    if w & !0xf3e != opcode || z >> 26 != 0 {
        return Err(stop("PIX1 image controls"));
    }
    let image = (z >> 16 & 31) * 4;
    let sampler = (z >> 21 & 31) * 4;
    let dst = z >> 8 & 255;
    let end = dst + image_forms::result_words(i);
    if image + 8 > 106 || sampler + 4 > 106 || end > 256 {
        return Err(stop("PIX1 image register span"));
    }
    let mut reads: Vec<_> = (image..image + 8).collect();
    if sample {
        if image < sampler + 4 && sampler < image + 8 {
            return Err(stop("PIX1 descriptor overlap"));
        }
        reads.extend(sampler..sampler + 4);
    }
    Ok((reads, image_forms::decode_pixel_view(i)?.regs, dst..end))
}

fn storage(t: &mut Tx, binding: u32) -> u32 {
    let array = t.m.id();
    inst(&mut t.m.types, op::TYPE_RUNTIME_ARRAY, &[array, t.u32t]);
    t.m.deco(array, DECO_ARRAY_STRIDE, &[4]);
    let block = t.m.t_struct_unique(&[array]);
    t.m.deco(block, DECO_BLOCK, &[]);
    t.m.member_deco(block, 0, DECO_OFFSET, &[0]);
    let var = t.io_var(STORAGE_BUFFER, block, None, None);
    t.m.deco(var, DECO_DESCRIPTOR_SET, &[1]);
    t.m.deco(var, DECO_BINDING, &[binding]);
    var
}

pub(super) fn class(i: &Inst) -> u32 {
    (i.raw[0] >> 3 & 7) | (u32::from(compare::depth(u32::from(i.op().opcode))) << 8)
}

pub(super) fn slot_views(sites: &[Inst], capacity: u32) -> Res<Vec<u32>> {
    let mut classes = Vec::new();
    for i in sites {
        let dim = class(i);
        if !classes.contains(&dim) {
            classes.push(dim);
        }
    }
    if classes.len() > capacity as usize || classes.is_empty() != (capacity == 0) || capacity > 16 {
        return Err(stop("PIX1 view capacity"));
    }
    Ok(classes
        .into_iter()
        .cycle()
        .take(capacity as usize)
        .collect())
}

enum Binding {
    Direct(u32),
    Switch(u32),
}

pub(in crate::lower::tx::structured) struct Table<'a> {
    fault: u32,
    directory: u32,
    bindings: Vec<u32>,
    pub(super) slot_views: Vec<u32>,
    sites: &'a [Inst],
    layout: Option<&'a super::slots::Layout>,
}

impl<'a> Table<'a> {
    /// Sites in final reachable MIMG order. Only dynamic use and word pairs
    /// consume rows. Every binding has exactly one static view class.
    pub(in crate::lower::tx::structured) fn init(
        t: &mut Tx,
        fault: u32,
        capacity: u32,
        sites: &'a [Inst],
    ) -> Res<Self> {
        Self::build(t, fault, capacity, sites, false, None)
    }

    pub(super) fn direct(
        t: &mut Tx,
        fault: u32,
        sites: &'a [Inst],
        layout: &'a super::slots::Layout,
    ) -> Res<Self> {
        Self::build(
            t,
            fault,
            layout.canonical.len() as u32,
            sites,
            false,
            Some(layout),
        )
    }

    fn build(
        t: &mut Tx,
        fault: u32,
        capacity: u32,
        sites: &'a [Inst],
        gradient: bool,
        layout: Option<&'a super::slots::Layout>,
    ) -> Res<Self> {
        let max = if layout.is_some() {
            super::slots::MAX
        } else {
            16
        };
        if sites.is_empty() || sites.len() > u32::MAX as usize || !(1..=max).contains(&capacity) {
            return Err(stop("PIX1 image capacity"));
        }
        if t.plane_image != 0
            || t.sampler_var.is_some()
            || t.kat
            || t.stage != crate::lower::Stage::Pixel
        {
            return Err(stop("PIX1 image layout"));
        }
        for (k, i) in sites.iter().enumerate() {
            operands(i, gradient && k == 0)?;
        }
        let float = t.m.t_f32();
        let slot_views = if let Some(layout) = layout {
            layout
                .canonical
                .iter()
                .map(|&id| class(&sites[id as usize - 1]))
                .collect()
        } else {
            slot_views(sites, capacity)?
        };
        let mut bindings = Vec::new();
        for &dim in &slot_views {
            let i = sites.iter().find(|i| class(i) == dim).unwrap();
            let (_, sampled) = image_forms::decode_pixel_view(i)?.types(t, float);
            bindings.push(image_forms::bind(t, sampled));
        }
        let directory = storage(t, 7);
        t.m.deco(directory, 24, &[]);
        let words = t.m.emit(op::ARRAY_LENGTH, t.u32t, &[directory, 0]);
        let wrong = t.testk(op::I_NOT_EQUAL, words, WIDTH * capacity);
        reject(t, fault, wrong, DIRECTORY);
        let table = Self {
            fault,
            directory,
            bindings,
            slot_views,
            sites,
            layout,
        };
        guard(t, fault, |t| {
            for slot in 0..capacity {
                if let Some(layout) = layout {
                    for (index, expected) in
                        [layout.canonical[slot as usize], 1].into_iter().enumerate()
                    {
                        let at = t.cu(slot * WIDTH + index as u32);
                        let actual = t.ps5_table_word(directory, at);
                        let bad = t.testk(op::I_NOT_EQUAL, actual, expected);
                        reject(t, fault, bad, DIRECTORY);
                    }
                    continue;
                }
                let [id, valid, rest @ ..] = table.row(t, slot);
                let mut union = id;
                for word in rest {
                    union = t.op(op::BITWISE_OR, union, word);
                }
                let dim = table.slot_views[slot as usize];
                for (index, i) in sites.iter().enumerate() {
                    if class(i) != dim {
                        let crossed = t.testk(op::I_EQUAL, id, index as u32 + 1);
                        reject(t, fault, crossed, DIRECTORY);
                    }
                }
                let inactive = t.testk(op::I_EQUAL, valid, 0);
                let dirty = t.nz(union);
                let padding = t.and_b(inactive, dirty);
                let zero = t.testk(op::I_EQUAL, id, 0);
                let high = t.testk(op::U_GREATER_THAN, id, sites.len() as u32);
                let outside = t.or_b(zero, high);
                let active = t.nz(valid);
                let invalid = t.and_b(active, outside);
                let reserved = t.testk(op::U_GREATER_THAN, valid, 1);
                let malformed = t.or_b(invalid, reserved);
                let bad = t.or_b(malformed, padding);
                reject(t, fault, bad, DIRECTORY);
            }
            Ok(())
        })?;
        Ok(table)
    }

    fn row(&self, t: &mut Tx, slot: u32) -> [u32; WIDTH as usize] {
        std::array::from_fn(|k| {
            let at = t.cu(slot * WIDTH + k as u32);
            t.ps5_table_word(self.directory, at)
        })
    }

    fn lookup(&self, t: &mut Tx, use_id: u32, words: [u32; 12], fetch: bool) -> u32 {
        let mut images = t.cu(0);
        let mut samplers = t.cu(0);
        for slot in 0..self.bindings.len() as u32 {
            let [id, valid, key @ ..] = self.row(t, slot);
            let same = t.testk(op::I_EQUAL, id, use_id);
            let active = t.testk(op::I_EQUAL, valid, 1);
            let mut image = t.and_b(same, active);
            let mut sampler = image;
            for (k, (word, expected)) in words.into_iter().zip(key).enumerate() {
                let equal = t.test(op::I_EQUAL, word, expected);
                if k < 8 {
                    image = t.and_b(image, equal);
                } else {
                    sampler = t.and_b(sampler, equal);
                }
            }
            if fetch {
                let missing = t.not_b(sampler);
                let dirty = t.and_b(same, missing);
                reject(t, self.fault, dirty, DIRECTORY);
            }
            let image_bit = t.selk(image, 1 << slot, 0);
            let sampler_bit = t.selk(sampler, 1 << slot, 0);
            images = t.op(op::BITWISE_OR, images, image_bit);
            samplers = t.op(op::BITWISE_OR, samplers, sampler_bit);
        }
        for (mask, reason) in [(images, IMAGE), (samplers, SAMPLER)] {
            let miss = t.testk(op::I_EQUAL, mask, 0);
            reject(t, self.fault, miss, reason);
        }
        let pair = t.op(op::BITWISE_AND, images, samplers);
        let lower = t.opk(op::I_SUB, pair, 1);
        let other = t.op(op::BITWISE_AND, pair, lower);
        let many = t.nz(other);
        let none = t.testk(op::I_EQUAL, pair, 0);
        let bad = t.or_b(many, none);
        reject(t, self.fault, bad, PAIR);
        pair
    }

    /// Inside the original issue predicate only. No operation requiring a
    /// derivative can pass access: the switch need not be quad-uniform.
    pub(in crate::lower::tx::structured) fn emit(
        &self,
        t: &mut Tx,
        lane: u32,
        use_id: u32,
    ) -> Res<()> {
        let i = use_id
            .checked_sub(1)
            .and_then(|k| self.sites.get(k as usize))
            .ok_or_else(|| stop("PIX1 image use"))?;
        if t.sampler_var.is_some() {
            return Err(stop("PIX1 sampler binding"));
        }
        let (regs, coords, _) = access(i)?;
        let form = image_forms::decode_pixel_view(i)?;
        guard(t, self.fault, |t| {
            let mut words = [t.cu(0); 12];
            for (word, r) in words.iter_mut().zip(regs) {
                *word = t.sreg(r);
            }
            let fetch = image_forms::samplerless(i.name());
            let direct = self.layout.map(|layout| layout.slots[use_id as usize - 1]);
            let pair = if let Some(slot) = direct {
                let [_, _, key @ ..] = self.row(t, slot);
                for (index, (word, expected)) in words.into_iter().zip(key).enumerate() {
                    let mismatch = t.test(op::I_NOT_EQUAL, word, expected);
                    let reason = if index < 8 { IMAGE } else { SAMPLER };
                    reject(t, self.fault, mismatch, reason);
                }
                Binding::Direct(self.bindings[slot as usize])
            } else {
                Binding::Switch(self.lookup(t, use_id, words, fetch))
            };
            views::domain(t, self.fault, words, fetch, class(i));
            let level = matches!(i.name(), "IMAGE_LOAD_MIP" | "IMAGE_GET_RESINFO");
            if level {
                let reg = coords.last().ok_or_else(|| stop("PIX1 missing mip"))?;
                let mip = t.vreg(*reg, lane);
                let bad = t.nz(mip);
                reject(t, self.fault, bad, DOMAIN);
            }
            if !fetch {
                for &reg in &coords {
                    let bits = t.vreg(reg, lane);
                    let exp = t.opk(op::BITWISE_AND, bits, 0x7f80_0000);
                    let bad = t.testk(op::I_EQUAL, exp, 0x7f80_0000);
                    reject(t, self.fault, bad, DOMAIN);
                }
            }
            if class(i) == 3 {
                let face = t.vreg(coords[2], lane);
                views::face(t, self.fault, face, words[4]);
            }
            self.dispatch(t, pair, class(i), |t, float, _| {
                if level {
                    image_forms::guarded_fetch(t, i, &form, float, lane)
                } else {
                    image_forms::emit_lane(t, i, None, &form, float, lane)
                }
            })
        })
    }

    fn dispatch(
        &self,
        t: &mut Tx,
        pair: Binding,
        view: u32,
        mut sample: impl FnMut(&mut Tx, u32, u32) -> Res<()>,
    ) -> Res<()> {
        guard(t, self.fault, |t| {
            let float = t.m.t_f32();
            let pair = match pair {
                Binding::Direct(var) => {
                    t.sampler_var = Some(var);
                    let result = sample(t, float, var);
                    t.sampler_var = None;
                    return result;
                }
                Binding::Switch(mask) => mask,
            };
            let done = t.m.id();
            let mut switch = vec![pair, done];
            let labels: Vec<_> = (0..self.bindings.len())
                .filter(|&k| self.slot_views[k] == view)
                .map(|k| {
                    let label = t.m.id();
                    switch.extend([1 << k, label]);
                    (label, self.bindings[k])
                })
                .collect();
            t.m.emit_void(op::SELECTION_MERGE, &[done, 0]);
            t.m.emit_void(op::SWITCH, &switch);
            for (label, var) in labels {
                t.m.emit_void(op::LABEL, &[label]);
                t.sampler_var = Some(var);
                let result = sample(t, float, var);
                t.sampler_var = None;
                result?;
                t.m.emit_void(op::BRANCH, &[done]);
            }
            t.m.emit_void(op::LABEL, &[done]);
            Ok(())
        })
    }
}
