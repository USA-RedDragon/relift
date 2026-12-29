//! Image instructions (ISA §8.2): IMAGE_LOAD, IMAGE_STORE, IMAGE_SAMPLE,
//! IMAGE_SAMPLE_LZ and IMAGE_SAMPLE_L on 1D and 2D surfaces, with or
//! without NSA addresses, 32-bit addresses and data (A16, D16, TFE, LWE
//! and R128 clear).
//!
//! The 256-bit T# (§8.2.6) must describe a linear surface (SW_MODE 0) of
//! the instruction's dimension (TYPE 8 or 9) at BASE_LEVEL 0 in a format
//! [`super::format`] lists; texel (x, y) of level 0 lies at
//! `base + (y * pitch + x) * bytes`, `base` the 40-bit BASE_ADDRESS times
//! 256 and `pitch` one more than the 14-bit field gfx10.3 keeps for a
//! linear surface's row pitch in DEPTH (bits 140:128) and bit 141, which
//! must be at least the width. Loads outside WIDTH and HEIGHT read zero
//! and stores there are dropped.
//!
//! IMAGE_SAMPLE* take a point-sampling S# (§8.2.7): XY_MAG_FILTER,
//! XY_MIN_FILTER and MIP_FILTER 0, MAX_ANISO_RATIO 0, TRUNC_COORD 1, and
//! CLAMP_X and CLAMP_Y Wrap, Mirror, ClampLastTexel or
//! MirrorOnceLastTexel. The texel is `floor(u * width)` (`floor(u)` with
//! unnormalized coordinates: the instruction's UNORM bit or the S#'s
//! FORCE_UNNORMALIZED) computed in single precision, then wrapped; this is
//! exact at texel centres and does not model the texture unit's
//! fixed-point coordinate precision near texel edges. Any other T# or S#
//! makes the access read zero or be dropped and sets [`fault::IMAGE`].

use super::fault;
use super::tx::{EXEC_LO, Res, Tx, unsupported};
use crate::Inst;
use relift_gpu_nv::spirv::{glsl, op};

#[derive(Clone, Copy, PartialEq, Eq)]
enum Kind {
    Load,
    Store,
    Sample,
    SampleLod,
}

impl Tx {
    fn ifield(&self, i: &Inst, name: &str) -> Res<u32> {
        match i.field(name) {
            Some(v) => Ok(v),
            None => unsupported(i, &format!("no {name} field")),
        }
    }

