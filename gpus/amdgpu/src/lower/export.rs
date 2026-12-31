//! Exports (ISA chapter 11) and parameter interpolation (§10.4.2).
//!
//! EXP: targets MRT0-7 (0-7), Z (8), NULL (9), POS0-4 (12-16, POS4 in the
//! PS5 known-answer form only) and
//! PARAM0-31 (32-63). COMPR is limited to FP16, UINT16, SINT16, SNORM16 and UNORM16 MRTs in the pixel
//! graphics form (RDNA 1 and 2, section 11.1). The lanes EXEC
//! holds export the components EN enables; VM makes EXEC the pixel valid
//! mask, and DONE marks the last colour or position export. In the
//! known-answer form exports land in the buffer ([`super::KAT_EXPORT`]); in
//! the graphics form a vertex program's POS0 is `Position` and PARAMn
//! output location `n`, and a pixel program's MRTn is output location
//! `n`, Z is `FragDepth`, and a pixel whose last VM export left it out of
//! EXEC is discarded.
//!
//! V_INTERP_P1_F32 is `D = P10 * S + P0` and V_INTERP_P2_F32
//! `D = P20 * S + D`, each one fused multiply-add, and V_INTERP_MOV_F32
//! `D = {P10, P20, P0}[S]`. In the known-answer form P0, P10 and P20 come
//! from [`super::KAT_PARAM`] for the lane's primitive, which M0's
//! `new_prim_mask` (bits 30:16, one bit per quad after the first) gives;
//! `lds_param_offset` is not modelled. In the graphics form attribute `a`
//! is the `PerVertexKHR` input at location `a`, with `P0 = P[0]`,
//! `P10 = P[1] - P[0]` and `P20 = P[2] - P[0]` rounded to single.

use super::tx::{
    DECO_CENTROID, DECO_NO_CONTRACTION, DECO_PER_VERTEX, DECO_SAMPLE, EXEC_LO, Res, STORAGE_INPUT,
    STORAGE_OUTPUT, Tx, unsupported,
};
use super::{
    KAT_ATTRS, KAT_DONE, KAT_EXPORT, KAT_EXPORTED, KAT_PARAM, KAT_VALID, LowerError, Stage,
};
use crate::Inst;
use relift_gpu_nv::spirv::{glsl, op};

const M0: u32 = 124;
const BUILTIN_POSITION: u32 = 0;
const BUILTIN_FRAG_DEPTH: u32 = 22;
const BUILTIN_BARY_COORD: u32 = 5286;
const BUILTIN_BARY_COORD_NO_PERSP: u32 = 5287;

/// SPI_PS_INPUT_ADDR's fields in bit order with the VGPRs each takes.
const PS_INPUTS: [(&str, u32); 16] = [
    ("PERSP_SAMPLE_ENA", 2),
    ("PERSP_CENTER_ENA", 2),
    ("PERSP_CENTROID_ENA", 2),
    ("PERSP_PULL_MODEL_ENA", 3),
    ("LINEAR_SAMPLE_ENA", 2),
    ("LINEAR_CENTER_ENA", 2),
    ("LINEAR_CENTROID_ENA", 2),
    ("LINE_STIPPLE_TEX_ENA", 1),
    ("POS_X_FLOAT_ENA", 1),
    ("POS_Y_FLOAT_ENA", 1),
    ("POS_Z_FLOAT_ENA", 1),
    ("POS_W_FLOAT_ENA", 1),
    ("FRONT_FACE_ENA", 1),
    ("ANCILLARY_ENA", 1),
    ("SAMPLE_COVERAGE_ENA", 1),
    ("POS_FIXED_PT_ENA", 1),
];

#[derive(Clone, Copy)]
pub struct PixelLaunch {
    ena: u32,
    addr: u32,
}

pub fn bounded_depth_bits(bits: u32) -> bool {
    bits == 0 || (0x0080_0000..=0x3f80_0000).contains(&bits)
}

pub fn inline_depth(i: &Inst, source: u32) -> bool {
    match source {
        128 | 240 | 242 | 248 => true,
        255 => i.field("LITERAL").is_some_and(bounded_depth_bits),
        _ => false,
    }
}

