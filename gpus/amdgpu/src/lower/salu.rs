//! Scalar ALU instructions (SOP1, SOP2, SOPK, SOPC and the SOPP ones that
//! do not branch), with the scalar operand codes of ISA §5.2.

use super::tx::{EXEC_LO, NULL, Res, Tx, VCC_LO, unsupported};
use crate::Inst;
use relift_gpu_nv::spirv::{glsl, op};

/// The 32-bit inline floats of codes 240..=248 (ISA §6.2).
pub(super) const F32_INLINE: [u32; 9] = [
    0x3f00_0000,
    0xbf00_0000,
    0x3f80_0000,
    0xbf80_0000,
    0x4000_0000,
    0xc000_0000,
    0x4080_0000,
    0xc080_0000,
    0x3e22_f983,
];

/// The same constants as doubles, for 64-bit operands.
pub(super) const F64_INLINE: [u64; 9] = [
    0x3fe0_0000_0000_0000,
    0xbfe0_0000_0000_0000,
    0x3ff0_0000_0000_0000,
    0xbff0_0000_0000_0000,
    0x4000_0000_0000_0000,
    0xc000_0000_0000_0000,
    0x4010_0000_0000_0000,
    0xc010_0000_0000_0000,
    0x3fc4_5f30_6dc9_c882,
];

/// A two-operand operation emitter on 32- or 64-bit values.
type Bin = fn(&mut Tx, u16, u32, u32) -> u32;

/// The integer an inline constant code stands for.
pub(super) fn inline_int(c: u32) -> Option<i64> {
    match c {
        128..=192 => Some(i64::from(c) - 128),
        193..=208 => Some(192 - i64::from(c)),
        _ => None,
    }
}

impl Tx {
    fn field(&self, i: &Inst, name: &str) -> Res<u32> {
        match i.field(name) {
            Some(v) => Ok(v),
            None => unsupported(i, &format!("no {name} field")),
        }
    }

    /// The 32-bit value of scalar source code `c`.
    pub(super) fn scode32(&mut self, i: &Inst, c: u32) -> Res<u32> {
        if let Some(v) = inline_int(c) {
            return Ok(self.cu(v as u32));
        }
        Ok(match c {
            0..=127 => self.sreg(c),
            240..=248 => self.cu(F32_INLINE[(c - 240) as usize]),
            251 => {
                let v = self.mask_union(VCC_LO);
                let z = self.testk(op::I_EQUAL, v, 0);
                self.bit(z)
            }
            252 => {
                let v = self.mask_union(EXEC_LO);
                let z = self.testk(op::I_EQUAL, v, 0);
                self.bit(z)
            }
            253 => self.scc(),
            255 => {
                let lit = self.field(i, "LITERAL")?;
                self.cu(lit)
            }
            _ => return unsupported(i, &format!("source operand code {c}")),
        })
    }

    /// The 64-bit value of scalar source code `c`; a literal is sign- or
    /// zero-extended as `signed` says (ISA §6.2.1).
    pub(super) fn scode64(&mut self, i: &Inst, c: u32, signed: bool) -> Res<u32> {
        if let Some(v) = inline_int(c) {
            return Ok(self.cu64(v as u64));
        }
        Ok(match c {
            NULL => self.cu64(0),
            0..=123 | EXEC_LO => {
                let lo = self.sreg(c);
                let hi = self.sreg(c + 1);
                self.pair(lo, hi)
            }
            240..=248 => self.cu64(F64_INLINE[(c - 240) as usize]),
            251..=253 => {
                let v = self.scode32(i, c)?;
                self.zext(v)
            }
            255 => {
                let lit = self.field(i, "LITERAL")?;
                let v = if signed {
                    lit as i32 as i64 as u64
                } else {
                    u64::from(lit)
                };
                self.cu64(v)
            }
            _ => return unsupported(i, &format!("64-bit source operand code {c}")),
        })
    }

    pub(super) fn set_sreg64(&mut self, i: &Inst, c: u32, v: u32) -> Res<()> {
        match c {
            NULL => Ok(()),
            0..=123 | EXEC_LO => {
                let lo = self.lo(v);
                let hi = self.hi(v);
                self.set_sreg(c, lo);
                self.set_sreg(c + 1, hi);
                Ok(())
            }
            _ => unsupported(i, &format!("64-bit destination code {c}")),
        }
    }

    pub(super) fn operand_bits(i: &Inst, field: &str) -> (u16, bool) {
        i.op()
            .operands
            .iter()
            .find(|o| o.field == Some(field))
            .map_or((32, false), |o| (o.bits, o.format.starts_with("NUM_I")))
    }