    fn image_load_256b_s(&mut self, i: &Inst) -> Res<()> {
        let vaddr = self.ifield(i, "VADDR")?;
        let vdata = self.ifield(i, "VDATA")?;
        let q = 4 * self.ifield(i, "SRSRC")?;
        let w: [u32; 8] = std::array::from_fn(|k| self.sreg(q + k as u32));
        let hi = self.opk(op::BITWISE_AND, w[1], 255);
        let base = self.pair(w[0], hi);
        let base = self.opk64(op::SHIFT_LEFT_LOGICAL, base, 8);
        let wl = self.opk(op::SHIFT_RIGHT_LOGICAL, w[1], 30);
        let wh = self.opk(op::BITWISE_AND, w[2], 0xfff);
        let wh = self.opk(op::SHIFT_LEFT_LOGICAL, wh, 2);
        let width = self.op(op::BITWISE_OR, wl, wh);
        let width = self.opk(op::I_ADD, width, 1);
        let height = self.opk(op::SHIFT_RIGHT_LOGICAL, w[2], 14);
        let height = self.opk(op::BITWISE_AND, height, 0x3fff);
        let height = self.opk(op::I_ADD, height, 1);
        let tiles_x = self.opk(op::I_ADD, width, 3);
        let tiles_x = self.opk(op::SHIFT_RIGHT_LOGICAL, tiles_x, 2);
        let tiles_y = self.opk(op::I_ADD, height, 3);
        let tiles_y = self.opk(op::SHIFT_RIGHT_LOGICAL, tiles_y, 2);
        let tile_count = self.op(op::I_MUL, tiles_x, tiles_y);
        let tile_count = self.zext(tile_count);
        let bytes = self.opk64(op::SHIFT_LEFT_LOGICAL, tile_count, 8);
        let limit = self.cu64(1 << 32);
        let mut supported = self.test(op::U_LESS_THAN, bytes, limit);
        for (word, mask, value) in [
            (w[1], 0x3fff_ff00, 77 << 20),
            (w[2], 0x7000_3000, 0),
            (w[3], u32::MAX, 0x9010_0fac),
            (w[4], u32::MAX, 0),
            (w[5], !0x0070_0000, 0),
            (w[6], u32::MAX, 0),
            (w[7], u32::MAX, 0),
        ] {
            let word = self.opk(op::BITWISE_AND, word, mask);
            let ok = self.testk(op::I_EQUAL, word, value);
            supported = self.and_b(supported, ok);
        }
        let exec = self.sreg(EXEC_LO);
        let active = if self.wave64 {
            self.mask_union(EXEC_LO)
        } else {
            exec
        };
        let any = self.nz(active);
        let bad = self.not_b(supported);
        let bad = self.and_b(any, bad);
        self.fault_if(bad, fault::IMAGE);
        let check = self.and_b(supported, any);
        let align = self.cu(256);
        let (fits, word) = self.checked_range(base, align, bytes, check);
        self.lanes(exec, |t, lane| {
            let x = t.vreg(vaddr, lane);
            let y = t.vreg(vaddr + 1, lane);
            let in_x = t.test(op::U_LESS_THAN, x, width);
            let in_y = t.test(op::U_LESS_THAN, y, height);
            let ok = t.and_b(in_x, in_y);
            let ok = t.and_b(ok, fits);
            let tx = t.opk(op::SHIFT_RIGHT_LOGICAL, x, 2);
            let ty = t.opk(op::SHIFT_RIGHT_LOGICAL, y, 2);
            let tile = t.op(op::I_MUL, ty, tiles_x);
            let tile = t.op(op::I_ADD, tile, tx);
            let offset = t.opk(op::SHIFT_LEFT_LOGICAL, tile, 6);
            let x = t.opk(op::BITWISE_AND, x, 3);
            let x = t.opk(op::SHIFT_LEFT_LOGICAL, x, 4);
            let y = t.opk(op::BITWISE_AND, y, 3);
            let y = t.opk(op::SHIFT_LEFT_LOGICAL, y, 2);
            let offset = t.op(op::I_ADD, offset, x);
            let offset = t.op(op::I_ADD, offset, y);
            let r = t.op(op::I_ADD, word, offset);
            let g = t.opk(op::I_ADD, r, 1);
            let r = t.window_load(r, ok);
            let g = t.window_load(g, ok);
            t.set_vreg(vdata, lane, r);
            t.set_vreg(vdata + 1, lane, g);
            Ok(())
        })
    }

    /// Gfx1036 IMAGE_STORE truncates the NaN payload without setting the
    /// quiet bit; keep the smallest nonzero payload if all high bits vanish.
    fn image_half(&mut self, val: u32) -> u32 {
        let finite = self.half_rtz(val);
        let sign = self.opk(op::SHIFT_RIGHT_LOGICAL, val, 16);
        let sign = self.opk(op::BITWISE_AND, sign, 0x8000);
        let fraction = self.opk(op::SHIFT_RIGHT_LOGICAL, val, 13);
        let fraction = self.opk(op::BITWISE_AND, fraction, 0x3ff);
        let empty = self.testk(op::I_EQUAL, fraction, 0);
        let one = self.cu(1);
        let fraction = self.sel(empty, one, fraction);
        let payload = self.op(op::BITWISE_OR, sign, fraction);
        let payload = self.opk(op::BITWISE_OR, payload, 0x7c00);
        let nan = self.is_nan(val);
        self.sel(nan, payload, finite)
    }

