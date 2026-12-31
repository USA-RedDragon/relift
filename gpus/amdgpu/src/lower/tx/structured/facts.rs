use super::live::Memory;
use super::live::exits::{Action, Exits};
use super::{Flow, Graph, MaskWidth, Options, Res, stop};
use crate::Inst;
use crate::lower::{Register, RegisterAccess};
use crate::regions::Plan;
use std::collections::BTreeSet;

pub(super) mod branch;
mod depth;
pub(super) mod firstlane;
mod forkcover;
use depth::Depth;
pub(super) mod pixmath;
mod pixsmem;
mod sdwa;

pub(super) fn screen(graph: &Graph, checked: bool) -> Res<()> {
    for node in &graph.nodes {
        let i = &node.inst;
        let name = i.name();
        if name.contains("READFIRSTLANE") && !(checked && name == firstlane::NAME) {
            return Err(stop("first lane partition unproved"));
        }
        if name.contains("STORE")
            || name.contains("ATOMIC")
            || name.starts_with("DS_") && !(checked && super::readcheck::spill::addtid(i))
        {
            return Err(stop("memory effects unproved"));
        }
        if i.encoding().name.contains("DPP") || name.starts_with("IMAGE_") {
            return Err(stop("image or derivative control unproved"));
        }
        if !checked
            && (matches!(name, "S_QUADMASK_B32" | "S_QUADMASK_B64")
                || name == "EXP" && i.field("TGT") == Some(9))
        {
            return Err(stop("discard coverage unproved"));
        }
    }
    Ok(())
}

#[derive(Clone, Copy, PartialEq, Eq)]
struct Facts {
    live: bool,
    retired: bool,
    scalar: u128,
    pending: u128,
    vm: super::waits::Vm,
    masks: u128,
    votes: branch::Votes,
    coverage: u128,
    vector: [bool; 256],
    equal: firstlane::Equal,
    addr: u32,
    packed: [bool; 256],
    depth: [Depth; 256],
    first: [Option<(u16, u8)>; 256],
    halves: [u8; 256],
    center: Option<[bool; 2]>,
    launch_primitive: bool,
    primitive: bool,
    full: bool,
    whole: bool,
    scc: bool,
    exported: bool,
}

impl Facts {
    fn join(mut self, other: Self) -> Res<Self> {
        if self.exported != other.exported {
            return Err(stop("incompatible export paths"));
        }
        if self.whole != other.whole {
            return Err(stop("checked WQM join"));
        }
        self.retired |= other.retired;
        self.pending |= other.pending;
        self.vm.join(other.vm);
        self.scalar &= other.scalar;
        self.masks &= other.masks;
        self.votes.meet(other.votes);
        for (a, b) in self.equal.0.iter_mut().zip(other.equal.0) {
            *a &= b;
        }
        self.coverage &= other.coverage;
        self.scc &= other.scc;
        self.full &= other.full;
        self.launch_primitive &= other.launch_primitive;
        self.primitive &= other.primitive;
        if let (Some(left), Some(right)) = (&mut self.center, other.center) {
            left[0] &= right[0];
            left[1] &= right[1];
        }
        for (a, b) in self.first.iter_mut().zip(other.first) {
            if *a != b {
                *a = None;
            }
        }
        for (a, b) in self.halves.iter_mut().zip(other.halves) {
            *a &= b;
        }
        for (a, b) in self.vector.iter_mut().zip(other.vector) {
            *a &= b;
        }
        for (a, b) in self.depth.iter_mut().zip(other.depth) {
            *a = a.join(b);
        }
        for (a, b) in self.packed.iter_mut().zip(other.packed) {
            *a &= b;
        }
        Ok(self)
    }

    fn source(&self, src: u32) -> Res<()> {
        if src < 108 && self.pending & (1 << src) != 0 {
            return Err(stop("scalar needs LGKM completion before read"));
        }
        let defined = match src {
            0..=107 => self.scalar & (1 << src) != 0,
            128..=208 | 240..=248 | 255 => true,
            256..=511 => {
                self.vm.check(src as usize - 256)?;
                self.vector[src as usize - 256]
            }
            _ => false,
        };
        if !defined {
            return Err(stop(super::SampledInputs::unknown(
                self.addr,
                src.wrapping_sub(256),
                "undefined or wave-dependent operand",
            )));
        }
        Ok(())
    }

    /// The projected entry save may end user-word lifetimes. Kill every
    /// scalar bit in the mask here: source() then rejects reads as data,
    /// including SMEM roots and offsets, on either arm or the next turn.
    /// Never straddle the independent launch-primitive word.
    fn copy_mask(&mut self, d: u32, s: u32, options: &Options, projected: bool) -> Res<()> {
        let width = MaskWidth::from_wide(options.wave64);
        let user_save = projected
            && s == 126
            && self.full
            && options.combined_sampler
            && (width.bits << d) >> options.user_sgprs == 0;
        if d < options.user_sgprs && !user_save
            || d == options.user_sgprs && !options.combined_sampler
            || self.pending & (width.bits << d) != 0
            || d != 126 && !width.valid(d)
            || s != 126 && !width.valid(s)
            || s != 126 && self.masks & (1 << s) == 0
        {
            return Err(stop("undefined saved mask"));
        }
        let full = if s == 126 {
            self.full
        } else {
            self.coverage & (1 << s) != 0
        };
        if d == 126 {
            if !full {
                return Err(stop("EXEC restore lacks entry coverage"));
            }
            self.full = true;
        } else {
            self.launch_primitive &= d != options.user_sgprs;
            self.scalar &= !(width.bits << d);
            self.masks |= 1 << d;
            self.coverage = (self.coverage & !(1 << d)) | (u128::from(full) << d);
        }
        Ok(())
    }