    fn ssrc(&mut self, i: &Inst, field: &str) -> Res<u32> {
        let c = self.field(i, field)?;
        self.scode32(i, c)
    }

    fn ssrc64(&mut self, i: &Inst, field: &str) -> Res<u32> {
        let c = self.field(i, field)?;
        let (_, signed) = Tx::operand_bits(i, field);
        self.scode64(i, c, signed)
    }

    /// The field extract of S_BFE and V_BFE: `width` bits of `x` from
    /// `off`, sign-extended when `signed`; a width of `bits` or more takes
    /// everything from `off` up.
    pub(super) fn bfe(&mut self, x: u32, off: u32, width: u32, signed: bool, bits: u32) -> u32 {
        let (ty, o2): (u32, Bin) = if bits == 64 {
            (self.u64t, Tx::op64)
        } else {
            (self.u32t, Tx::op)
        };
        let off = if bits == 64 { self.zext(off) } else { off };
        let w = if bits == 64 { self.zext(width) } else { width };
        let k = |t: &mut Tx, v: u32| {
            if bits == 64 {
                t.cu64(u64::from(v))
            } else {
                t.cu(v)
            }
        };
        let wide = {
            let b = k(self, bits);
            self.test(op::U_GREATER_THAN_EQUAL, w, b)
        };
        let sel = |t: &mut Tx, c: u32, a: u32, b: u32| t.m.emit(op::SELECT, ty, &[c, a, b]);
        if signed {
            let s = o2(self, op::SHIFT_RIGHT_ARITHMETIC, x, off);
            let b = k(self, bits);
            let up = o2(self, op::I_SUB, b, w);
            let l = o2(self, op::SHIFT_LEFT_LOGICAL, s, up);
            let r = o2(self, op::SHIFT_RIGHT_ARITHMETIC, l, up);
            let r = sel(self, wide, s, r);
            let z = k(self, 0);
            let zero = self.test(op::I_EQUAL, w, z);
            sel(self, zero, z, r)
        } else {
            let s = o2(self, op::SHIFT_RIGHT_LOGICAL, x, off);
            let one = k(self, 1);
            let m = o2(self, op::SHIFT_LEFT_LOGICAL, one, w);
            let m = o2(self, op::I_SUB, m, one);
            let r = o2(self, op::BITWISE_AND, s, m);
            sel(self, wide, s, r)
        }
    }

    /// The bit index of the lowest set bit, or all ones for zero.
    pub(super) fn lsb(&mut self, a: u32) -> u32 {
        self.ext(self.u32t, glsl::FIND_I_LSB, &[a])
    }

    /// Zeros above the highest set bit, or all ones for zero.
    pub(super) fn clz(&mut self, a: u32) -> u32 {
        let m = self.ext(self.u32t, glsl::FIND_U_MSB, &[a]);
        let k = self.cu(31);
        let r = self.op(op::I_SUB, k, m);
        let z = self.testk(op::I_EQUAL, a, 0);
        let all = self.cu(u32::MAX);
        self.sel(z, all, r)
    }

    /// Bits equal to the sign bit after it, or all ones when every bit is.
    pub(super) fn cls(&mut self, a: u32) -> u32 {
        let neg = self.testk(op::S_LESS_THAN, a, 0);
        let n = self.not(a);
        let x = self.sel(neg, n, a);
        self.clz(x)
    }

    fn lsb64(&mut self, a: u32) -> u32 {
        let lo = self.lo(a);
        let hi = self.hi(a);
        let l = self.lsb(lo);
        let h = self.lsb(hi);
        let h32 = self.opk(op::I_ADD, h, 32);
        let hz = self.testk(op::I_EQUAL, hi, 0);
        let all = self.cu(u32::MAX);
        let h = self.sel(hz, all, h32);
        let lz = self.testk(op::I_EQUAL, lo, 0);
        self.sel(lz, h, l)
    }

    fn clz64(&mut self, a: u32) -> u32 {
        let lo = self.lo(a);
        let hi = self.hi(a);
        let l = self.clz(lo);
        let h = self.clz(hi);
        let l32 = self.opk(op::I_ADD, l, 32);
        let lz = self.testk(op::I_EQUAL, lo, 0);
        let all = self.cu(u32::MAX);
        let l = self.sel(lz, all, l32);
        let hz = self.testk(op::I_EQUAL, hi, 0);
        self.sel(hz, l, h)
    }

