use super::{EXEC_LO, Inst, Res, Tx, op};

const WORKGROUP: u32 = 4;
const WORKGROUP_SCOPE: u32 = 2;
const WORKGROUP_ACQ_REL: u32 = 0x108;
const FUNCTION_PARAMETER: u16 = 55;
const FUNCTION_CALL: u16 = 57;
const RETURN_VALUE: u16 = 254;

#[derive(Clone, Copy)]
pub(in crate::lower) enum Exact {
    Flush,
    Log,
    Exp,
    Rsq,
    Cos,
}

#[derive(Default)]
pub(super) struct Projection {
    pub lane: u32,
    pub in_run: bool,
    scratch: u32,
    miss: Option<[u32; 4]>,
    pub ordinal: u32,
    functions: [u32; 5],
}

/// Only register-only operations whose sole effect is one VGPR write.
/// Mask producers must still initialize their inactive bits outside EXEC.
fn private_value(i: &Inst) -> bool {
    !i.encoding().name.contains("DPP")
        && matches!(
            i.name(),
            "V_MOV_B32"
                | "V_ADD_F32"
                | "V_MUL_F32"
                | "V_MIN_F32"
                | "V_MAX_F32"
                | "V_MADAK_F32"
                | "V_FMAAK_F32"
                | "V_FMAC_F32"
                | "V_FMA_F32"
                | "V_RSQ_F32"
                | "V_SQRT_F32"
                | "V_COS_F32"
                | "V_LOG_F32"
                | "V_EXP_F32"
        )
}