    fn image_store_4kb_s(&mut self, i: &Inst) -> Res<()> {
        let vaddr = self.ifield(i, "VADDR")?;
        let vdata = self.ifield(i, "VDATA")?;
        let q = 4 * self.ifield(i, "SRSRC")?;
        let w: [u32; 8] = std::array::from_fn(|k| self.sreg(q + k as u32));
        let hi = self.opk(op::BITWISE_AND, w[1], 255);
        let base = self.pair(w[0], hi);
        let base = self.opk64(op::SHIFT_LEFT_LOGICAL, base, 8);
        let wl = self.opk(op::SHIFT_RIGHT_LOGICAL, w[1], 30);
        let wh = self.opk(op::BITWISE_AND, w[2], 0xfff);
        let wh = self.opk(op::SHIFT_LEFT_LOGICAL, wh, 2);
        let width = self.op(op::BITWISE_OR, wl, wh);
        let width = self.opk(op::I_ADD, width, 1);
        let height = self.opk(op::SHIFT_RIGHT_LOGICAL, w[2], 14);
        let height = self.opk(op::BITWISE_AND, height, 0x3fff);
        let height = self.opk(op::I_ADD, height, 1);
        let depth = self.opk(op::BITWISE_AND, w[4], 0x1fff);
        let depth = self.opk(op::I_ADD, depth, 1);
        let dims = [width, height, depth];
        let [tiles_x, tiles_y, tiles_z] = dims.map(|dim| {
            let blocks = self.opk(op::I_ADD, dim, 7);
            self.opk(op::SHIFT_RIGHT_LOGICAL, blocks, 3)
        });
        let [nx, ny, nz] = [tiles_x, tiles_y, tiles_z].map(|n| self.zext(n));
        let plane = self.op64(op::I_MUL, nx, ny);
        let tiles = self.op64(op::I_MUL, plane, nz);
        let bytes = self.opk64(op::SHIFT_LEFT_LOGICAL, tiles, 12);
        let limit = self.cu64(1 << 32);
        let mut supported = self.test(op::U_LESS_THAN, bytes, limit);
        for (word, mask, value) in [
            (w[1], 0x3fff_ff00, 71 << 20),
            (w[2], 0xf000_3000, 0),
            (w[3], u32::MAX, 0xa050_0fac),
            (w[4], !0x1fff, 0),
            (w[5], !0x0070_0000, 0),
            (w[6], u32::MAX, 0),
            (w[7], u32::MAX, 0),
        ] {
            let word = self.opk(op::BITWISE_AND, word, mask);
            let eq = self.testk(op::I_EQUAL, word, value);
            supported = self.and_b(supported, eq);
        }
        let exec = self.sreg(EXEC_LO);
        let active = self.mask_union(EXEC_LO);
        let any = self.nz(active);
        let bad = self.not_b(supported);
        let bad = self.and_b(any, bad);
        self.fault_if(bad, fault::IMAGE);
        let check = self.and_b(any, supported);
        let align = self.cu(4096);
        let (fits, word) = self.checked_range(base, align, bytes, check);
        self.lanes(exec, |t, lane| {
            let xyz: [u32; 3] = std::array::from_fn(|n| t.vreg(vaddr + n as u32, lane));
            let mut ok = fits;
            for (c, dim) in xyz.into_iter().zip(dims) {
                let inside = t.test(op::U_LESS_THAN, c, dim);
                ok = t.and_b(ok, inside);
            }
            let block = xyz.map(|c| t.opk(op::SHIFT_RIGHT_LOGICAL, c, 3));
            let zy = t.op(op::I_MUL, block[2], tiles_y);
            let row = t.op(op::I_ADD, zy, block[1]);
            let row = t.op(op::I_MUL, row, tiles_x);
            let block = t.op(op::I_ADD, row, block[0]);
            let mut offset = t.opk(op::SHIFT_LEFT_LOGICAL, block, 10);
            for (dst, axis) in [0, 2, 1, 0, 2, 1, 0, 2, 1].into_iter().enumerate() {
                let bit = t.opk(op::SHIFT_RIGHT_LOGICAL, xyz[axis], (dst / 3) as u32);
                let bit = t.opk(op::BITWISE_AND, bit, 1);
                let bit = t.opk(op::SHIFT_LEFT_LOGICAL, bit, dst as u32 + 1);
                offset = t.op(op::BITWISE_OR, offset, bit);
            }
            let vals: [u32; 4] = std::array::from_fn(|n| t.vreg(vdata + n as u32, lane));
            let half = vals.map(|val| t.image_half(val));
            let dst = t.op(op::I_ADD, word, offset);
            let packed = [0, 2].map(|n| {
                let hi = t.opk(op::SHIFT_LEFT_LOGICAL, half[n + 1], 16);
                t.op(op::BITWISE_OR, half[n], hi)
            });
            t.image_store_pair(dst, packed, ok)
        })
    }