impl PixelLaunch {
    pub fn new(ena: u32, addr: u32) -> Result<Self, String> {
        if ena & !addr != 0 || addr >> PS_INPUTS.len() != 0 {
            return Err("SPI_PS_INPUT_ENA outside ADDR or reserved input".into());
        }
        Ok(Self { ena, addr })
    }

    pub fn vgpr(self, bit: u32) -> Option<u32> {
        if self.ena.checked_shr(bit)? & 1 == 0 {
            return None;
        }
        Some(
            PS_INPUTS[..bit as usize]
                .iter()
                .enumerate()
                .filter(|(index, _)| self.addr >> index & 1 != 0)
                .map(|(_, (_, width))| width)
                .sum(),
        )
    }

    pub fn center(self) -> bool {
        self.vgpr(1) == Some(0)
    }
}

impl Tx {
    fn xfield(&self, i: &Inst, name: &str) -> Res<u32> {
        match i.field(name) {
            Some(v) => Ok(v),
            None => unsupported(i, &format!("no {name} field")),
        }
    }

    fn mrt_format(&self, tgt: u32) -> u32 {
        if tgt < 8 {
            self.color_format >> (4 * tgt) & 15
        } else {
            0
        }
    }

    fn component_type(&mut self, tgt: u32) -> u32 {
        match self.mrt_format(tgt) {
            7 => self.u32t,
            8 => self.i32t,
            _ => self.m.t_f32(),
        }
    }

    /// The graphics form's output variable of export target `tgt`.
    fn target_var(&mut self, i: &Inst, tgt: u32) -> Res<Option<u32>> {
        let (vertex, pixel) = (self.stage == Stage::Vertex, self.stage == Stage::Pixel);
        let (loc, builtin, scalar) = match tgt {
            0..=7 if pixel => (Some(tgt), None, false),
            8 if pixel => (None, Some(BUILTIN_FRAG_DEPTH), true),
            9 if pixel => return Ok(None),
            12 if vertex => (None, Some(BUILTIN_POSITION), false),
            32..=63 if vertex => (Some(tgt - 32), None, false),
            _ => {
                return unsupported(
                    i,
                    &format!("target {tgt} has no output in this stage's graphics form"),
                );
            }
        };
        if let Some(&v) = self.outputs.get(&tgt) {
            return Ok(Some(v));
        }
        let component = self.component_type(tgt);
        let ty = if scalar {
            component
        } else {
            self.m.t_vec(
                component,
                if vertex && tgt == 33 && self.param1_xy {
                    2
                } else {
                    4
                },
            )
        };
        let v = self.io_var(STORAGE_OUTPUT, ty, loc, builtin);
        self.outputs.insert(tgt, v);
        Ok(Some(v))
    }

    /// Widen the selected half as bits. The least subnormal is 2^-24;
    /// retain the sign on zero and propagate the exponent-31 payload.
    pub(super) fn half_channel(&mut self, pair: u32, channel: u32) -> u32 {
        let h = self.opk(op::SHIFT_RIGHT_LOGICAL, pair, 16 * (channel & 1));
        let sign = self.opk(op::BITWISE_AND, h, 0x8000);
        let sign = self.opk(op::SHIFT_LEFT_LOGICAL, sign, 16);
        let mag = self.opk(op::BITWISE_AND, h, 0x7fff);
        let frac = self.opk(op::BITWISE_AND, h, 1023);
        let msb = self.ext(self.u32t, glsl::FIND_U_MSB, &[frac]);
        let top = self.cu(23);
        let shift = self.op(op::I_SUB, top, msb);
        let bits = self.op(op::SHIFT_LEFT_LOGICAL, frac, shift);
        let biased = self.opk(op::I_ADD, msb, 102);
        let exponent = self.opk(op::SHIFT_LEFT_LOGICAL, biased, 23);
        let sub = self.op(op::I_ADD, bits, exponent);
        let nz = self.nz(frac);
        let zero = self.cu(0);
        let sub = self.sel(nz, sub, zero);
        let special = self.testk(op::U_GREATER_THAN_EQUAL, mag, 0x7c00);
        let bias = self.selk(special, 224 << 23, 112 << 23);
        let payload = self.opk(op::SHIFT_LEFT_LOGICAL, mag, 13);
        let normal = self.op(op::I_ADD, payload, bias);
        let small = self.testk(op::U_LESS_THAN, mag, 1024);
        let value = self.sel(small, sub, normal);
        self.op(op::BITWISE_OR, sign, value)
    }