    fn write_vector(&mut self, dst: usize, options: &Options) -> Res<()> {
        self.vm.check(dst)?;
        if (self.live || !options.combined_sampler && options.ps_input_addr == 2) && dst < 2 {
            let Some(center) = &mut self.center else {
                return Err(stop("center I/J overwritten"));
            };
            center[dst] = false;
        }
        self.equal.set(dst, false);
        self.first[dst] = None;
        self.halves[dst] = 0;
        self.packed[dst] = false;
        self.depth[dst] = Depth::UNKNOWN;
        self.vector[dst] |= self.full;
        Ok(())
    }

    fn issue(&mut self, i: &Inst, options: &Options) -> Res<()> {
        let (dst, words) = super::Tx::pixel_snapshot_span(i)?;
        if i.field("SDATA") != Some(dst)
            || !i
                .op()
                .operands
                .iter()
                .any(|o| o.output && o.field == Some("SDATA") && u32::from(o.bits) == words * 32)
        {
            return Err(stop("scalar result effect"));
        }
        let base = (i.raw[0] & 63) * 2;
        let root = if i.name().starts_with("S_BUFFER_") {
            4
        } else {
            2
        };
        for r in base..base + root {
            self.source(r)?;
        }
        let index = i.raw[1] >> 25;
        if index != 125 {
            self.source(index)?;
        }
        let written = ((1 << words) - 1) << dst;
        if written & self.pending != 0 {
            return Err(stop("pending scalar overwrite"));
        }
        self.pending |= written;
        if written & (MaskWidth::from_wide(options.wave64).bits << 106) != 0 {
            self.votes.set(106, false);
        }
        self.define_scalar(written, options)
    }

    /// Only user words, frozen loads and scalar expressions of proved inputs
    /// carry scalar provenance. At a join (including the latch) each survivor
    /// must have it. Retirement permits only vector packing after rejoining.
    /// The launch word and the copy in M0 have independent lifetimes.
    fn define_scalar(&mut self, written: u128, options: &Options) -> Res<()> {
        if options.ps_input_addr != 0 && written & (1 << options.user_sgprs) != 0 {
            if !options.combined_sampler && !self.live {
                return Err(stop("primitive scalar overwrite"));
            }
            self.launch_primitive = false;
        }
        self.scalar |= written;
        let pairs = MaskWidth::from_wide(options.wave64).clobbered(written);
        self.masks &= !pairs;
        self.coverage &= !pairs;
        Ok(())
    }

    /// A scalar issue has a real representative on every path here: the
    /// only selectable edges depend on ready uniform scalar expressions,
    /// no helper affects a real value, and no quiet exit has been crossed.
    fn live_read(&mut self, i: &Inst, options: &Options, row: &RegisterAccess) -> Res<()> {
        if self.exported {
            return Err(stop("PIX1 read after DONE"));
        }
        if i.encoding().name == "ENC_SMEM" {
            return self.live_smem(i, options, row);
        }
        for &src in &row.read {
            match src {
                Register::Scalar(126 | 127) => (),
                Register::Scalar(r @ 0..=105) => self.source(r)?,
                Register::Vector(v @ 0..=255) => self.source(256 + v)?,
                _ => return Err(stop("PIX1 invalid read operand")),
            }
        }
        if !row.read.contains(&Register::Scalar(126)) || !self.full {
            return Err(stop("PIX1 vector issue"));
        }
        let Some(&Register::Vector(start)) = row.write.first() else {
            return Err(stop("PIX1 vector result"));
        };
        let end = start + row.write.len() as u32;
        if end > 256
            || !row
                .write
                .iter()
                .copied()
                .eq((start..end).map(Register::Vector))
        {
            return Err(stop("PIX1 vector span"));
        }
        for v in start..end {
            self.write_vector(v as usize, options)?;
        }
        self.vm.issue(start..end);
        Ok(())
    }