    fn popcount64(&mut self, a: u32) -> u32 {
        let lo = self.lo(a);
        let hi = self.hi(a);
        let l = self.un(op::BIT_COUNT, lo);
        let h = self.un(op::BIT_COUNT, hi);
        self.op(op::I_ADD, l, h)
    }

    /// Bit `4q` set where nibble `q` of `a` is not zero.
    fn nibbles(&mut self, a: u32, wide: bool) -> u32 {
        let o2: fn(&mut Tx, u16, u32, u64) -> u32 = if wide {
            Tx::opk64
        } else {
            |t: &mut Tx, o: u16, a: u32, k: u64| t.opk(o, a, k as u32)
        };
        let opv: fn(&mut Tx, u16, u32, u32) -> u32 = if wide { Tx::op64 } else { Tx::op };
        let s = o2(self, op::SHIFT_RIGHT_LOGICAL, a, 1);
        let t = opv(self, op::BITWISE_OR, a, s);
        let s = o2(self, op::SHIFT_RIGHT_LOGICAL, t, 2);
        let t = opv(self, op::BITWISE_OR, t, s);
        o2(self, op::BITWISE_AND, t, 0x1111_1111_1111_1111)
    }

    /// Scalar ALU instructions; the branches and S_ENDPGM are the
    /// dispatch loop's.
    pub(super) fn salu(&mut self, i: &Inst) -> Res<()> {
        let name = i.name();
        let enc = i.encoding().name;
        if enc == "ENC_SOPP" {
            return match name {
                "S_NOP" | "S_WAITCNT" | "S_SLEEP" | "S_SETPRIO" | "S_CLAUSE"
                | "S_INST_PREFETCH" | "S_WAITCNT_DEPCTR" | "S_ICACHE_INV" | "S_INCPERFLEVEL"
                | "S_DECPERFLEVEL" => Ok(()),
                _ => unsupported(i, "SOPP"),
            };
        }
        if enc.starts_with("ENC_SOPK") || enc.starts_with("SOPK") {
            return self.sopk(i);
        }
        if enc.contains("SOPC") {
            return self.sopc(i);
        }
        if enc.contains("SOP1") {
            return self.sop1(i);
        }
        self.sop2(i)
    }