    /// PAL gfx9ColorTargetView ROUND_BY_HALF, linear UNORM8 without blending.
    fn unorm8_export(&mut self, bits: u32, target: u32) -> u32 {
        let mask = self.m.spec_u32(0, 0x554e);
        let bit = self.opk(op::BITWISE_AND, mask, 1 << target);
        let enabled = self.nz(bit);
        let exp = self.opk(op::SHIFT_RIGHT_LOGICAL, bits, 23);
        let fraction = self.opk(op::BITWISE_AND, bits, 0x007f_ffff);
        let significand = self.opk(op::BITWISE_OR, fraction, 0x0080_0000);
        let product = self.opk(op::I_MUL, significand, 255);
        let bias = self.cu(149);
        let shift = self.op(op::I_SUB, bias, exp);
        let shift = self.opk(op::BITWISE_AND, shift, 31);
        let twice = self.op(op::SHIFT_RIGHT_LOGICAL, product, shift);
        let rounded = self.opk(op::I_ADD, twice, 1);
        let rounded = self.opk(op::SHIFT_RIGHT_LOGICAL, rounded, 1);
        let tiny = self.testk(op::U_LESS_THAN, exp, 118);
        let zero = self.cu(0);
        let rounded = self.sel(tiny, zero, rounded);
        let high = self.testk(op::U_GREATER_THAN_EQUAL, bits, 0x3f80_0000);
        let full = self.cu(255);
        let rounded = self.sel(high, full, rounded);
        let negative_or_nan = self.testk(op::U_GREATER_THAN, bits, 0x7f80_0000);
        let rounded = self.sel(negative_or_nan, zero, rounded);
        let f = self.m.t_f32();
        let value = self.m.emit(op::CONVERT_U_TO_F, f, &[rounded]);
        let scale = self.m.c_f32(255f32.to_bits());
        let fraction = self.m.emit(op::F_DIV, f, &[value, scale]);
        let result = self.u(fraction);
        self.sel(enabled, result, bits)
    }