    fn image_store_linear_1d(&mut self, i: &Inst) -> Res<()> {
        let data = self.ifield(i, "VDATA")?;
        let q = 4 * self.ifield(i, "SRSRC")?;
        let w: [u32; 8] = std::array::from_fn(|k| self.sreg(q + k as u32));
        let hi = self.opk(op::BITWISE_AND, w[1], 255);
        let base = self.pair(w[0], hi);
        let base = self.opk64(op::SHIFT_LEFT_LOGICAL, base, 8);
        let exact = self.opk(op::BITWISE_AND, w[1], 0xffff_ff00);
        let mut supported = self.testk(op::I_EQUAL, exact, (22 << 20) | 0xc000_0000);
        for (word, value) in w[2..]
            .iter()
            .zip([0x3ff, 0x8000_0204, 0, 0x0070_0000, 0, 0])
        {
            let eq = self.testk(op::I_EQUAL, *word, value);
            supported = self.and_b(supported, eq);
        }
        let exec = self.sreg(EXEC_LO);
        let active = self.mask_union(EXEC_LO);
        let any = self.nz(active);
        let bad = self.not_b(supported);
        let bad = self.and_b(any, bad);
        self.fault_if(bad, fault::IMAGE);
        let check = self.and_b(any, supported);
        let align = self.cu(256);
        let bytes = self.cu64(16_384);
        let (fits, word) = self.checked_range(base, align, bytes, check);
        self.lanes(exec, |t, lane| {
            let x = t.vreg(0, lane);
            let in_range = t.testk(op::U_LESS_THAN, x, 4096);
            let ok = t.and_b(fits, in_range);
            let dst = t.op(op::I_ADD, word, x);
            let value = t.vreg(data, lane);
            t.image_store_dword(dst, value, ok)
        })
    }

