use super::{Inst, Res, raw::Reads, unsupported};
use crate::cfg::vertex_tables::matrix_alu;

#[derive(Default)]
pub(super) struct Matrix {
    pub count: u32,
    scalar: u128,
    pending: u128,
}

impl Matrix {
    pub fn wait(&mut self, i: &Inst) {
        if i.name() == "S_WAITCNT" && i.raw[0] & 0x3f00 == 0 {
            self.scalar |= self.pending;
            self.pending = 0;
        }
    }

    pub fn ready_constant_words(&self, expected: u32) -> Option<u128> {
        (self.count == expected && self.pending == 0).then_some(self.scalar)
    }

    pub fn parameter_mad(&self, i: &Inst) -> bool {
        if self.scalar != 0xffff << 36 {
            return false;
        }
        let Some((dst, [Some(a), Some(b), Some(36..=51)])) = matrix_alu(i) else {
            return false;
        };
        let vector = 256 + dst as u32;
        ((36..=51).contains(&a) && b == vector) || ((36..=51).contains(&b) && a == vector)
    }

    pub fn consume(
        &mut self,
        i: &Inst,
        constants: u32,
        first_free: u32,
        reads: &Reads,
        defined: &mut [bool; 256],
    ) -> Res<bool> {
        if matches!(
            i.name(),
            "S_LOAD_DWORDX4" | "S_LOAD_DWORDX8" | "S_LOAD_DWORDX16"
        ) {
            let offset = 64 * self.count;
            let dst = (i.raw[0] >> 6) & 127;
            let (words, opcode) = match i.name() {
                "S_LOAD_DWORDX4" => (4, 0xf408_0034),
                "S_LOAD_DWORDX8" => (8, 0xf40c_0034),
                _ => (16, 0xf410_0034),
            };
            if self.count >= constants
                || i.raw[0] & !0x1fc0 != opcode
                || i.raw[1] != 0xfa00_0000 | offset
                || !dst.is_multiple_of(4)
                || dst < first_free
                || dst + words > 104
            {
                return unsupported(i, "NGG normalized constant range");
            }
            let span = ((1u128 << words) - 1) << dst;
            if self.pending & span != 0 {
                return unsupported(i, "NGG pending constant overlap");
            }
            self.scalar &= !span;
            self.pending |= span;
            self.count += 1;
            return Ok(true);
        }
        let Some((dst, src)) = matrix_alu(i) else {
            return Ok(false);
        };
        let available = |r| !reads.vector_pending(r);
        if reads.window.is_none()
            || !available(dst)
            || !src.into_iter().flatten().all(|reg| match reg {
                0..=103 => self.scalar & (1 << reg) != 0,
                128..=208 | 240..=248 => true,
                256..=511 => defined[reg as usize - 256] && available(reg as usize - 256),
                _ => false,
            })
        {
            return unsupported(i, "NGG constant ALU operand or pending fetch");
        }
        defined[dst] = true;
        Ok(true)
    }
}
