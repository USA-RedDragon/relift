use super::{Res, Tx, glsl, op, unsupported};
use crate::lower::{PS5_COS_TABLE_BASE, Stage};
use crate::{Inst, Isa};

const ONE: u32 = 0x3f80_0000;
const INF: u32 = 0x7f80_0000;
const MIN_PHASE: u32 = 0x3780_0000;
const MANTISSA: u32 = 0x7f_ffff;
const ROWS: u32 = PS5_COS_TABLE_BASE + 3;
const HEADERS: u32 = ROWS + 3 * 15;
const DATA: u32 = HEADERS + 3 * 39_041;

impl Tx {
    pub(super) fn cos(&mut self, i: &Inst) -> Res<()> {
        let src = i.field("SRC0").unwrap_or(0);
        if i.isa != Isa::Ps5
            || i.encoding().name != "ENC_VOP1"
            || !(256..512).contains(&src)
            || self.stage != Stage::Compute
            || self.waves.is_none()
            || !self.guarded
            || !self.wave64
            || self.half_mode != 0xc0
            || self.ieee
        {
            return unsupported(
                i,
                "requires guarded live-v2 wave64 compute VOP1 VGPR, FLOAT_MODE 0xc0 and IEEE off",
            );
        }
        let dst = i.field("VDST").unwrap_or(0);
        let exec = self.sreg(super::EXEC_LO);
        self.lanes(exec, |t, lane| {
            let src = t.vreg(src - 256, lane);
            let result = t.cos_bits(src);
            t.set_vreg(dst, lane, result);
            Ok(())
        })
    }

    fn cos_bank(&mut self, phase: u32) -> u32 {
        let (table, base) = if self.gfx_trig {
            (self.pixel_math_table(), crate::lower::LOGEXP_WORDS)
        } else {
            (self.ps5_table(), 0)
        };
        let row = self.opk(op::SHIFT_RIGHT_LOGICAL, phase, 23);
        let row = self.opk(op::I_MUL, row, 3);
        let row = self.opk(op::I_ADD, row, base + ROWS - 111 * 3);
        let [first, log_n, quant] = [0, 1, 2].map(|k| {
            let index = self.opk(op::I_ADD, row, k);
            self.ps5_table_word(table, index)
        });
        let fraction = self.opk(op::BITWISE_AND, phase, MANTISSA);
        let index = self.op(op::SHIFT_RIGHT_LOGICAL, fraction, quant);
        let block = self.op(op::SHIFT_RIGHT_LOGICAL, index, log_n);
        let block = self.op(op::I_ADD, block, first);
        let block = self.opk(op::I_MUL, block, 3);
        let [origin, slope, meta] = [0, 1, 2].map(|k| {
            let index = self.opk(op::I_ADD, block, base + HEADERS + k);
            self.ps5_table_word(table, index)
        });
        let one = self.cu(1);
        let size = self.op(op::SHIFT_LEFT_LOGICAL, one, log_n);
        let mask = self.opk(op::I_SUB, size, 1);
        let item = self.op(op::BITWISE_AND, index, mask);
        let width = self.opk(op::SHIFT_RIGHT_LOGICAL, meta, 27);
        let offset = self.opk(op::BITWISE_AND, meta, 0x07ff_ffff);
        let literal = self.testk(op::I_EQUAL, width, 31);
        let stride = self.selk_keep(literal, 32, width);
        let distance = self.op(op::I_MUL, stride, item);
        let bit = self.op(op::I_ADD, offset, distance);
        let shift = self.opk(op::BITWISE_AND, bit, 31);
        let index = self.opk(op::SHIFT_RIGHT_LOGICAL, bit, 5);
        let index = self.opk(op::I_ADD, index, base + DATA);
        let low = self.ps5_table_word(table, index);
        let span = self.op(op::I_ADD, shift, width);
        let crosses = self.testk(op::U_GREATER_THAN, span, 32);
        let next = self.opk(op::I_ADD, index, 1);
        let next = self.sel(crosses, next, index);
        let high = self.ps5_table_word(table, next);
        let zero = self.cu(0);
        let inverse = self.op(op::I_SUB, zero, shift);
        let inverse = self.opk(op::BITWISE_AND, inverse, 31);
        let tail = self.op(op::SHIFT_LEFT_LOGICAL, high, inverse);
        let tail = self.sel(crosses, tail, zero);
        let low_shifted = self.op(op::SHIFT_RIGHT_LOGICAL, low, shift);
        let window = self.op(op::BITWISE_OR, low_shifted, tail);
        let mask = self.op(op::SHIFT_LEFT_LOGICAL, one, width);
        let mask = self.opk(op::I_SUB, mask, 1);
        let residual = self.op(op::BITWISE_AND, window, mask);
        let product = self.op(op::I_MUL, slope, item);
        let predicted = self.op(op::SHIFT_RIGHT_ARITHMETIC, product, log_n);
        let predicted = self.op(op::I_ADD, predicted, origin);
        let packed = self.op(op::I_ADD, predicted, residual);
        self.sel(literal, low, packed)
    }