    fn live_step(&mut self, i: &Inst, options: &Options, action: Action) -> Res<()> {
        let width = MaskWidth::from_wide(options.wave64);
        match action {
            Action::Quiet => return Err(stop("PIX1 reachable quiet tail")),
            Action::Exit(reg) => {
                if self.pending != 0 || self.vm != super::waits::Vm::EMPTY {
                    return Err(stop("PIX1 pending quiet exit"));
                }
                if reg != 126 && self.coverage & (1 << reg) == 0 {
                    return Err(stop("PIX1 exit mask"));
                }
                self.retired = true;
                return Ok(());
            }
            Action::Fixed(_) => {
                if i.name().starts_with("S_CBRANCH_VCC") && self.masks & (1 << 106) == 0 {
                    return Err(stop("PIX1 undefined vote"));
                }
                return Ok(());
            }
            Action::Save(d) | Action::Narrow(d) => {
                let written = width.bits << d;
                if self.pending & written != 0 || !self.full {
                    return Err(stop("PIX1 mask save overlap"));
                }
                if matches!(action, Action::Narrow(_)) {
                    if self.masks & (1 << 106) == 0 {
                        return Err(stop("PIX1 temporary predicate"));
                    }
                    self.full = false;
                }
                self.scc &= i.name() == width.mov;
                self.launch_primitive &= written & (1 << options.user_sgprs) == 0;
                self.scalar &= !written;
                self.masks |= 1 << d;
                self.coverage |= 1 << d;
                return Ok(());
            }
            Action::Whole => {
                let r = i.raw[0] & 255;
                if r != 126 && self.coverage & (1 << r) == 0 {
                    return Err(stop("PIX1 WQM mask"));
                }
                self.scc = false;
                self.whole = true;
                return Ok(());
            }
            Action::Reduce { dst, live, remove } => {
                if self.masks & (1 << remove) == 0 {
                    return Err(stop("PIX1 reduction mask"));
                }
                if live == 126 {
                    let written = width.bits << dst;
                    if self.pending & written != 0 || !self.full || self.whole || self.retired {
                        return Err(stop("PIX1 entry reduction overlap or phase"));
                    }
                    self.launch_primitive &= written & (1 << options.user_sgprs) == 0;
                    self.scalar &= !written;
                    self.masks |= 1 << dst;
                    self.coverage |= 1 << dst;
                } else if self.coverage & (1 << live) == 0 {
                    return Err(stop("PIX1 reduction mask"));
                }
                self.scc = false;
                if dst == 126 {
                    self.whole = false;
                }
                return Ok(());
            }
            Action::Restore(r) => {
                if self.coverage & (1 << r) == 0 {
                    return Err(stop("PIX1 restore provenance"));
                }
                if self.full {
                    self.whole = false;
                }
                self.full = true;
                return Ok(());
            }
            Action::Select | Action::Ordinary => (),
        }
        if self.exported && i.name() != "S_ENDPGM" {
            return Err(stop("PIX1 instruction after DONE"));
        }
        match i.name() {
            "S_WAITCNT" => {
                self.vm.wait(i);
                if i.raw[0] & 0x3f00 == 0 {
                    self.pending = 0;
                }
                return Ok(());
            }
            "S_ENDPGM" if self.vm != super::waits::Vm::EMPTY => {
                return Err(stop("PIX1 pending VM at exit"));
            }
            "S_ENDPGM" | "S_NOP" | "EXP" | "V_INTERP_P1_F32" | "V_INTERP_P2_F32" | "S_BRANCH"
            | "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" | "V_INTERP_MOV_F32" | "V_INTERP_P1LL_F16"
            | "V_INTERP_P2_F16" => (),
            "S_MOV_B32" if crate::lower::pixel_primitive_mask_move(i, options.user_sgprs) => (),
            name if name.starts_with("S_") => {
                let data =
                    super::scalar::decode(i).ok_or_else(|| stop(&format!("PIX1 scalar {name}")))?;
                if data.writes >> 106 != 0 {
                    return Err(stop("PIX1 scalar special destination"));
                }
            }
            name if name.starts_with("V_")
                && !name.contains("LANE")
                && !name.starts_with("V_CMPX_")
                && !name.starts_with("V_INTERP_")
                && !super::dpp::present(i) =>
            {
                if self.arithmetic(i, options)? {
                    return Ok(());
                }
            }
            name => return Err(stop(&format!("PIX1 unsupported {name}"))),
        }
        self.step(i, options, false, false, false)
    }