    pub(super) fn export(&mut self, i: &Inst) -> Res<()> {
        let compressed = self.xfield(i, "COMPR")? != 0;
        let tgt = self.xfield(i, "TGT")?;
        let last_pos = if self.kat && self.stage == Stage::Vertex && i.isa == crate::Isa::Ps5 {
            16
        } else {
            15
        };
        let position = (12..=last_pos).contains(&tgt);
        if !position && !matches!(tgt, 0..=9 | 32..=63) {
            return unsupported(i, &format!("target {tgt}"));
        }
        let en = self.xfield(i, "EN")?;
        if self.param1_xy && tgt == 33 && en != 3 {
            return unsupported(i, "PARAM1 must export XY only");
        }
        let format = self.mrt_format(tgt);
        if compressed
            && (self.kat
                || self.stage != Stage::Pixel
                || !matches!(format, 4..=8)
                || !matches!(en, 3 | 12 | 15))
        {
            return unsupported(
                i,
                "COMPR requires a supported 16-bit MRT format and paired channels",
            );
        }
        if !compressed && matches!(format, 5..=8) {
            return unsupported(i, "packed MRT format requires COMPR");
        }
        let done = self.xfield(i, "DONE")? != 0;
        let vm = self.xfield(i, "VM")? != 0;
        let mut src = [0; 4];
        for (c, s) in src.iter_mut().enumerate() {
            *s = self.xfield(i, &format!("VSRC{c}"))?;
        }
        let exec = self.sreg(EXEC_LO);
        if !self.kat {
            if tgt == 12
                && let Some(distance) = self.distance
            {
                let f = self.m.t_f32();
                let arr = self.m.t_array(f, distance.count);
                let output = self.io_var(
                    STORAGE_OUTPUT,
                    arr,
                    None,
                    Some(if distance.cull { 4 } else { 3 }),
                );
                let pt = self.m.t_ptr(STORAGE_OUTPUT, f);
                let indices: Vec<_> = (0..distance.count).map(|index| self.cu(index)).collect();
                self.lanes(exec, |t, lane| {
                    for (reg, index) in distance.regs.into_iter().zip(indices.iter().copied()) {
                        let bits = t.vreg(u32::from(reg), lane);
                        let value = t.m.emit(op::BITCAST, f, &[bits]);
                        let ptr = t.m.emit(op::ACCESS_CHAIN, pt, &[output, index]);
                        t.m.emit_void(op::STORE, &[ptr, value]);
                    }
                    Ok(())
                })?;
            }
            let var = self.target_var(i, tgt)?;
            if let Some(var) = var {
                let scalar = tgt == 8;
                self.lanes(exec, |t, lane| {
                    for c in 0..4u32 {
                        if en >> c & 1 == 0 || scalar && c > 0 {
                            continue;
                        }
                        let v = if compressed {
                            let pair = t.vreg(src[(c / 2) as usize], lane);
                            match format {
                                4 => t.half_channel(pair, c),
                                6 | 8 => {
                                    let left =
                                        t.opk(op::SHIFT_LEFT_LOGICAL, pair, 16 * (1 - (c & 1)));
                                    let signed = t.opk(op::SHIFT_RIGHT_ARITHMETIC, left, 16);
                                    if format == 6 {
                                        let f = t.m.t_f32();
                                        let x = t.m.emit(op::CONVERT_S_TO_F, f, &[signed]);
                                        let scale = t.m.c_f32(32767f32.to_bits());
                                        let fraction = t.m.emit(op::F_DIV, f, &[x, scale]);
                                        t.u(fraction)
                                    } else {
                                        signed
                                    }
                                }
                                _ => {
                                    let bits = t.opk(op::SHIFT_RIGHT_LOGICAL, pair, 16 * (c & 1));
                                    let n = t.opk(op::BITWISE_AND, bits, 65535);
                                    if format == 5 {
                                        let f = t.m.t_f32();
                                        let x = t.m.emit(op::CONVERT_U_TO_F, f, &[n]);
                                        let scale = t.m.c_f32(65535f32.to_bits());
                                        let fraction = t.m.emit(op::F_DIV, f, &[x, scale]);
                                        t.u(fraction)
                                    } else {
                                        n
                                    }
                                }
                            }
                        } else {
                            t.vreg(src[c as usize], lane)
                        };
                        let v = if i.isa == crate::Isa::Ps5
                            && t.stage == Stage::Pixel
                            && tgt < 8
                            && matches!(format, 1..=6 | 9)
                        {
                            t.unorm8_export(v, tgt)
                        } else {
                            v
                        };
                        let component = t.component_type(tgt);
                        let fv = if component == t.u32t {
                            v
                        } else {
                            t.m.emit(op::BITCAST, component, &[v])
                        };
                        let p = if scalar {
                            var
                        } else {
                            let pt = t.m.t_ptr(STORAGE_OUTPUT, component);
                            let k = t.cu(c);
                            t.m.emit(op::ACCESS_CHAIN, pt, &[var, k])
                        };
                        t.m.emit_void(op::STORE, &[p, fv]);
                    }
                    Ok(())
                })?;
            }
            if vm {
                let v = match self.valid {
                    Some(v) => v,
                    None => {
                        let v = self.var(1);
                        self.valid = Some(v);
                        v
                    }
                };
                self.st(v, exec);
            }
            return Ok(());
        }
        if tgt != 9 {
            self.lanes(exec, |t, lane| {
                for c in 0..4u32 {
                    if en >> c & 1 == 0 {
                        continue;
                    }
                    let v = t.vreg(src[c as usize], lane);
                    let at = t.opk(op::I_ADD, lane, KAT_EXPORT + (4 * tgt + c) * 32);
                    t.store_at(at, v);
                }
                Ok(())
            })?;
        }
        let e = self.load_word(KAT_EXPORTED + tgt);
        let e = self.op(op::BITWISE_OR, e, exec);
        self.store_word(KAT_EXPORTED + tgt, e);
        if vm {
            self.store_word(KAT_VALID, exec);
        }
        if done {
            let bit = if position { 2 } else { 1 };
            let d = self.load_word(KAT_DONE);
            let d = self.opk(op::BITWISE_OR, d, bit);
            self.store_word(KAT_DONE, d);
        }
        Ok(())
    }