    fn sop2(&mut self, i: &Inst) -> Res<()> {
        let name = i.name();
        let d = self.field(i, "SDST")?;
        if name.ends_with("_B64") || name.ends_with("_I64") || name.ends_with("_U64") {
            return self.sop2_64(i, d);
        }
        let a = self.ssrc(i, "SSRC0")?;
        let b = self.ssrc(i, "SSRC1")?;
        let mut scc: Option<u32> = None;
        let r = match name {
            "S_ADD_U32" | "S_ADDC_U32" => {
                let x = self.zext(a);
                let y = self.zext(b);
                let mut s = self.op64(op::I_ADD, x, y);
                if name == "S_ADDC_U32" {
                    let c = self.scc();
                    let c = self.zext(c);
                    s = self.op64(op::I_ADD, s, c);
                }
                let h = self.hi(s);
                scc = Some(self.nz(h));
                self.lo(s)
            }
            "S_SUB_U32" => {
                scc = Some(self.test(op::U_LESS_THAN, a, b));
                self.op(op::I_SUB, a, b)
            }
            "S_SUBB_U32" => {
                let c = self.scc();
                let x = self.zext(a);
                let y = self.zext(b);
                let c64 = self.zext(c);
                let yc = self.op64(op::I_ADD, y, c64);
                scc = Some(self.test(op::U_GREATER_THAN, yc, x));
                let r = self.op(op::I_SUB, a, b);
                self.op(op::I_SUB, r, c)
            }
            "S_ADD_I32" | "S_SUB_I32" => {
                let add = name == "S_ADD_I32";
                let r = self.op(if add { op::I_ADD } else { op::I_SUB }, a, b);
                let ad = self.op(op::BITWISE_XOR, a, r);
                let other = if add {
                    self.op(op::BITWISE_XOR, b, r)
                } else {
                    self.op(op::BITWISE_XOR, a, b)
                };
                let ov = self.op(op::BITWISE_AND, ad, other);
                scc = Some(self.testk(op::S_LESS_THAN, ov, 0));
                r
            }
            "S_MIN_I32" | "S_MIN_U32" | "S_MAX_I32" | "S_MAX_U32" => {
                let o = match name {
                    "S_MIN_I32" => op::S_LESS_THAN,
                    "S_MIN_U32" => op::U_LESS_THAN,
                    "S_MAX_I32" => op::S_GREATER_THAN,
                    _ => op::U_GREATER_THAN,
                };
                let c = self.test(o, a, b);
                scc = Some(c);
                self.sel(c, a, b)
            }
            "S_CSELECT_B32" => {
                let s = self.scc();
                let c = self.nz(s);
                self.sel(c, a, b)
            }
            "S_AND_B32" | "S_OR_B32" | "S_XOR_B32" | "S_ANDN2_B32" | "S_ORN2_B32"
            | "S_NAND_B32" | "S_NOR_B32" | "S_XNOR_B32" => {
                let r = self.logic(name, a, b, false);
                scc = Some(self.nz(r));
                r
            }
            "S_LSHL_B32" | "S_LSHR_B32" | "S_ASHR_I32" => {
                let o = match name {
                    "S_LSHL_B32" => op::SHIFT_LEFT_LOGICAL,
                    "S_LSHR_B32" => op::SHIFT_RIGHT_LOGICAL,
                    _ => op::SHIFT_RIGHT_ARITHMETIC,
                };
                let n = self.opk(op::BITWISE_AND, b, 31);
                let r = self.op(o, a, n);
                scc = Some(self.nz(r));
                r
            }
            "S_BFM_B32" => self.bfm(a, b),
            "S_MUL_I32" => self.op(op::I_MUL, a, b),
            "S_BFE_U32" | "S_BFE_I32" => {
                let off = self.opk(op::BITWISE_AND, b, 31);
                let w = self.opk(op::SHIFT_RIGHT_LOGICAL, b, 16);
                let w = self.opk(op::BITWISE_AND, w, 0x7f);
                let r = self.bfe(a, off, w, name == "S_BFE_I32", 32);
                scc = Some(self.nz(r));
                r
            }
            "S_ABSDIFF_I32" => {
                let r = self.op(op::I_SUB, a, b);
                let r = self.abs_i32(r);
                scc = Some(self.nz(r));
                r
            }
            "S_LSHL1_ADD_U32" | "S_LSHL2_ADD_U32" | "S_LSHL3_ADD_U32" | "S_LSHL4_ADD_U32" => {
                let n = u64::from(name.as_bytes()[6] - b'0');
                let t = self.zext(a);
                let x = self.opk64(op::SHIFT_LEFT_LOGICAL, t, n);
                let y = self.zext(b);
                let s = self.op64(op::I_ADD, x, y);
                let h = self.hi(s);
                scc = Some(self.nz(h));
                self.lo(s)
            }
            "S_PACK_LL_B32_B16" => {
                let l = self.opk(op::BITWISE_AND, a, 0xffff);
                let h = self.opk(op::SHIFT_LEFT_LOGICAL, b, 16);
                self.op(op::BITWISE_OR, h, l)
            }
            "S_PACK_LH_B32_B16" => {
                let l = self.opk(op::BITWISE_AND, a, 0xffff);
                let h = self.opk(op::BITWISE_AND, b, 0xffff_0000);
                self.op(op::BITWISE_OR, h, l)
            }
            "S_PACK_HH_B32_B16" => {
                let l = self.opk(op::SHIFT_RIGHT_LOGICAL, a, 16);
                let h = self.opk(op::BITWISE_AND, b, 0xffff_0000);
                self.op(op::BITWISE_OR, h, l)
            }
            "S_MUL_HI_U32" | "S_MUL_HI_I32" => self.mul_hi(a, b, name == "S_MUL_HI_I32"),
            _ => return unsupported(i, "SOP2"),
        };
        self.set_sreg(d, r);
        if let Some(c) = scc {
            self.set_scc(c);
        }
        Ok(())
    }

    /// `((1 << width) - 1) << off` on 32 bits.
    pub(super) fn bfm(&mut self, width: u32, off: u32) -> u32 {
        let w = self.opk(op::BITWISE_AND, width, 31);
        let o = self.opk(op::BITWISE_AND, off, 31);
        let one = self.cu(1);
        let m = self.op(op::SHIFT_LEFT_LOGICAL, one, w);
        let m = self.op(op::I_SUB, m, one);
        self.op(op::SHIFT_LEFT_LOGICAL, m, o)
    }

    pub(super) fn abs_i32(&mut self, a: u32) -> u32 {
        let z = self.cu(0);
        let n = self.op(op::I_SUB, z, a);
        let neg = self.testk(op::S_LESS_THAN, a, 0);
        self.sel(neg, n, a)
    }

    /// The high half of the 64-bit product.
    pub(super) fn mul_hi(&mut self, a: u32, b: u32, signed: bool) -> u32 {
        let (x, y) = if signed {
            (self.sext(a), self.sext(b))
        } else {
            (self.zext(a), self.zext(b))
        };
        let p = self.op64(op::I_MUL, x, y);
        self.hi(p)
    }

