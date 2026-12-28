use super::{
    DECO_ARRAY_STRIDE, DECO_BINDING, DECO_BLOCK, DECO_DESCRIPTOR_SET, DECO_OFFSET, EXEC_LO, Res,
    STORAGE_BUFFER, Tx, inst, op,
};
use crate::lower::fault;

pub const WAVE_LAUNCH_BINDING: u32 = 4;
pub const WAVE_LAUNCH_HEADER_WORDS: u32 = 6;

pub(super) struct WaveLaunch {
    resident: [u32; 2],
    exec: [u32; 2],
    pub(super) publish: [u32; 2],
}

impl WaveLaunch {
    pub(super) fn dense(t: &mut Tx, base: u32, count: u32) -> Self {
        let mut resident = [t.cu(0); 2];
        for half in 0..t.width() / 32 {
            let first = t.opk(op::I_ADD, base, 32 * half);
            let present = t.test(op::U_LESS_THAN, first, count);
            let n = t.op(op::I_SUB, count, first);
            let full = t.testk(op::U_GREATER_THAN_EQUAL, n, 32);
            let shift = t.opk(op::BITWISE_AND, n, 31);
            let one = t.cu(1);
            let tail = t.op(op::SHIFT_LEFT_LOGICAL, one, shift);
            let tail = t.opk(op::I_SUB, tail, 1);
            let all = t.cu(u32::MAX);
            let mask = t.sel(full, all, tail);
            let zero = t.cu(0);
            resident[half as usize] = t.sel(present, mask, zero);
        }
        Self {
            resident,
            exec: resident,
            publish: resident,
        }
    }

    pub(super) fn recorded(t: &mut Tx, group: u32) -> (Self, Recorded) {
        let arr = t.m.id();
        inst(&mut t.m.types, op::TYPE_RUNTIME_ARRAY, &[arr, t.u32t]);
        t.m.deco(arr, DECO_ARRAY_STRIDE, &[4]);
        let st = t.m.t_struct_unique(&[arr]);
        t.m.deco(st, DECO_BLOCK, &[]);
        t.m.member_deco(st, 0, DECO_OFFSET, &[0]);
        let pt = t.m.t_ptr(STORAGE_BUFFER, st);
        let var = t.m.global(pt, STORAGE_BUFFER);
        t.m.deco(var, DECO_DESCRIPTOR_SET, &[0]);
        t.m.deco(var, DECO_BINDING, &[WAVE_LAUNCH_BINDING]);
        t.interface.push(var);
        let base = t.opk(op::I_MUL, group, WAVE_LAUNCH_HEADER_WORDS + t.width());
        let source = Recorded { var, base };
        let words = [0, 1, 2, 3, 4, 5].map(|i| {
            let word = t.cu(i);
            source.load(t, word)
        });
        let [
            resident_lo,
            resident_hi,
            exec_lo,
            exec_hi,
            publish_lo,
            publish_hi,
        ] = words;
        let mut resident = [resident_lo, resident_hi];
        let mut exec = [exec_lo, exec_hi];
        let mut publish = [publish_lo, publish_hi];
        let [lo, hi] = [0, 1].map(|half| {
            let joined = t.op(op::BITWISE_OR, exec[half], publish[half]);
            let allowed = t.op(op::BITWISE_AND, joined, resident[half]);
            t.test(op::I_EQUAL, joined, allowed)
        });
        let mut valid = t.and_b(lo, hi);
        if !t.wave64 {
            let high = t.op(op::BITWISE_OR, resident_hi, exec_hi);
            let high = t.op(op::BITWISE_OR, high, publish_hi);
            let safe = t.testk(op::I_EQUAL, high, 0);
            valid = t.and_b(valid, safe);
        }
        let bad = t.selk(valid, 0, fault::VERTEX_EXPORT);
        t.fault(bad);
        let zero = t.cu(0);
        for half in 0..2 {
            resident[half] = t.sel(valid, resident[half], zero);
            exec[half] = t.sel(valid, exec[half], zero);
            publish[half] = t.sel(valid, publish[half], zero);
        }
        (
            Self {
                resident,
                exec,
                publish,
            },
            source,
        )
    }

    pub(super) fn begin(&self, t: &mut Tx, mut seed: impl FnMut(&mut Tx, u32)) -> Res<()> {
        for half in 0..t.width() / 32 {
            t.set_sreg(EXEC_LO + half, self.exec[half as usize]);
        }
        t.masked_lanes(self.resident[0], Some(self.resident[1]), |t, lane| {
            seed(t, lane);
            Ok(())
        })
    }
}

pub(super) struct Recorded {
    var: u32,
    base: u32,
}

impl Recorded {
    fn load(&self, t: &mut Tx, word: u32) -> u32 {
        let at = t.op(op::I_ADD, self.base, word);
        let zero = t.cu(0);
        let ptr = t.m.emit(op::ACCESS_CHAIN, t.pword, &[self.var, zero, at]);
        t.ld(ptr)
    }

    pub(super) fn vertex_id(&self, t: &mut Tx, lane: u32) -> u32 {
        let word = t.opk(op::I_ADD, lane, WAVE_LAUNCH_HEADER_WORDS);
        self.load(t, word)
    }
}