    /// The graphics form's `PerVertexKHR` input of attribute `a`.
    pub(super) fn attr_var(&mut self, a: u32) -> u32 {
        if let Some(&v) = self.attrs.get(&a) {
            return v;
        }
        let f32t = self.m.t_f32();
        let channels = if self.implicit_sampler && !self.planes && !self.wide_param1 && a == 1 {
            2
        } else {
            4
        };
        let value = self.m.t_vec(f32t, channels);
        if self.flat_param0 || (a < 32 && self.flat_params & (1 << a) != 0) {
            const FLAT: u32 = 14;
            let v = self.io_var(STORAGE_INPUT, value, Some(a), None);
            self.m.deco(v, FLAT, &[]);
            self.attrs.insert(a, v);
            return v;
        }
        let arr = self.m.t_array(value, 3);
        let v = self.io_var(STORAGE_INPUT, arr, Some(a), None);
        self.m.deco(v, DECO_PER_VERTEX, &[]);
        self.barycentric = true;
        self.attrs.insert(a, v);
        v
    }

    /// P0, P10 or P20 (`sel` 0, 1, 2) of attribute `a`, channel `c` for
    /// `lane`.
    pub(super) fn param(&mut self, a: u32, c: u32, sel: u32, lane: u32) -> u32 {
        if self.kat {
            let m0 = self.sreg(M0);
            let quad = self.opk(op::SHIFT_RIGHT_LOGICAL, lane, 2);
            let one = self.cu(1);
            let bits = self.op(op::SHIFT_LEFT_LOGICAL, one, quad);
            let bits = self.opk(op::I_SUB, bits, 1);
            let mask = self.opk(op::SHIFT_RIGHT_LOGICAL, m0, 16);
            let mask = self.opk(op::BITWISE_AND, mask, 0x7fff);
            let mine = self.op(op::BITWISE_AND, mask, bits);
            let prim = self.m.emit(op::BIT_COUNT, self.u32t, &[mine]);
            let k = self.opk(op::I_MUL, prim, KAT_ATTRS * 12);
            let at = self.opk(op::I_ADD, k, KAT_PARAM + (a * 4 + c) * 3 + sel);
            return self.load_at(at);
        }
        let f32t = self.m.t_f32();
        let var = self.attr_var(a);
        let pt = self.m.t_ptr(STORAGE_INPUT, f32t);
        let ck = self.cu(c);
        if self.flat_param0 || (a < 32 && self.flat_params & (1 << a) != 0) {
            let p = self.m.emit(op::ACCESS_CHAIN, pt, &[var, ck]);
            let val = self.m.emit(op::LOAD, f32t, &[p]);
            return self.m.bitcast(self.u32t, val);
        }
        let vert = |t: &mut Tx, k: u32| {
            let kk = t.cu(k);
            let p = t.m.emit(op::ACCESS_CHAIN, pt, &[var, kk, ck]);
            t.m.emit(op::LOAD, f32t, &[p])
        };
        let p0 = vert(self, 0);
        if sel == 0 {
            return self.u(p0);
        }
        let pk = vert(self, sel);
        if self.flush {
            let pk = self.u(pk);
            let p0 = self.u(p0);
            return self.farith(op::F_SUB, pk, p0);
        }
        let d = self.m.emit(op::F_SUB, f32t, &[pk, p0]);
        self.m.deco(d, DECO_NO_CONTRACTION, &[]);
        self.u(d)
    }