    /// The bitwise operations by their SALU names (B32 or B64).
    fn logic(&mut self, name: &str, a: u32, b: u32, wide: bool) -> u32 {
        let opv = if wide { Tx::op64 } else { Tx::op };
        let notv = if wide { Tx::not64 } else { Tx::not };
        logic(self, &name[2..name.len() - 4], a, b, opv, notv)
    }

    fn sop2_64(&mut self, i: &Inst, d: u32) -> Res<()> {
        let name = i.name();
        let (b_bits, _) = Tx::operand_bits(i, "SSRC1");
        let (a_bits, _) = Tx::operand_bits(i, "SSRC0");
        let a = if a_bits == 64 {
            self.ssrc64(i, "SSRC0")?
        } else {
            self.ssrc(i, "SSRC0")?
        };
        let b = if b_bits == 64 {
            self.ssrc64(i, "SSRC1")?
        } else {
            self.ssrc(i, "SSRC1")?
        };
        let mut scc = true;
        let r = match name {
            "S_CSELECT_B64" => {
                scc = false;
                let s = self.scc();
                let c = self.nz(s);
                self.sel64(c, a, b)
            }
            "S_AND_B64" | "S_OR_B64" | "S_XOR_B64" | "S_ANDN2_B64" | "S_ORN2_B64"
            | "S_NAND_B64" | "S_NOR_B64" | "S_XNOR_B64" => self.logic(name, a, b, true),
            "S_LSHL_B64" | "S_LSHR_B64" | "S_ASHR_I64" => {
                let o = match name {
                    "S_LSHL_B64" => op::SHIFT_LEFT_LOGICAL,
                    "S_LSHR_B64" => op::SHIFT_RIGHT_LOGICAL,
                    _ => op::SHIFT_RIGHT_ARITHMETIC,
                };
                let n = self.opk(op::BITWISE_AND, b, 63);
                let n = self.zext(n);
                self.op64(o, a, n)
            }
            "S_BFM_B64" => {
                scc = false;
                let w = self.opk(op::BITWISE_AND, a, 63);
                let w = self.zext(w);
                let o = self.opk(op::BITWISE_AND, b, 63);
                let o = self.zext(o);
                let one = self.cu64(1);
                let m = self.op64(op::SHIFT_LEFT_LOGICAL, one, w);
                let m = self.op64(op::I_SUB, m, one);
                self.op64(op::SHIFT_LEFT_LOGICAL, m, o)
            }
            "S_BFE_U64" | "S_BFE_I64" => {
                let off = self.opk(op::BITWISE_AND, b, 63);
                let w = self.opk(op::SHIFT_RIGHT_LOGICAL, b, 16);
                let w = self.opk(op::BITWISE_AND, w, 0x7f);
                self.bfe(a, off, w, name == "S_BFE_I64", 64)
            }
            _ => return unsupported(i, "SOP2"),
        };
        self.set_sreg64(i, d, r)?;
        if scc {
            let c = self.nz64(r);
            self.set_scc(c);
        }
        Ok(())
    }