    pub(super) fn mimg(&mut self, i: &Inst) -> Res<()> {
        if self.guarded && i.name() == "IMAGE_STORE" {
            if i.field("DIM") == Some(0) {
                return self.image_store_linear_1d(i);
            }
            return self.image_store_4kb_s(i);
        }
        if self.guarded && i.name() == "IMAGE_LOAD" {
            return self.image_load_256b_s(i);
        }
        let kind = match i.name() {
            "IMAGE_LOAD" => Kind::Load,
            "IMAGE_STORE" => Kind::Store,
            "IMAGE_SAMPLE" | "IMAGE_SAMPLE_LZ" => Kind::Sample,
            "IMAGE_SAMPLE_L" => Kind::SampleLod,
            _ => return unsupported(i, "image operation"),
        };
        for f in ["D16", "A16", "TFE", "LWE", "R128"] {
            if self.ifield(i, f)? != 0 {
                return unsupported(i, f);
            }
        }
        let dim = self.ifield(i, "DIM")?;
        if dim > 1 {
            return unsupported(i, &format!("DIM {dim}"));
        }
        let dmask = self.ifield(i, "DMASK")?;
        if dmask == 0 {
            return unsupported(i, "DMASK 0");
        }
        let unorm = self.ifield(i, "UNORM")? != 0;
        let coords = dim + 1;
        let lod = u32::from(kind == Kind::SampleLod);
        let mut addr = vec![self.ifield(i, "VADDR")?];
        for n in ["VADDRA", "VADDRB", "VADDRC"] {
            match i.field(n) {
                Some(v) => addr.push(v),
                None => break,
            }
        }
        if addr.len() == 1 {
            let a = addr[0];
            addr.extend((1..coords + lod).map(|k| a + k));
        }
        if (addr.len() as u32) < coords + lod {
            return unsupported(i, "NSA addresses");
        }
        let vdata = self.ifield(i, "VDATA")?;
        let q = 4 * self.ifield(i, "SRSRC")?;
        let w: Vec<u32> = (0..5).map(|k| self.sreg(q + k)).collect();
        let lo = w[0];
        let hi = self.opk(op::BITWISE_AND, w[1], 0xff);
        let base = self.pair(lo, hi);
        let base = self.opk64(op::SHIFT_LEFT_LOGICAL, base, 8);
        let fmt = self.opk(op::SHIFT_RIGHT_LOGICAL, w[1], 20);
        let fmt = self.opk(op::BITWISE_AND, fmt, 0x1ff);
        let f = self.format(fmt);
        let wl = self.opk(op::SHIFT_RIGHT_LOGICAL, w[1], 30);
        let wh = self.opk(op::BITWISE_AND, w[2], 0x3fff);
        let wh = self.opk(op::SHIFT_LEFT_LOGICAL, wh, 2);
        let width = self.op(op::BITWISE_OR, wl, wh);
        let width = self.opk(op::I_ADD, width, 1);
        let height = self.opk(op::SHIFT_RIGHT_LOGICAL, w[2], 14);
        let height = self.opk(op::BITWISE_AND, height, 0xffff);
        let height = self.opk(op::I_ADD, height, 1);
        let pitch = self.opk(op::BITWISE_AND, w[4], 0x3fff);
        let pitch = self.opk(op::I_ADD, pitch, 1);
        let base_level = self.opk(op::SHIFT_RIGHT_LOGICAL, w[3], 12);
        let base_level = self.opk(op::BITWISE_AND, base_level, 0xf);
        let sw = self.opk(op::SHIFT_RIGHT_LOGICAL, w[3], 20);
        let sw = self.opk(op::BITWISE_AND, sw, 0x1f);
        let ty = self.opk(op::SHIFT_RIGHT_LOGICAL, w[3], 28);
        let mut good = f.valid;
        for c in [
            self.testk(op::I_EQUAL, sw, 0),
            self.testk(op::I_EQUAL, base_level, 0),
            self.testk(op::I_EQUAL, ty, 8 + dim),
        ] {
            good = self.and_b(good, c);
        }
        if dim == 1 {
            let c = self.test(op::U_GREATER_THAN_EQUAL, pitch, width);
            good = self.and_b(good, c);
        }
        let mut samp = None;
        if matches!(kind, Kind::Sample | Kind::SampleLod) {
            let s = 4 * self.ifield(i, "SSAMP")?;
            let s0 = self.sreg(s);
            let s2 = self.sreg(s + 2);
            let cx = self.opk(op::BITWISE_AND, s0, 7);
            let cy = self.opk(op::SHIFT_RIGHT_LOGICAL, s0, 3);
            let cy = self.opk(op::BITWISE_AND, cy, 7);
            let aniso = self.opk(op::BITWISE_AND, s0, 7 << 9);
            let trunc = self.opk(op::BITWISE_AND, s0, 1 << 27);
            let force = self.opk(op::BITWISE_AND, s0, 1 << 15);
            let filters = self.opk(op::BITWISE_AND, s2, 0xff << 20 & !(3 << 24));
            let mut conds = vec![
                self.testk(op::U_LESS_THAN, cx, 4),
                self.testk(op::I_EQUAL, aniso, 0),
                self.nz(trunc),
                self.testk(op::I_EQUAL, filters, 0),
            ];
            if dim == 1 {
                conds.push(self.testk(op::U_LESS_THAN, cy, 4));
            }
            for c in conds {
                good = self.and_b(good, c);
            }
            let unnorm = if unorm {
                self.m.c_bool(true)
            } else {
                self.nz(force)
            };
            samp = Some((cx, cy, unnorm));
        }
        let exec = self.sreg(EXEC_LO);
        let active = if self.wave64 {
            self.mask_union(EXEC_LO)
        } else {
            exec
        };
        let any = self.nz(active);
        let bad = self.not_b(good);
        let report = self.and_b(bad, any);
        self.fault_if(report, fault::IMAGE);
        let bytes = self.format_bytes(f);
        let w3 = w[3];
        self.lanes(exec, |t, lane| {
            let mut xy = Vec::new();
            for (k, &a) in addr.iter().take(coords as usize).enumerate() {
                let c = t.vreg(a, lane);
                let size = if k == 0 { width } else { height };
                let c = match samp {
                    None => c,
                    Some((cx, cy, unnorm)) => {
                        let mode = if k == 0 { cx } else { cy };
                        t.texel_index(c, size, unnorm, mode)
                    }
                };
                xy.push(c);
            }
            let mut inside = t.test(op::U_LESS_THAN, xy[0], width);
            let y = if dim == 1 {
                let c = t.test(op::U_LESS_THAN, xy[1], height);
                inside = t.and_b(inside, c);
                xy[1]
            } else {
                t.cu(0)
            };
            let row = t.zext(y);
            let p = t.zext(pitch);
            let row = t.op64(op::I_MUL, row, p);
            let x = t.zext(xy[0]);
            let el = t.op64(op::I_ADD, row, x);
            let b = t.zext(bytes);
            let off = t.op64(op::I_MUL, el, b);
            let a = t.op64(op::I_ADD, base, off);
            let ok = t.and_b(inside, good);
            if kind == Kind::Store {
                let z = t.cu(0);
                let mut vals = [z; 4];
                let mut next = vdata;
                for (c, v) in vals.iter_mut().enumerate() {
                    if dmask >> c & 1 != 0 {
                        *v = t.vreg(next, lane);
                        next += 1;
                    }
                }
                t.store_element(a, f, vals, ok);
                return Ok(());
            }
            let canon = t.load_element(a, f, ok);
            let (vals, reserved) = t.dst_sel(w3, canon, f);
            t.fault_if(reserved, fault::IMAGE);
            let z = t.cu(0);
            let mut next = vdata;
            for (c, &v) in vals.iter().enumerate() {
                if dmask >> c & 1 != 0 {
                    let v = t.sel(ok, v, z);
                    t.set_vreg(next, lane, v);
                    next += 1;
                }
            }
            Ok(())
        })
    }