    fn step(
        &mut self,
        i: &Inst,
        options: &Options,
        frozen: bool,
        projected: bool,
        checked: bool,
    ) -> Res<()> {
        let name = i.name();
        let w = i.raw[0];
        let d = w >> 16 & 127;
        if self.exported && !checked && name != "S_ENDPGM" {
            return Err(stop("instruction after DONE"));
        }
        let width = MaskWidth::from_wide(options.wave64);
        if options.combined_sampler && name == width.andn2 && self.coverage & (1 << d) != 0 {
            let predicate = w >> 8 & 255;
            if w & 255 != d || !width.valid(predicate) || self.masks & (1 << predicate) == 0 {
                return Err(stop("image discard requires defined predicate"));
            }
            self.scc = false;
            return Ok(());
        }
        if options.combined_sampler && matches!(name, "S_QUADMASK_B32" | "S_QUADMASK_B64") {
            let written = width.bits << d;
            if written & (self.pending | (1 << options.user_sgprs)) != 0 {
                return Err(stop("image packed mask overlaps pending or primitive"));
            }
            self.scalar &= !written;
            self.masks &= !width.clobbered(written);
            self.coverage &= !width.clobbered(written);
            self.scc = false;
            return Ok(());
        }
        if checked {
            use super::readcheck::coverage::{Effect, effect};
            use super::readcheck::spill;
            if w == spill::ZERO_M0 {
                return Ok(());
            }
            if spill::addtid(i) || spill::width(i).is_some() {
                if !self.full || self.whole {
                    return Err(stop("checked private memory coverage"));
                }
                let z = i.raw[1];
                let dst = z >> 24;
                if let Some(words) = spill::width(i) {
                    let addr = z & 255;
                    self.source(256 + addr)?;
                    let base = z >> 16 & 127;
                    if matches!(base, 125 | 127) {
                        self.source(257 + addr)?;
                    } else {
                        self.source(base)?;
                        self.source(base + 1)?;
                    }
                    for r in dst..dst + words {
                        self.write_vector(r as usize, options)?;
                    }
                    self.vm.issue(dst..dst + words);
                    return Ok(());
                }
                return if i.name() == "DS_WRITE_ADDTID_B32" {
                    self.source(256 + (z >> 8 & 255))
                } else {
                    self.write_vector(dst as usize, options)
                };
            }
            match effect(i) {
                Some(Effect::Save(dst)) => {
                    if self.whole {
                        return Err(stop("checked EXEC save inside WQM"));
                    }
                    return self.copy_mask(dst, 126, options, false);
                }
                Some(Effect::Restore(src)) => {
                    self.whole = false;
                    return self.copy_mask(126, src, options, false);
                }
                Some(Effect::Whole) => {
                    self.whole = true;
                    self.scc = true;
                    return Ok(());
                }
                Some(Effect::Identity) => return Ok(()),
                None if name == "EXP" && self.whole => return Err(stop("checked WQM export")),
                None => (),
            }
        }
        if (options.combined_sampler || checked || self.live)
            && let Some(data) = super::scalar::decode(i)
        {
            if data.needs_scc && !self.scc {
                return Err(stop(if checked {
                    "checked undefined SCC"
                } else {
                    "image undefined SCC"
                }));
            }
            for r in data.reads {
                self.source(r)?;
            }
            let written = data.writes;
            if written >> 108 != 0 || written & self.pending != 0 {
                return Err(stop(if checked {
                    "checked scalar destination or pending"
                } else {
                    "image scalar destination or pending"
                }));
            }
            self.scc |= data.sets_scc;
            return self.define_scalar(written, options);
        }
        if (options.combined_sampler || self.live)
            && let Some(effect) = super::predicates::decode(i, width)?
        {
            use super::predicates::Output;
            use crate::lower::valu::sampled_sdwa_alias;
            for (index, word) in effect.words.iter().copied().enumerate() {
                if (256..=511).contains(&word) && !self.vector[(word - 256) as usize] {
                    let v = (word - 256) as usize;
                    let required = super::half::required(i, index);
                    if self.halves[v] & required == required {
                        self.vm.check(v)?;
                        continue;
                    }
                }
                self.source(word)?;
                if options.wave64
                    && let Output::Mask(r) = effect.output
                    && (word == r || word == r + 1)
                    && !crate::lower::valu::sampled_compare_alias(i, r, &effect.words)
                    && let Err(reason) = sampled_sdwa_alias(i, r, options.wave64)
                {
                    return Err(stop(&format!(
                        "Wave64 predicate aliases scalar input: unmeasured form: {reason}"
                    )));
                }
            }
            if effect.mask.is_some_and(|r| self.masks & (1 << r) == 0) {
                return Err(stop("image undefined predicate"));
            }
            return match effect.output {
                Output::Vector(v) => {
                    let depth = self.depth_result(i, &effect.words, options);
                    self.write_vector(v as usize, options)?;
                    self.depth[v as usize] = depth;
                    self.packed[v as usize] = name == "V_CVT_PKRTZ_F16_F32";
                    Ok(())
                }
                Output::Mask(r) => {
                    let written = width.bits << r;
                    if self.pending & written != 0 {
                        return Err(stop("image predicate overlaps pending load"));
                    }
                    self.launch_primitive &= written & (1 << options.user_sgprs) == 0;
                    self.scalar &= !written;
                    self.masks |= 1 << r;
                    self.coverage &= !(1 << r);
                    Ok(())
                }
                Output::Exec => {
                    self.full = false;
                    Ok(())
                }
            };
        }
        if (options.combined_sampler || self.live)
            && let Some((dst, sources)) = super::images::arithmetic(i)
        {
            for source in sources {
                self.source(source)?;
            }
            return self.write_vector(dst as usize, options);
        }
        if i.encoding().name.contains("SDWA") {
            return self.sdwa(i, options);
        }
        match name {
            n if options.combined_sampler && n == width.wqm => self.scc = false,
            n if options.combined_sampler && n == width.saveexec => {
                self.scc = false;
                self.copy_mask(d, 126, options, false)?;
                if w & 255 == 106 {
                    if self.masks & (1 << 106) == 0 {
                        return Err(stop("undefined SAVEEXEC VCC"));
                    }
                    self.full = false;
                }
            }
            _ if checked && super::readcheck::buffers::vector(i) => {
                let load = super::readcheck::buffers::decode(i)?;
                for r in load.root..load.root + 4 {
                    self.source(r)?;
                }
                self.source(load.scalar)?;
                for r in load.address {
                    self.source(256 + r)?;
                }
                for r in load.dst..load.dst + load.words {
                    self.write_vector(r as usize, options)?;
                }
                self.vm.issue(load.dst..load.dst + load.words);
            }
            n if options.combined_sampler && super::image_forms::sampled(n) => {
                let z = i.raw[1];
                let sampler = if super::image_forms::samplerless(n) {
                    0
                } else {
                    4
                };
                for (base, words) in [((z >> 16 & 31) * 4, 8), ((z >> 21 & 31) * 4, sampler)] {
                    for r in base..base + words {
                        self.source(r)?;
                    }
                }
                for r in super::images::coordinates(i)? {
                    self.source(256 + r)?;
                }
                let result = super::waits::result(i)?;
                for r in result.clone() {
                    self.write_vector(r as usize, options)?;
                    if self.full
                        && z >> 31 == 0
                        && !matches!(n, "IMAGE_GET_LOD" | "IMAGE_GET_RESINFO")
                    {
                        self.depth[r as usize] = Depth::SAMPLE;
                    }
                }
                self.vm.issue(result);
            }
            "S_ENDPGM" if self.pending != 0 => return Err(stop("pending scalar at exit")),
            "S_ENDPGM" if self.exported => (),
            _ if frozen && i.encoding().name == "ENC_SMEM" => self.issue(i, options)?,
            "S_WAITCNT" if frozen => {
                self.vm.wait(i);
                if w & 0x3f00 == 0 {
                    self.pending = 0;
                }
            }
            "S_ENDPGM" => return Err(stop("missing export")),
            "S_NOP" | "S_INST_PREFETCH" | "S_BRANCH" | "S_CBRANCH_EXECZ" => (),
            "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" if self.scc => (),
            "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => return Err(stop("undefined SCC")),
            "S_MOV_B32" if w == 0xbefc0300 | options.user_sgprs => {
                if frozen && options.ps_input_addr == 0 {
                    return Err(stop("missing primitive input"));
                }
                if !self.launch_primitive {
                    return Err(stop("primitive scalar overwrite before M0 copy"));
                }
                self.primitive = true;
            }
            "V_INTERP_P1LL_F16" | "V_INTERP_P1LV_F16" | "V_INTERP_P2_F16"
                if options.combined_sampler || self.live =>
            {
                if self.live
                    && self
                        .center
                        .is_none_or(|ij| !ij[usize::from(name == "V_INTERP_P2_F16")])
                {
                    return Err(stop("PIX1 packed I/J overwritten"));
                }
                let z = i.raw[1];
                let dst = (w & 255) as usize;
                self.vm.check((z >> 9 & 255) as usize)?;
                let key = (
                    512 | (z & 511) as u16,
                    super::SampledInputs::pair(self.addr, i)
                        .ok_or_else(|| stop("FP16 interpolation I/J"))?,
                );
                if !self.primitive || !self.full {
                    return Err(stop("FP16 interpolation M0 or execution mask"));
                }
                let src = z >> 18 & 511;
                if name == "V_INTERP_P2_F16" {
                    self.vm.check((src - 256) as usize)?;
                    if self.first[(src - 256) as usize] != Some(key) {
                        return Err(stop(
                            "FP16 P2 needs matching P1 attribute, channel, half and I/J",
                        ));
                    }
                    let old = if self.vector[dst] || self.first[dst].is_some_and(|(a, _)| a >= 512)
                    {
                        3
                    } else {
                        self.halves[dst]
                    };
                    self.write_vector(dst, options)?;
                    self.halves[dst] = old | (1 << (w >> 14 & 1));
                    self.vector[dst] = self.halves[dst] == 3;
                } else {
                    if name == "V_INTERP_P1LV_F16" {
                        self.source(src)?;
                    }
                    self.write_vector(dst, options)?;
                    self.first[dst] = Some(key);
                    self.vector[dst] = false;
                }
            }
            "V_INTERP_MOV_F32" if options.combined_sampler || self.live => {
                let dst = (w >> 18 & 255) as usize;
                if !self.primitive || !self.full || !matches!(i.field("VSRC"), Some(0..=2)) {
                    return Err(stop("flat P0 primitive or destination"));
                }
                self.write_vector(dst, options)?;
            }
            "V_INTERP_P1_F32" | "V_INTERP_P2_F32" => {
                let dst = (w >> 18 & 255) as usize;
                self.vm.check((w & 255) as usize)?;
                self.vm.check(dst)?;
                let attr = u16::from((w >> 8) as u8);
                let first = name == "V_INTERP_P1_F32";
                let pair = super::SampledInputs::pair(self.addr, i)
                    .ok_or_else(|| stop("packed interpolation I/J"))?;
                if !(self.addr == 2
                    || (options.combined_sampler || self.live)
                        && super::SampledInputs::valid(self.addr))
                    || !self.primitive
                    || !self.full
                    || !self.live
                        && !options.combined_sampler
                        && (dst == 1 || dst == 0 && self.center.is_none())
                    || self.center.is_some_and(|live| !live[usize::from(!first)])
                    || !self.live && !options.combined_sampler && attr >= 4
                    || i.encoding().name != "ENC_VINTRP"
                {
                    return Err(stop(if options.combined_sampler {
                        "requires full center interpolation"
                    } else {
                        "requires full center PARAM0 interpolation"
                    }));
                }
                if first {
                    if (dst == 0 || self.live && dst == 1)
                        && let Some(center) = &mut self.center
                    {
                        center[dst] = false;
                    }
                    self.halves[dst] = 0;
                    self.equal.set(dst, false);
                    self.first[dst] = Some((attr, pair));
                    self.vector[dst] = false;
                    self.packed[dst] = false;
                    self.depth[dst] = Depth::UNKNOWN;
                } else if self.first[dst] == Some((attr, pair)) {
                    self.write_vector(dst, options)?;
                } else {
                    return Err(stop("unmatched interpolation"));
                }
            }
            n if n == width.mov
                && (options.wave64 || options.combined_sampler && (d == 126 || w & 255 == 126)) =>
            {
                self.copy_mask(d, w & 255, options, projected)?;
            }
            "S_MOV_B32" | "S_ADD_U32" | "S_SUB_U32" | "S_ADD_I32" | "S_SUB_I32" => {
                if d > 105
                    || d == options.user_sgprs
                    || !frozen && self.center.is_none() && d < options.user_sgprs
                    || self.pending & (1 << d) != 0
                {
                    return Err(stop("scalar destination"));
                }
                self.source(w & 255)?;
                if name != "S_MOV_B32" {
                    self.source(w >> 8 & 255)?;
                    self.scc = true;
                }
                self.scalar |= 1 << d;
                let invalid = width.clobbered(1 << d);
                self.masks &= !invalid;
                self.coverage &= !invalid;
            }
            n if n.starts_with("S_CMP_") && (n.ends_with("_U32") || n.ends_with("_I32")) => {
                self.source(w & 255)?;
                self.source(w >> 8 & 255)?;
                self.scc = true;
            }
            "V_CMPX_GT_F32" | "V_CMPX_LT_F32" | "V_CMP_GT_F32" | "V_CMP_LT_F32"
                if i.encoding().name == "ENC_VOPC" =>
            {
                self.source(w & 511)?;
                self.source(256 + (w >> 9 & 255))?;
                if name.starts_with("V_CMPX_") {
                    self.full = false;
                } else {
                    self.masks |= 1 << 106;
                    self.coverage &= !(1 << 106);
                }
            }
            "V_MOV_B32" if matches!(i.encoding().name, "ENC_VOP1" | "VOP1_INST_LITERAL") => {
                self.source(w & 511)?;
                let equal = checked && self.equal_copy(w & 511);
                let bounded = self.depth_source(i, w & 511);
                let dst = (w >> 17 & 255) as usize;
                self.write_vector(dst, options)?;
                self.equal.set(dst, equal);
                if self.full {
                    self.depth[dst] = bounded;
                }
            }
            "V_ADD_F32" | "V_SUB_F32" | "V_SUBREV_F32" | "V_MUL_F32" | "V_MIN_F32"
            | "V_MAX_F32" | "V_CNDMASK_B32"
                if i.encoding().name == "ENC_VOP2" =>
            {
                self.source(w & 511)?;
                self.source(256 + (w >> 9 & 255))?;
                if name == "V_CNDMASK_B32" && self.masks & (1 << 106) == 0 {
                    return Err(stop("undefined VCC"));
                }
                let equal = checked
                    && name == "V_CNDMASK_B32"
                    && self.mask_input(106) == Some(true)
                    && self.equal_copy(w & 511)
                    && self.equal_copy(256 + (w >> 9 & 255));
                let depth = self.depth_result(i, &[w & 511, 256 + (w >> 9 & 255)], options);
                let dst = (w >> 17 & 255) as usize;
                self.write_vector(dst, options)?;
                self.equal.set(dst, equal);
                self.depth[dst] = depth;
            }
            "V_CVT_PKRTZ_F16_F32"
                if (frozen || self.live)
                    && (options.color_format == 4
                        || (options.combined_sampler || checked)
                            && super::exports::packed(options.color_format))
                    && self.full
                    && i.encoding().name == "ENC_VOP3"
                    && w & 0xff00 == 0
                    && matches!(i.raw[1] >> 18, 0 | 128) =>
            {
                self.source(i.raw[1] & 511)?;
                self.source(i.raw[1] >> 9 & 511)?;
                let dst = (w & 255) as usize;
                self.write_vector(dst, options)?;
                self.packed[dst] = true;
            }
            "V_CVT_PKRTZ_F16_F32"
                if super::exports::packed(options.color_format)
                    && self.full
                    && i.encoding().name == "ENC_VOP2"
                    && w & 256 != 0 =>
            {
                self.source(w & 511)?;
                self.source(256 + (w >> 9 & 255))?;
                let dst = (w >> 17 & 255) as usize;
                self.write_vector(dst, options)?;
                self.packed[dst] = true;
            }
            "EXP"
                if self.full
                    && (checked
                        || self.live
                        || options.combined_sampler
                        || options.color_format > 15
                        || w == 0xf800_1c0f && options.color_format == 4) =>
            {
                let [rg, ba, ..] = i.raw[1].to_le_bytes();
                if i.field("TGT") == Some(8) && !self.depth[usize::from(rg)].bounded() {
                    return Err(stop("unbounded MRTZ depth"));
                }
                if i.field("COMPR") == Some(0) {
                    for (channel, src) in i.raw[1].to_le_bytes().into_iter().enumerate() {
                        if w & (1 << channel) != 0 {
                            self.source(256 + u32::from(src))?;
                        }
                    }
                } else if options.combined_sampler || checked || self.live {
                    for (enable, reg) in [(1, rg), (4, ba)] {
                        if w & enable != 0 {
                            self.source(256 + u32::from(reg))?;
                        }
                    }
                } else {
                    self.vm.check(usize::from(rg))?;
                    if w & 12 != 0 {
                        self.vm.check(usize::from(ba))?;
                    }
                    if !self.packed[usize::from(rg)] || w & 12 != 0 && !self.packed[usize::from(ba)]
                    {
                        return Err(stop("requires defined PKRTZ pairs"));
                    }
                }
                self.exported = i.field("DONE") == Some(1);
            }
            "EXP" if options.color_format == 9 && w == 0xf800_180f && self.full => {
                for v in i.raw[1].to_le_bytes() {
                    self.source(256 + u32::from(v))?;
                }
                self.exported = true;
            }
            "EXP" => return Err(stop("requires full coverage MRT0 DONE VM")),
            _ => return Err(stop(&format!("unproved operation {name}"))),
        }
        Ok(())
    }
}