impl Tx {
    /// The caller limits the slice to the current basic block.
    pub(super) fn projected_run(&mut self, block: &[Inst], live: &[bool]) -> Res<usize> {
        let n = block
            .iter()
            .zip(live)
            .take_while(|(i, on)| **on && private_value(i))
            .count();
        if n < 2 {
            return Ok(0);
        }
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, _| {
            t.projection.as_mut().expect("projected run").in_run = true;
            for i in &block[..n] {
                t.inst(i)?;
            }
            t.projection.as_mut().expect("projected run").in_run = false;
            Ok(())
        })?;
        Ok(n)
    }

    pub(super) fn projected_inputs(&mut self, lane: u32, dimensions: [u32; 3], components: u32) {
        let ptr = self.m.t_ptr(WORKGROUP, self.u32t);
        let scratch = self.m.global(ptr, WORKGROUP);
        self.interface.push(scratch);
        let p = self.projection.as_mut().expect("projected inputs");
        p.lane = lane;
        p.scratch = scratch;
        let full = self.cu(u32::MAX);
        self.set_sreg(super::EXEC_LO, full);
        self.set_sreg(super::EXEC_LO + 1, full);
        let mut linear = lane;
        for (axis, dim) in dimensions
            .into_iter()
            .enumerate()
            .take(1 + components as usize)
        {
            let id = self.opk(op::U_MOD, linear, dim);
            self.set_vreg(axis as u32, lane, id);
            linear = self.opk(op::U_DIV, linear, dim);
        }
    }

    pub(super) fn lane_bit(&mut self, lo: u32, hi: u32, lane: u32) -> u32 {
        let word = self.lane_word(lo, hi, lane);
        let bit = self.bit_index(lane);
        let mask = self.op(op::SHIFT_RIGHT_LOGICAL, word, bit);
        self.opk(op::BITWISE_AND, mask, 1)
    }

    fn group_sync(&mut self) {
        let scope = self.cu(WORKGROUP_SCOPE);
        let semantics = self.cu(WORKGROUP_ACQ_REL);
        self.m
            .emit_void(op::CONTROL_BARRIER, &[scope, scope, semantics]);
    }

    /// Both branch evaluation and first-miss publication need one uniform result.
    fn group_combine(&mut self, opcode: u16, identity: u32, value: u32) -> u32 {
        let p = self.projection.as_ref().expect("projected group reduction");
        let ptr = p.scratch;
        let leader = self.testk(op::I_EQUAL, p.lane, 0);
        let identity = self.cu(identity);
        self.when(leader, |t| {
            t.st(ptr, identity);
            Ok(())
        })
        .expect("group leader");
        self.group_sync();
        let scope = self.cu(WORKGROUP_SCOPE);
        let semantics = self.cu(0);
        self.m
            .emit(opcode, self.u32t, &[ptr, scope, semantics, value]);
        self.group_sync();
        let result = self.ld(ptr);
        self.group_sync();
        result
    }

    pub(super) fn projected_mask_union(&mut self, reg: u32) -> u32 {
        let lane = self.projection.as_ref().expect("projected mask").lane;
        let lo = self.sreg(reg);
        let hi = self.sreg(reg + 1);
        let bit = self.lane_bit(lo, hi, lane);
        self.group_combine(op::ATOMIC_OR, 0, bit)
    }

    pub(super) fn projected_miss(&mut self, miss: u32, addr: u32, size: u32) -> Res<()> {
        if self
            .projection
            .as_ref()
            .expect("projected miss")
            .miss
            .is_none()
        {
            let vars = [self.var(u32::MAX), self.var(0), self.var(0), self.var(0)];
            self.projection.as_mut().expect("projected miss").miss = Some(vars);
        }
        let p = self.projection.as_ref().expect("projected miss");
        let [key, lo, hi, bytes] = p.miss.expect("miss slot");
        let tag = self.opk(op::I_ADD, p.lane, p.ordinal * 64);
        let old = self.ld(key);
        let first = self.testk(op::I_EQUAL, old, u32::MAX);
        let save = self.and_b(first, miss);
        self.when(save, |t| {
            let a = t.lo(addr);
            let b = t.hi(addr);
            let n = t.lo(size);
            t.st(key, tag);
            t.st(lo, a);
            t.st(hi, b);
            t.st(bytes, n);
            Ok(())
        })
    }

    pub(super) fn publish_projected_miss(&mut self) -> Res<()> {
        let Some([key, lo, hi, bytes]) = self.projection.as_ref().and_then(|p| p.miss) else {
            return Ok(());
        };
        let local = self.ld(key);
        let earliest = self.group_combine(op::ATOMIC_U_MIN, u32::MAX, local);
        let candidate = self.test(op::I_EQUAL, earliest, local);
        let found = self.testk(op::I_NOT_EQUAL, earliest, u32::MAX);
        let winner = self.and_b(candidate, found);
        let a = self.ld(lo);
        let b = self.ld(hi);
        let address = self.pair(a, b);
        let n = self.ld(bytes);
        let len = self.zext(n);
        self.claim_miss(winner, address, len);
        Ok(())
    }

    pub(in crate::lower) fn outline(&mut self, kind: Exact, bits: u32) -> Option<u32> {
        let p = self.projection.as_mut()?;
        let slot = &mut p.functions[kind as usize];
        if *slot == 0 {
            *slot = self.m.id();
        }
        Some(self.m.emit(FUNCTION_CALL, self.u32t, &[*slot, bits]))
    }

    pub(super) fn emit_exact_functions(&mut self) {
        let Some(p) = self.projection.take() else {
            return;
        };
        self.projection = None;
        let vars = self.m.suspend_vars();
        let ty = self.m.t_fn_args(self.u32t, &[self.u32t]);
        let before = (self.prologue.len(), self.inits.len());
        for (id, kind) in p.functions.into_iter().zip([
            Exact::Flush,
            Exact::Log,
            Exact::Exp,
            Exact::Rsq,
            Exact::Cos,
        ]) {
            if id == 0 {
                continue;
            }
            self.m.emit_void(op::FUNCTION, &[self.u32t, id, 0, ty]);
            let param = self.m.id();
            self.m.emit_void(FUNCTION_PARAMETER, &[self.u32t, param]);
            let label = self.m.id();
            self.m.emit_void(op::LABEL, &[label]);
            let result = match kind {
                Exact::Flush => self.flush_bits(param),
                Exact::Log => self.ps5_log(param),
                Exact::Exp => self.ps5_exp(param),
                Exact::Rsq => self.rsq_bits(param),
                Exact::Cos => self.cos_bits(param),
            };
            self.m.emit_void(RETURN_VALUE, &[result]);
            self.m.emit_void(op::FUNCTION_END, &[]);
        }
        debug_assert_eq!(before, (self.prologue.len(), self.inits.len()));
        self.m.restore_vars(vars);
        self.projection = Some(p);
    }
}
#[cfg(test)]
mod tests {
    use super::private_value;
    use crate::{Decode, Isa};

    #[test]
    fn mask_memory_and_cross_lane_operations_end_vector_runs() {
        for (words, name) in [
            (&[0xbefe0480][..], "S_MOV_B64"),
            (&[0x7da40f02], "V_CMPX_EQ_U32"),
            (&[0x7e140502], "V_READFIRSTLANE_B32"),
            (&[0x7d840080], "V_CMP_EQ_U32"),
            (&[0xd4c20008, 0x02020080], "V_CMP_EQ_U32"),
            (&[0x87867e6a], "S_AND_B64"),
            (&[0x7e148502], "V_MOVRELD_B32"),
            (&[0xf40c0201, 0xfa000010], "S_LOAD_DWORDX8"),
            (&[0xf0000308, 0x00040007], "IMAGE_LOAD"),
            (&[0xf0200f10, 0x00020004], "IMAGE_STORE"),
            (&[0xdc708000, 0x00000403], "GLOBAL_STORE_DWORD"),
            (&[0xbf880010], "S_CBRANCH_EXECZ"),
        ] {
            let p = Isa::Ps5.decode_all(words).unwrap();
            assert_eq!(p[0].name(), name);
            assert!(!private_value(&p[0]), "{name}");
        }
    }
}