    fn sop1(&mut self, i: &Inst) -> Res<()> {
        let name = i.name();
        let d = self.field(i, "SDST")?;
        if name.contains("SAVEEXEC") || name.contains("WREXEC") {
            return self.saveexec(i, d);
        }
        let (a_bits, _) = Tx::operand_bits(i, "SSRC0");
        let (d_bits, _) = Tx::operand_bits(i, "SDST");
        let a = if a_bits == 64 {
            self.ssrc64(i, "SSRC0")?
        } else {
            self.ssrc(i, "SSRC0")?
        };
        let mut scc: Option<u32> = None;
        let r = match name {
            "S_MOV_B32" | "S_MOV_B64" => a,
            "S_CMOV_B32" => {
                let old = self.sreg(d);
                let s = self.scc();
                let c = self.nz(s);
                self.sel(c, a, old)
            }
            "S_CMOV_B64" => {
                let old = self.scode64(i, d, false)?;
                let s = self.scc();
                let c = self.nz(s);
                self.sel64(c, a, old)
            }
            "S_NOT_B32" => {
                let r = self.not(a);
                scc = Some(self.nz(r));
                r
            }
            "S_NOT_B64" => {
                let r = self.not64(a);
                scc = Some(self.nz64(r));
                r
            }
            "S_WQM_B32" | "S_WQM_B64" => {
                let wide = a_bits == 64;
                let t = self.nibbles(a, wide);
                let r = if wide {
                    self.opk64(op::I_MUL, t, 15)
                } else {
                    self.opk(op::I_MUL, t, 15)
                };
                scc = Some(if wide { self.nz64(r) } else { self.nz(r) });
                r
            }
            "S_BREV_B32" => self.un(op::BIT_REVERSE, a),
            "S_BREV_B64" => {
                let lo = self.lo(a);
                let hi = self.hi(a);
                let l = self.un(op::BIT_REVERSE, lo);
                let h = self.un(op::BIT_REVERSE, hi);
                self.pair(h, l)
            }
            "S_BCNT0_I32_B32" | "S_BCNT1_I32_B32" | "S_BCNT0_I32_B64" | "S_BCNT1_I32_B64" => {
                let ones = if a_bits == 64 {
                    self.popcount64(a)
                } else {
                    self.un(op::BIT_COUNT, a)
                };
                let r = if name.starts_with("S_BCNT0") {
                    let n = self.cu(u32::from(a_bits));
                    self.op(op::I_SUB, n, ones)
                } else {
                    ones
                };
                scc = Some(self.nz(r));
                r
            }
            "S_FF0_I32_B32" => {
                let n = self.not(a);
                self.lsb(n)
            }
            "S_FF1_I32_B32" => self.lsb(a),
            "S_FF0_I32_B64" => {
                let n = self.not64(a);
                self.lsb64(n)
            }
            "S_FF1_I32_B64" => self.lsb64(a),
            "S_FLBIT_I32_B32" => self.clz(a),
            "S_FLBIT_I32_B64" => self.clz64(a),
            "S_FLBIT_I32" => self.cls(a),
            "S_FLBIT_I32_I64" => {
                let neg = self.testk64(op::S_LESS_THAN, a, 0);
                let n = self.not64(a);
                let x = self.sel64(neg, n, a);
                self.clz64(x)
            }
            "S_SEXT_I32_I8" | "S_SEXT_I32_I16" => {
                let n = if name.ends_with("I8") { 24 } else { 16 };
                let l = self.opk(op::SHIFT_LEFT_LOGICAL, a, n);
                self.opk(op::SHIFT_RIGHT_ARITHMETIC, l, n)
            }
            "S_BITSET0_B32" | "S_BITSET1_B32" => {
                let old = self.sreg(d);
                let n = self.opk(op::BITWISE_AND, a, 31);
                let one = self.cu(1);
                let m = self.op(op::SHIFT_LEFT_LOGICAL, one, n);
                if name == "S_BITSET0_B32" {
                    let nm = self.not(m);
                    self.op(op::BITWISE_AND, old, nm)
                } else {
                    self.op(op::BITWISE_OR, old, m)
                }
            }
            "S_BITSET0_B64" | "S_BITSET1_B64" => {
                let old = self.scode64(i, d, false)?;
                let n = self.opk(op::BITWISE_AND, a, 63);
                let n = self.zext(n);
                let one = self.cu64(1);
                let m = self.op64(op::SHIFT_LEFT_LOGICAL, one, n);
                if name == "S_BITSET0_B64" {
                    let nm = self.not64(m);
                    self.op64(op::BITWISE_AND, old, nm)
                } else {
                    self.op64(op::BITWISE_OR, old, m)
                }
            }
            "S_QUADMASK_B32" | "S_QUADMASK_B64" => {
                let wide = a_bits == 64;
                let t = self.nibbles(a, wide);
                let t = if wide { t } else { self.zext(t) };
                let mut r = self.cu64(0);
                for q in 0..u64::from(a_bits / 4) {
                    let s = self.opk64(op::SHIFT_RIGHT_LOGICAL, t, 4 * q);
                    let s = self.opk64(op::BITWISE_AND, s, 1);
                    let s = self.opk64(op::SHIFT_LEFT_LOGICAL, s, q);
                    r = self.op64(op::BITWISE_OR, r, s);
                }
                scc = Some(self.nz64(r));
                if wide { r } else { self.lo(r) }
            }
            "S_ABS_I32" => {
                let r = self.abs_i32(a);
                scc = Some(self.nz(r));
                r
            }
            "S_BITREPLICATE_B64_B32" => {
                let x = self.zext(a);
                let mut r = self.cu64(0);
                for b in 0..32u64 {
                    let s = self.opk64(op::SHIFT_RIGHT_LOGICAL, x, b);
                    let s = self.opk64(op::BITWISE_AND, s, 1);
                    let s = self.opk64(op::SHIFT_LEFT_LOGICAL, s, 2 * b);
                    r = self.op64(op::BITWISE_OR, r, s);
                }
                let up = self.opk64(op::SHIFT_LEFT_LOGICAL, r, 1);
                self.op64(op::BITWISE_OR, r, up)
            }
            _ => return unsupported(i, "SOP1"),
        };
        if d_bits == 64 {
            self.set_sreg64(i, d, r)?;
        } else {
            self.set_sreg(d, r);
        }
        if let Some(c) = scc {
            self.set_scc(c);
        }
        Ok(())
    }