/// Once a lane leaves through EXECZ it may miss peer iterations only if
/// EXEC cannot grow and the sole exit restores coverage and exports VGPRs
/// directly. No remaining scalar or condition value can reach that export.
fn retirement(graph: &Graph, plan: &Plan, certified_exit: Option<usize>) -> Res<()> {
    let nodes = &graph.nodes;
    for (n, node) in nodes.iter().enumerate() {
        if node.inst.name() != "S_CBRANCH_EXECZ" || certified_exit == Some(n) {
            continue;
        }
        let Flow::Branch { taken, .. } = node.flow else {
            return Err(stop("EXECZ control"));
        };
        let region = plan
            .loops
            .values()
            .filter(|l| l.members.binary_search(&n).is_ok())
            .min_by_key(|l| l.members.len())
            .ok_or_else(|| stop("EXECZ outside loop"))?;
        if region.exits != [taken]
            || region.members.iter().any(|&k| {
                let i = &nodes[k].inst;
                i.name() == "S_MOV_B64" && i.field("SDST") == Some(126)
            })
            || nodes[taken].inst.name() != "S_MOV_B64"
            || nodes[taken].inst.field("SDST") != Some(126)
            || nodes.get(taken + 1).is_none_or(|k| k.inst.name() != "EXP")
            || nodes.get(taken + 2).is_none_or(|k| k.flow != Flow::End)
        {
            return Err(stop("peer work observable after EXECZ"));
        }
    }
    Ok(())
}

