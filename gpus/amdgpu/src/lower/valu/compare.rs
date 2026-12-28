//! RDNA 2 Table 61 predicates. Bit keys preserve the guest format, even
//! when host half or double arithmetic and denormal controls are absent.

use super::{Inst, Res, Tx, unsupported};
use relift_gpu_nv::spirv::op;

pub(in crate::lower) fn accepts(i: &Inst) -> bool {
    i.isa == crate::Isa::Ps5
        && i.name().starts_with("V_CMP")
        && matches!(
            i.name().rsplit('_').next(),
            Some("I16" | "U16" | "F16" | "F64")
        )
}

impl Tx {
    fn compare_key(&mut self, v: u32, half: bool) -> (u32, u32) {
        let (sign, normal, infinity) = constants(half);
        let mag = self.opk64(op::BITWISE_AND, v, sign - 1);
        let nan = self.testk64(op::U_GREATER_THAN, mag, infinity);
        let neg = self.testk64(op::U_GREATER_THAN_EQUAL, v, sign);
        let pos = self.opk64(op::BITWISE_OR, mag, sign);
        let negative = self.opk64(op::BITWISE_XOR, mag, sign - 1);
        let key = self.sel64(neg, negative, pos);
        let zero = self.cu64(sign);
        let threshold = if self.half_mode & 64 != 0 { 1 } else { normal };
        let tiny = self.testk64(op::U_LESS_THAN, mag, threshold);
        (self.sel64(tiny, zero, key), nan)
    }

    fn compare_class(&mut self, a: u32, mask: u32, half: bool) -> u32 {
        let (sign, normal, infinity) = constants(half);
        let mag = self.opk64(op::BITWISE_AND, a, sign - 1);
        let neg = self.testk64(op::U_GREATER_THAN_EQUAL, a, sign);
        let zero = self.selk(neg, 5, 6);
        let denorm = self.selk(neg, 4, 7);
        let finite = self.selk(neg, 3, 8);
        let inf = self.selk(neg, 2, 9);
        let quiet = self.testk64(op::U_GREATER_THAN_EQUAL, mag, infinity + normal / 2);
        let nan = self.selk(quiet, 1, 0);
        let tiny = self.testk64(op::U_LESS_THAN, mag, normal);
        let small = self.sel(tiny, denorm, finite);
        let nz = self.nz64(mag);
        let number = self.sel(nz, small, zero);
        let huge = self.testk64(op::I_EQUAL, mag, infinity);
        let ordered = self.sel(huge, inf, number);
        let unordered = self.testk64(op::U_GREATER_THAN, mag, infinity);
        let idx = self.sel(unordered, nan, ordered);
        let shifted = self.op(op::SHIFT_RIGHT_LOGICAL, mask, idx);
        let bit = self.opk(op::BITWISE_AND, shifted, 1);
        self.nz(bit)
    }

    pub(super) fn compare_float(&mut self, i: &Inst, cmp: &str, half: bool, x: &[u32]) -> Res<u32> {
        let source = |t: &mut Tx, k: usize| {
            let raw = if half {
                let value = t.opk(op::BITWISE_AND, x[k], 0xffff);
                t.zext(value)
            } else {
                x[k]
            };
            let sign = constants(half).0;
            let (abs, neg) = if i.encoding().name.contains("SDWA") {
                let mods = i.raw[1] >> (16 + 8 * k);
                (mods & 32 != 0, mods & 16 != 0)
            } else {
                let bit = 1 << k;
                (
                    i.field("ABS").unwrap_or(0) & bit != 0,
                    i.field("NEG").unwrap_or(0) & bit != 0,
                )
            };
            let v = if abs {
                t.opk64(op::BITWISE_AND, raw, sign - 1)
            } else {
                raw
            };
            if neg {
                t.opk64(op::BITWISE_XOR, v, sign)
            } else {
                v
            }
        };
        let a = source(self, 0);
        if cmp == "CLASS" {
            return Ok(self.compare_class(a, x[1], half));
        }
        let b = source(self, 1);
        let (ka, na) = self.compare_key(a, half);
        let (kb, nb) = self.compare_key(b, half);
        let unordered = self.or_b(na, nb);
        let ordered = self.not_b(unordered);
        let operation = match cmp {
            "LT" | "NGE" => op::U_LESS_THAN,
            "LE" | "NGT" => op::U_LESS_THAN_EQUAL,
            "EQ" | "NLG" => op::I_EQUAL,
            "GT" | "NLE" => op::U_GREATER_THAN,
            "GE" | "NLT" => op::U_GREATER_THAN_EQUAL,
            "LG" | "NEQ" => op::I_NOT_EQUAL,
            "O" => return Ok(ordered),
            "U" => return Ok(unordered),
            "TRU" => return Ok(self.m.c_bool(true)),
            _ => return unsupported(i, "floating comparison"),
        };
        let relation = self.test(operation, ka, kb);
        Ok(if cmp.starts_with('N') {
            self.or_b(unordered, relation)
        } else {
            self.and_b(ordered, relation)
        })
    }
}

fn constants(half: bool) -> (u64, u64, u64) {
    if half {
        (1 << 15, 1 << 10, 31 << 10)
    } else {
        (1 << 63, 1 << 52, 2047 << 52)
    }
}