    /// The SAVEEXEC and WREXEC forms: EXEC_LO (B32) or EXEC (B64) becomes
    /// the operation of S0 and EXEC; D gets the old EXEC (SAVEEXEC) or the
    /// new one (WREXEC); SCC = EXEC != 0.
    fn saveexec(&mut self, i: &Inst, d: u32) -> Res<()> {
        let name = i.name();
        let wide = name.ends_with("_B64");
        let (s, e) = if wide {
            let s = self.ssrc64(i, "SSRC0")?;
            let e = self.scode64(i, EXEC_LO, false)?;
            (s, e)
        } else {
            let s = self.ssrc(i, "SSRC0")?;
            let e = self.sreg(EXEC_LO);
            (s, e)
        };
        let opv = if wide { Tx::op64 } else { Tx::op };
        let notv = if wide { Tx::not64 } else { Tx::not };
        let base = name
            .trim_start_matches("S_")
            .split('_')
            .next()
            .unwrap_or("");
        let new = match base {
            "AND" => opv(self, op::BITWISE_AND, s, e),
            "OR" => opv(self, op::BITWISE_OR, s, e),
            "XOR" => opv(self, op::BITWISE_XOR, s, e),
            "ANDN2" => {
                let ne = notv(self, e);
                opv(self, op::BITWISE_AND, s, ne)
            }
            "ORN2" => {
                let ne = notv(self, e);
                opv(self, op::BITWISE_OR, s, ne)
            }
            "NAND" | "NOR" | "XNOR" => {
                let o = match base {
                    "NAND" => op::BITWISE_AND,
                    "NOR" => op::BITWISE_OR,
                    _ => op::BITWISE_XOR,
                };
                let r = opv(self, o, s, e);
                notv(self, r)
            }
            "ANDN1" => {
                let ns = notv(self, s);
                opv(self, op::BITWISE_AND, ns, e)
            }
            "ORN1" => {
                let ns = notv(self, s);
                opv(self, op::BITWISE_OR, ns, e)
            }
            _ => return unsupported(i, "SOP1"),
        };
        let saved = if name.contains("WREXEC") { new } else { e };
        if wide {
            self.set_sreg64(i, d, saved)?;
            self.set_sreg64(i, EXEC_LO, new)?;
            let c = self.nz64(new);
            self.set_scc(c);
        } else {
            self.set_sreg(d, saved);
            self.set_sreg(EXEC_LO, new);
            let c = self.nz(new);
            self.set_scc(c);
        }
        Ok(())
    }

    fn sopk(&mut self, i: &Inst) -> Res<()> {
        let name = i.name();
        let d = self.field(i, "SDST")?;
        let k = self.field(i, "SIMM16")?;
        let ks = k as u16 as i16 as i32 as u32;
        match name {
            "S_MOVK_I32" => {
                let v = self.cu(ks);
                self.set_sreg(d, v);
            }
            "S_VERSION" | "S_WAITCNT_VSCNT" | "S_WAITCNT_VMCNT" | "S_WAITCNT_EXPCNT"
            | "S_WAITCNT_LGKMCNT" => {}
            "S_CMOVK_I32" => {
                let old = self.sreg(d);
                let s = self.scc();
                let c = self.nz(s);
                let v = self.cu(ks);
                let r = self.sel(c, v, old);
                self.set_sreg(d, r);
            }
            "S_ADDK_I32" => {
                let old = self.sreg(d);
                let kv = self.cu(ks);
                let r = self.op(op::I_ADD, old, kv);
                let x = self.op(op::BITWISE_XOR, old, r);
                let y = self.op(op::BITWISE_XOR, kv, r);
                let ov = self.op(op::BITWISE_AND, x, y);
                let c = self.testk(op::S_LESS_THAN, ov, 0);
                self.set_sreg(d, r);
                self.set_scc(c);
            }
            "S_MULK_I32" => {
                let old = self.sreg(d);
                let r = self.opk(op::I_MUL, old, ks);
                self.set_sreg(d, r);
            }
            _ if name.starts_with("S_CMPK_") => {
                let a = self.sreg(d);
                let signed = name.ends_with("_I32");
                let kv = self.cu(if signed { ks } else { k & 0xffff });
                let o = cmp_op(&name[7..9], signed);
                let Some(o) = o else {
                    return unsupported(i, "SOPK");
                };
                let c = self.test(o, a, kv);
                self.set_scc(c);
            }
            _ => return unsupported(i, "SOPK"),
        }
        Ok(())
    }