    pub(super) fn vintrp(&mut self, i: &Inst) -> Res<()> {
        let name = i.name();
        let vdst = self.xfield(i, "VDST")?;
        let vsrc = self.xfield(i, "VSRC")?;
        let a = self.xfield(i, "ATTR")?;
        let c = self.xfield(i, "ATTRCHAN")?;
        if a > 32 {
            return unsupported(i, "ATTR");
        }
        if self.flat_param0 && (a > 1 || name != "V_INTERP_MOV_F32" || vsrc != 2) {
            return unsupported(i, "flat interpolation requires ATTR0 or ATTR1 P0");
        }
        let mov_sel = match (name, vsrc) {
            ("V_INTERP_MOV_F32", 0) => Some(1),
            ("V_INTERP_MOV_F32", 1) => Some(2),
            ("V_INTERP_MOV_F32", 2) => Some(0),
            ("V_INTERP_MOV_F32", _) => return unsupported(i, "parameter select"),
            ("V_INTERP_P1_F32" | "V_INTERP_P2_F32", _) => None,
            _ => return unsupported(i, "interpolation"),
        };
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let r = match mov_sel {
                Some(sel) => t.param(a, c, sel, lane),
                None if name == "V_INTERP_P1_F32" => {
                    let s = t.vreg(vsrc, lane);
                    let p10 = t.param(a, c, 1, lane);
                    let p0 = t.param(a, c, 0, lane);
                    t.fma(p10, s, p0)
                }
                None => {
                    let s = t.vreg(vsrc, lane);
                    let d = t.vreg(vdst, lane);
                    let p20 = t.param(a, c, 2, lane);
                    t.fma(p20, s, d)
                }
            };
            t.set_vreg(vdst, lane, r);
            Ok(())
        })
    }

    /// The pixel stage's VGPR inputs in the graphics form, in
    /// SPI_PS_INPUT_ADDR order: the barycentric pairs (I, J) are the
    /// second and third weights of `BaryCoordKHR` (perspective) or
    /// `BaryCoordNoPerspKHR` (linear), decorated `Sample` or `Centroid` as
    /// the field says.
    pub(super) fn pixel_inputs(&mut self, addr: u32, live: Option<u32>) -> Res<()> {
        let mut next = 0;
        let zero = self.cu(0);
        let mut position = None;
        for (bit, &(name, n)) in PS_INPUTS.iter().enumerate() {
            if addr >> bit & 1 == 0 {
                continue;
            }
            if live.is_some_and(|mask| mask >> bit & 1 == 0) {
                next += n;
                continue;
            }
            let (builtin, deco) = match bit {
                0 => (BUILTIN_BARY_COORD, Some(DECO_SAMPLE)),
                1 => (BUILTIN_BARY_COORD, None),
                2 => (BUILTIN_BARY_COORD, Some(DECO_CENTROID)),
                4 => (BUILTIN_BARY_COORD_NO_PERSP, Some(DECO_SAMPLE)),
                5 => (BUILTIN_BARY_COORD_NO_PERSP, None),
                6 => (BUILTIN_BARY_COORD_NO_PERSP, Some(DECO_CENTROID)),
                8..=10 if bit != 10 || live.is_some() => {
                    let f = self.m.t_f32();
                    let var = *position.get_or_insert_with(|| {
                        let ty = self.m.t_vec(f, 4);
                        self.io_var(STORAGE_INPUT, ty, None, Some(15))
                    });
                    let ptr = self.m.t_ptr(STORAGE_INPUT, f);
                    let idx = self.cu(bit as u32 - 8);
                    let component = self.m.emit(op::ACCESS_CHAIN, ptr, &[var, idx]);
                    let val = self.m.emit(op::LOAD, f, &[component]);
                    let bits = self.u(val);
                    self.set_vreg(next, zero, bits);
                    next += n;
                    continue;
                }
                _ => {
                    return Err(LowerError::Unsupported(format!(
                        "gfx10_3: SPI_PS_INPUT_ADDR {name} in the graphics form"
                    )));
                }
            };
            let f32t = self.m.t_f32();
            let v3 = self.m.t_vec(f32t, 3);
            let var = self.io_var(STORAGE_INPUT, v3, None, Some(builtin));
            if let Some(d) = deco {
                self.m.deco(var, d, &[]);
                if d == DECO_SAMPLE {
                    self.sample_rate = true;
                }
            }
            self.barycentric = true;
            let pt = self.m.t_ptr(STORAGE_INPUT, f32t);
            for k in 1..3 {
                let kk = self.cu(k);
                let p = self.m.emit(op::ACCESS_CHAIN, pt, &[var, kk]);
                let w = self.m.emit(op::LOAD, f32t, &[p]);
                let w = self.u(w);
                self.set_vreg(next + k - 1, zero, w);
            }
            next += n;
        }
        Ok(())
    }
}