pub(super) fn prove_live(
    graph: &Graph,
    plan: &Plan,
    options: &Options,
    exits: &Exits<'_>,
    memory: &Memory,
) -> Res<()> {
    prove_inner(
        graph,
        plan,
        options,
        false,
        true,
        None,
        Mode::Live(exits, memory),
    )
    .map(|_| ())
}

pub(super) fn prove(
    graph: &Graph,
    plan: &Plan,
    options: &Options,
    frozen: bool,
    reuse_center: bool,
    coverage: Option<&super::coverage::Coverage<'_>>,
) -> Res<bool> {
    let mode = Mode::Ordinary;
    prove_inner(graph, plan, options, frozen, reuse_center, coverage, mode)
}

pub(super) fn checked(graph: &Graph, plan: &Plan, options: &Options, math: bool) -> Res<bool> {
    prove_inner(
        graph,
        plan,
        options,
        true,
        false,
        None,
        Mode::Checked { math },
    )
}

pub(super) fn checked_images(
    graph: &Graph,
    plan: &Plan,
    options: &Options,
    coverage: Option<&super::coverage::Coverage<'_>>,
    math: bool,
) -> Res<bool> {
    prove_inner(
        graph,
        plan,
        options,
        true,
        false,
        coverage,
        Mode::Images { math },
    )
}