    /// The texel of float coordinate `c` along an axis of `size` texels,
    /// wrapped by the S#'s clamp `mode` (0 Wrap, 1 Mirror,
    /// 2 ClampLastTexel, 3 MirrorOnceLastTexel).
    fn texel_index(&mut self, c: u32, size: u32, unnorm: u32, mode: u32) -> u32 {
        let fc = self.f(c);
        let f32t = self.m.t_f32();
        let fs = self.m.emit(op::CONVERT_U_TO_F, f32t, &[size]);
        let scaled = self.m.emit(op::F_MUL, f32t, &[fc, fs]);
        self.m.deco(scaled, super::tx::DECO_NO_CONTRACTION, &[]);
        let x = self.m.select(f32t, unnorm, fc, scaled);
        let fl = self.ext(f32t, glsl::FLOOR, &[x]);
        let bits = self.u(fl);
        let i = self.m.f32_to_int_sat(self.glsl, bits, true);
        let two = self.opk(op::SHIFT_LEFT_LOGICAL, size, 1);
        let wide = self.sext(i);
        let s64 = self.zext(size);
        let two64 = self.zext(two);
        let bias = self.opk64(op::SHIFT_LEFT_LOGICAL, two64, 32);
        let pos = self.op64(op::I_ADD, wide, bias);
        let wrap = self.op64(op::U_MOD, pos, s64);
        let wrap = self.lo(wrap);
        let m = self.op64(op::U_MOD, pos, two64);
        let m = self.lo(m);
        let past = self.test(op::U_GREATER_THAN_EQUAL, m, size);
        let back = self.opk(op::I_SUB, two, 1);
        let back = self.op(op::I_SUB, back, m);
        let mirror = self.sel(past, back, m);
        let last = self.opk(op::I_SUB, size, 1);
        let neg = self.testk(op::S_LESS_THAN, i, 0);
        let hi = self.test(op::S_GREATER_THAN, i, last);
        let z = self.cu(0);
        let clamp = self.sel(hi, last, i);
        let clamp = self.sel(neg, z, clamp);
        let flipped = self.not(i);
        let once = self.sel(neg, flipped, i);
        let hi = self.test(op::S_GREATER_THAN, once, last);
        let once = self.sel(hi, last, once);
        let mut r = once;
        for (k, v) in [(0, wrap), (1, mirror), (2, clamp)] {
            let is = self.testk(op::I_EQUAL, mode, k);
            r = self.sel(is, v, r);
        }
        r
    }
}