    fn sopc(&mut self, i: &Inst) -> Res<()> {
        let name = i.name();
        let c = match name {
            "S_CMP_EQ_U64" | "S_CMP_LG_U64" => {
                let a = self.ssrc64(i, "SSRC0")?;
                let b = self.ssrc64(i, "SSRC1")?;
                let o = if name == "S_CMP_EQ_U64" {
                    op::I_EQUAL
                } else {
                    op::I_NOT_EQUAL
                };
                self.test(o, a, b)
            }
            "S_BITCMP0_B64" | "S_BITCMP1_B64" => {
                let a = self.ssrc64(i, "SSRC0")?;
                let b = self.ssrc(i, "SSRC1")?;
                let n = self.opk(op::BITWISE_AND, b, 63);
                let n = self.zext(n);
                let s = self.op64(op::SHIFT_RIGHT_LOGICAL, a, n);
                let s = self.opk64(op::BITWISE_AND, s, 1);
                let want = u64::from(name == "S_BITCMP1_B64");
                self.testk64(op::I_EQUAL, s, want)
            }
            "S_BITCMP0_B32" | "S_BITCMP1_B32" => {
                let a = self.ssrc(i, "SSRC0")?;
                let b = self.ssrc(i, "SSRC1")?;
                let n = self.opk(op::BITWISE_AND, b, 31);
                let s = self.op(op::SHIFT_RIGHT_LOGICAL, a, n);
                let s = self.opk(op::BITWISE_AND, s, 1);
                self.testk(op::I_EQUAL, s, u32::from(name == "S_BITCMP1_B32"))
            }
            _ if name.starts_with("S_CMP_") && name.len() == 12 => {
                let a = self.ssrc(i, "SSRC0")?;
                let b = self.ssrc(i, "SSRC1")?;
                let Some(o) = cmp_op(&name[6..8], name.ends_with("_I32")) else {
                    return unsupported(i, "SOPC");
                };
                self.test(o, a, b)
            }
            _ => return unsupported(i, "SOPC"),
        };
        self.set_scc(c);
        Ok(())
    }
}

/// The SPIR-V comparison of a two-letter compare name.
pub(crate) fn cmp_op(cmp: &str, signed: bool) -> Option<u16> {
    Some(match (cmp, signed) {
        ("EQ", _) => op::I_EQUAL,
        ("LG" | "NE", _) => op::I_NOT_EQUAL,
        ("GT", true) => op::S_GREATER_THAN,
        ("GE", true) => op::S_GREATER_THAN_EQUAL,
        ("LT", true) => op::S_LESS_THAN,
        ("LE", true) => op::S_LESS_THAN_EQUAL,
        ("GT", false) => op::U_GREATER_THAN,
        ("GE", false) => op::U_GREATER_THAN_EQUAL,
        ("LT", false) => op::U_LESS_THAN,
        ("LE", false) => op::U_LESS_THAN_EQUAL,
        _ => return None,
    })
}

/// The same operation order for emission and the concrete Wave64 proof.
pub(super) fn logic<C, V: Copy>(
    ctx: &mut C,
    base: &str,
    a: V,
    b: V,
    opv: fn(&mut C, u16, V, V) -> V,
    notv: fn(&mut C, V) -> V,
) -> V {
    match base {
        "AND" => opv(ctx, op::BITWISE_AND, a, b),
        "OR" => opv(ctx, op::BITWISE_OR, a, b),
        "XOR" => opv(ctx, op::BITWISE_XOR, a, b),
        "ANDN2" => {
            let nb = notv(ctx, b);
            opv(ctx, op::BITWISE_AND, a, nb)
        }
        "ORN2" => {
            let nb = notv(ctx, b);
            opv(ctx, op::BITWISE_OR, a, nb)
        }
        "NAND" => {
            let r = opv(ctx, op::BITWISE_AND, a, b);
            notv(ctx, r)
        }
        "NOR" => {
            let r = opv(ctx, op::BITWISE_OR, a, b);
            notv(ctx, r)
        }
        _ => {
            let r = opv(ctx, op::BITWISE_XOR, a, b);
            notv(ctx, r)
        }
    }
}