#[derive(Clone, Copy)]
enum Mode<'a> {
    Live(&'a Exits<'a>, &'a Memory),
    Ordinary,
    Checked { math: bool },
    Images { math: bool },
}

fn prove_inner(
    graph: &Graph,
    plan: &Plan,
    options: &Options,
    frozen: bool,
    reuse_center: bool,
    coverage: Option<&super::coverage::Coverage<'_>>,
    mode: Mode<'_>,
) -> Res<bool> {
    let checked = matches!(mode, Mode::Checked { .. });
    let kill_sibling = matches!(
        mode,
        Mode::Checked { math: false } | Mode::Images { math: false }
    );
    let live = matches!(mode, Mode::Live(..));
    if options.color_format > 15 && !options.combined_sampler && !checked && !live {
        let [body @ .., first, second, end] = graph.nodes.as_slice() else {
            return Err(stop("missing MRT tail"));
        };
        if end.inst.name() != "S_ENDPGM"
            || body.iter().any(|node| {
                matches!(node.inst.name(), "EXP" | "S_ENDPGM")
                    || node.flow.successors().any(|to| to > body.len())
            })
        {
            return Err(stop("requires a single-entry MRT tail"));
        }
        crate::lower::mrt_exports(&[first.inst, second.inst], options.color_format)
            .map_err(|reason| stop(&reason))?;
    }
    if !checked && !live {
        retirement(
            graph,
            plan,
            coverage.and_then(|c| c.retirement).map(|r| r.exit),
        )?;
    }
    let mut incoming = vec![None; graph.nodes.len()];
    let mut vector = [false; 256];
    vector[0] = options.ps_input_addr == 0x100;
    if live || options.combined_sampler || super::SampledInputs::center_xy(options.ps_input_addr) {
        for r in super::SampledInputs::values(options.ps_input_addr) {
            vector[r] = true;
        }
    }
    let mut depth = [Depth::UNKNOWN; 256];
    if let Some(z) = super::SampledInputs::register(options.ps_input_addr, 10) {
        depth[z as usize] = Depth::UNIT;
    }
    incoming[0] = Some(Facts {
        live,
        retired: false,
        depth,
        scalar: (1 << options.user_sgprs) - 1,
        pending: 0,
        vm: super::waits::Vm::EMPTY,
        masks: 0,
        votes: branch::Votes::ENTRY,
        equal: firstlane::Equal([0; 2]),
        coverage: 0,
        vector,
        addr: options.ps_input_addr,
        packed: [false; 256],
        first: [None; 256],
        halves: [0; 256],
        center: reuse_center.then_some([true; 2]),
        launch_primitive: true,
        primitive: false,
        full: true,
        whole: false,
        scc: false,
        exported: false,
    });
    let mut unit_samples = false;
    let mut pending = BTreeSet::from([0]);
    while let Some(n) = pending.pop_first() {
        let node = &graph.nodes[n];
        let mut state = incoming[n].unwrap();
        if let Mode::Live(exits, memory) = mode {
            if let Some(row) = &memory.rows[n] {
                if exits.action(n) != Action::Ordinary {
                    return Err(stop("PIX1 memory control"));
                }
                state.live_read(&node.inst, options, row)?;
            } else {
                state.live_step(&node.inst, options, exits.action(n))?;
            }
        } else if node.inst.name() == "S_XOR_B64" && coverage.is_some_and(|c| c.control.masked[n]) {
            state.scc = false;
        } else if let Some(c) = coverage.filter(|c| c.transition(n)) {
            let dst = node.inst.raw[0] >> 16 & 127;
            let written = c.width.bits << dst;
            if dst < options.user_sgprs || written & state.pending != 0 {
                return Err(stop("cohort overlaps user input or pending load"));
            }
            state.launch_primitive &= dst != options.user_sgprs;
            state.scalar &= !written;
            state.masks &= !c.width.clobbered(written);
            state.scc &= node.inst.name() == c.width.mov;
        } else if let Some(step) = coverage.and_then(|c| c.data[n]) {
            let written = step.writes();
            let invalid = MaskWidth::from_wide(options.wave64).clobbered(written);
            if state.exported
                || !state.full
                || written & (state.pending | (1 << options.user_sgprs)) != 0
            {
                return Err(stop("mask data coverage, pending or primitive"));
            }
            if step.projected() && step.sources.iter().any(|&r| state.masks & (1 << r) == 0) {
                return Err(stop("mask data source no longer a predicate"));
            }
            state.scalar &= !written;
            state.coverage &= !invalid;
            state.masks &= !invalid;
            if step.projected() {
                state.masks |= 1 << step.dst;
            }
            state.scc &= !step.changes_scc;
        } else {
            if checked
                || coverage
                    .and_then(|c| c.checked_vote)
                    .is_some_and(|k| n == k || n + 2 == k)
            {
                state.checked_step(graph, n, options)?;
            } else {
                state.step(
                    &node.inst,
                    options,
                    frozen,
                    coverage.is_some_and(|c| c.projected(n)),
                    false,
                )?;
            }
            if kill_sibling && options.wave64 && node.inst.encoding().name == "ENC_SMEM" {
                let (dst, words) = super::Tx::pixel_snapshot_span(&node.inst)?;
                if dst + words > 106 && words == 1 {
                    state.scalar &= !(1 << (dst ^ 1));
                }
            }
            if node.inst.name() == "EXP" && node.inst.field("TGT") == Some(8) {
                unit_samples |= state.depth[(node.inst.raw[1] & 255) as usize].sample;
            }
        }
        for to in node.flow.successors() {
            if let Mode::Live(exits, _) = mode {
                if let Flow::Branch { taken, fallthrough } = node.flow {
                    let follows = match exits.action(n) {
                        Action::Exit(_) | Action::Fixed(false) => to == fallthrough,
                        Action::Fixed(true) => to == taken,
                        Action::Select => true,
                        _ => return Err(stop("PIX1 branch provenance")),
                    };
                    if !follows {
                        continue;
                    }
                }
                if state.retired && to <= n {
                    return Err(stop("PIX1 loop after retirement"));
                }
            }
            let mut state = state;
            if coverage
                .and_then(|c| c.retirement)
                .is_some_and(|r| n == r.exit && to == r.exit + 1)
            {
                state.full = true;
            }
            let next = match incoming[to] {
                Some(old) => old.join(state)?,
                None => state,
            };
            if incoming[to] != Some(next) {
                incoming[to] = Some(next);
                pending.insert(to);
            }
        }
    }
    Ok(unit_samples)
}