    pub(in crate::lower) fn cos_bits(&mut self, raw: u32) -> u32 {
        if let Some(call) = self.outline(crate::lower::tx::projected::Exact::Cos, raw) {
            self.ps5_table();
            return call;
        }
        let mag = self.opk(op::BITWISE_AND, raw, 0x7fff_ffff);
        let expo = self.opk(op::SHIFT_RIGHT_LOGICAL, mag, 23);
        let has_halves = self.testk(op::U_GREATER_THAN_EQUAL, expo, 126);
        let beyond = self.testk(op::U_GREATER_THAN_EQUAL, expo, 150);
        let phase_expo = self.selk_keep(beyond, 149, expo);
        let max = self.cu(149);
        let phase_expo = self.sel(has_halves, phase_expo, max);
        let count = self.op(op::I_SUB, max, phase_expo);
        let mant = self.opk(op::BITWISE_AND, mag, MANTISSA);
        let mant = self.opk(op::BITWISE_OR, mant, 0x80_0000);
        let one = self.cu(1);
        let mask = self.op(op::SHIFT_LEFT_LOGICAL, one, count);
        let mask = self.opk(op::I_SUB, mask, 1);
        let remainder = self.op(op::BITWISE_AND, mant, mask);
        let half = self.op(op::SHIFT_RIGHT_LOGICAL, mant, count);
        let half = self.opk(op::SHIFT_LEFT_LOGICAL, half, 31);
        let zero = self.cu(0);
        let half = self.sel(has_halves, half, zero);
        let empty = self.testk(op::I_EQUAL, remainder, 0);
        let safe = self.selk_keep(empty, 1, remainder);
        let msb = self.ext(self.u32t, glsl::FIND_U_MSB, &[safe]);
        let mantissa_bits = self.cu(23);
        let shift = self.op(op::I_SUB, mantissa_bits, msb);
        let significand = self.op(op::SHIFT_LEFT_LOGICAL, remainder, shift);
        let significand = self.opk(op::BITWISE_AND, significand, MANTISSA);
        let exponent = self.op(op::I_ADD, phase_expo, msb);
        let exponent = self.opk(op::I_SUB, exponent, 23);
        let exponent = self.opk(op::SHIFT_LEFT_LOGICAL, exponent, 23);
        let phase = self.op(op::BITWISE_OR, exponent, significand);
        let phase = self.selk_keep(empty, 0, phase);
        let phase = self.sel(has_halves, phase, mag);
        let small = self.testk(op::U_LESS_THAN, phase, MIN_PHASE);
        let sample = self.selk_keep(small, MIN_PHASE, phase);
        let y = self.cos_bank(sample);
        let y = self.selk_keep(small, ONE, y);
        let signed = self.op(op::BITWISE_XOR, y, half);
        let at_axis = self.testk(op::I_EQUAL, y, 0);
        let y = self.selk_keep(at_axis, 0, signed);
        let y = self.selk_keep(beyond, ONE, y);
        let inf = self.testk(op::I_EQUAL, mag, INF);
        let y = self.selk_keep(inf, 0xffc0_0000, y);
        let nan = self.testk(op::U_GREATER_THAN, mag, INF);
        self.sel(nan, raw, y)
    }
}
