use super::{Res, Tx, op, unsupported};
use crate::lower::{LOGEXP_WORDS, PS5_COS_TABLE_WORDS, PS5_RSQ_TABLE_WORDS, Stage};
use crate::{Inst, Isa};

const BASE: u32 = LOGEXP_WORDS + PS5_RSQ_TABLE_WORDS + PS5_COS_TABLE_WORDS;

impl Tx {
    pub(super) fn graphics_trig(&mut self, i: &Inst) -> Res<()> {
        let src = i.field("SRC0").unwrap_or(0);
        if i.isa != Isa::Ps5
            || i.encoding().name != "ENC_VOP1"
            || !(256..512).contains(&src)
            || !matches!(self.stage, Stage::Pixel | Stage::Vertex)
            || !self.flush
            || self.half_mode != 0xc0
            || self.ieee
            || self.kat
        {
            return unsupported(
                i,
                "graphics trig needs VOP1 VGPR, FLOAT_MODE 0xc0 and IEEE off",
            );
        }
        self.trig_vop1(i, src)
    }

    pub(super) fn trig_vop1(&mut self, i: &Inst, src: u32) -> Res<()> {
        let dst = i.field("VDST").unwrap_or(0);
        let index = usize::from(i.name() == "V_COS_F32");
        self.pixel_math_table();
        if self.trig_fn[index] == 0 {
            self.trig_fn[index] = self.m.id();
        }
        let function = self.trig_fn[index];
        let exec = self.sreg(super::EXEC_LO);
        self.lanes(exec, |t, lane| {
            let raw = t.vreg(src - 256, lane);
            let bits = t.m.emit(57, t.u32t, &[function, raw]);
            t.set_vreg(dst, lane, bits);
            Ok(())
        })
    }

    pub(in crate::lower) fn emit_trig_functions(&mut self) {
        if self.trig_fn == [0; 2] {
            return;
        }
        let vars = self.m.suspend_vars();
        let ty = self.m.t_fn_args(self.u32t, &[self.u32t]);
        for (op_index, id) in self.trig_fn.into_iter().enumerate() {
            if id == 0 {
                continue;
            }
            self.m.emit_void(op::FUNCTION, &[self.u32t, id, 2, ty]);
            let param = self.m.id();
            self.m.emit_void(55, &[self.u32t, param]);
            let label = self.m.id();
            self.m.emit_void(op::LABEL, &[label]);
            let result = if op_index == 0 {
                self.sin_bits(param)
            } else {
                self.cos_bits(param)
            };
            self.m.emit_void(254, &[result]);
            self.m.emit_void(op::FUNCTION_END, &[]);
        }
        self.m.restore_vars(vars);
    }

    fn sin_bank(&mut self, phase: u32) -> u32 {
        let table = self.pixel_math_table();
        let row = self.opk(op::SHIFT_RIGHT_LOGICAL, phase, 23);
        let row = self.opk(op::I_MUL, row, 3);
        let [first, quant, bias] = [0, 1, 2].map(|k| {
            let index = self.opk(op::I_ADD, row, BASE + k);
            self.ps5_table_word(table, index)
        });
        let frac = self.opk(op::BITWISE_AND, phase, 0x7f_ffff);
        let index = self.op(op::SHIFT_RIGHT_LOGICAL, frac, quant);
        let item = self.opk(op::BITWISE_AND, index, 255);
        let block = self.opk(op::SHIFT_RIGHT_LOGICAL, index, 8);
        let block = self.opk(op::I_MUL, block, 3);
        let block = self.op(op::I_ADD, block, first);
        let [origin, slope, meta] = [0, 1, 2].map(|k| {
            let index = self.opk(op::I_ADD, block, BASE + k);
            self.ps5_table_word(table, index)
        });
        let width = self.opk(op::SHIFT_RIGHT_LOGICAL, meta, 27);
        let offset = self.opk(op::BITWISE_AND, meta, 0x07ff_ffff);
        let literal = self.testk(op::I_EQUAL, width, 31);
        let stride = self.selk_keep(literal, 32, width);
        let bit = self.op(op::I_MUL, stride, item);
        let shift = self.opk(op::BITWISE_AND, bit, 31);
        let word = self.opk(op::SHIFT_RIGHT_LOGICAL, bit, 5);
        let word = self.op(op::I_ADD, word, offset);
        let low = self.opk(op::I_ADD, word, BASE);
        let high = self.opk(op::I_ADD, word, BASE + 1);
        let low = self.ps5_table_word(table, low);
        let high = self.ps5_table_word(table, high);
        let one = self.cu(1);
        let mask = self.op(op::SHIFT_LEFT_LOGICAL, one, width);
        let mask = self.opk(op::I_SUB, mask, 1);
        let inverse = self.opk(op::BITWISE_XOR, shift, 31);
        let high = self.opk(op::SHIFT_LEFT_LOGICAL, high, 1);
        let high = self.op(op::SHIFT_LEFT_LOGICAL, high, inverse);
        let window = self.op(op::SHIFT_RIGHT_LOGICAL, low, shift);
        let window = self.op(op::BITWISE_OR, window, high);
        let residual = self.op(op::BITWISE_AND, window, mask);
        let product = self.op(op::I_MUL, slope, item);
        let predicted = self.opk(op::SHIFT_RIGHT_ARITHMETIC, product, 8);
        let predicted = self.op(op::I_ADD, predicted, origin);
        let packed = self.op(op::I_ADD, predicted, residual);
        let value = self.sel(literal, low, packed);
        self.op(op::I_ADD, value, bias)
    }

    fn sin_bits(&mut self, raw: u32) -> u32 {
        let mag = self.opk(op::BITWISE_AND, raw, 0x7fff_ffff);
        let expo = self.opk(op::SHIFT_RIGHT_LOGICAL, mag, 23);
        let folded = self.testk(op::U_GREATER_THAN_EQUAL, expo, 126);
        let beyond = self.testk(op::U_GREATER_THAN_EQUAL, expo, 150);
        let shift = self.opk(op::I_SUB, expo, 126);
        let shift = self.opk(op::BITWISE_AND, shift, 31);
        let mant = self.opk(op::BITWISE_OR, mag, 0x80_0000);
        let fixed = self.op(op::SHIFT_LEFT_LOGICAL, mant, shift);
        let half = self.opk(op::SHIFT_LEFT_LOGICAL, fixed, 8);
        let frac = self.opk(op::BITWISE_AND, fixed, 0x7f_ffff);
        let phase = self.opk(op::BITWISE_OR, frac, 0x3f00_0000);
        let phase = self.sel(folded, phase, mag);
        let value = self.sin_bank(phase);
        let sign = self.opk(op::BITWISE_AND, raw, 0x8000_0000);
        let half = self.opk(op::BITWISE_AND, half, 0x8000_0000);
        let inverted = self.op(op::BITWISE_XOR, sign, half);
        let sign = self.sel(folded, inverted, sign);
        let signed = self.op(op::BITWISE_XOR, sign, value);
        let empty = self.testk(op::I_EQUAL, frac, 0);
        let axis = self.and_b(folded, empty);
        let value = self.selk_keep(axis, 0, signed);
        let value = self.selk_keep(beyond, 0, value);
        let inf = self.testk(op::I_EQUAL, mag, 0x7f80_0000);
        let value = self.selk_keep(inf, 0xffc0_0000, value);
        let nan = self.testk(op::U_GREATER_THAN, mag, 0x7f80_0000);
        self.sel(nan, raw, value)
    }
}
