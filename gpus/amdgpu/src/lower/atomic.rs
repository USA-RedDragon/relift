//! gfx1036 RADV RAPHAEL_MENDOCINO: BUFFER_ATOMIC_FMIN/FMAX and DS_MIN/MAX_F32
//! on all 256 ordered pairs of signed zero, least/largest subnormal, least
//! normal, one, infinity and distinct quiet/signaling NaNs of both signs.
//! Native gfx1036 BUFFER and DS tests with IEEE off and on keep denormals
//! for MODE d0/f0 and flush to signed zero for c0/e0. MIN chooses -0 over
//! +0 and MAX chooses +0. GLOBAL mode dependence is unverified. Signaling NaNs win
//! and are quieted; a number beats a quiet NaN. Source wins NaN ties. The
//! returned word is always the unmodified old value. PS5 parity is assumed.

use super::tx::Tx;
use relift_gpu_nv::spirv::op;

#[derive(Clone, Copy)]
pub(super) enum Qword {
    Direct(u16),
    Compare,
    Sub,
    Inc,
    Dec,
    FloatCompare,
    FloatExtreme(bool),
}

impl Qword {
    pub(super) fn takes_compare(self) -> bool {
        matches!(self, Self::Compare | Self::FloatCompare)
    }
}

pub(super) enum Target {
    Buffer,
    Lds,
}

impl Tx {
    fn qword_ftz(&mut self, x: u32) -> u32 {
        let exp = self.opk64(op::BITWISE_AND, x, 0x7ff0_0000_0000_0000);
        let tiny = self.testk64(op::I_EQUAL, exp, 0);
        let sign = self.opk64(op::BITWISE_AND, x, 1 << 63);
        self.sel64(tiny, sign, x)
    }

    fn qword_nan(&mut self, x: u32) -> u32 {
        let mag = self.opk64(op::BITWISE_AND, x, i64::MAX as u64);
        self.testk64(op::U_GREATER_THAN, mag, 0x7ff0_0000_0000_0000)
    }

    fn qword_cmp(&mut self, old: u32, cmp: u32, value: u32, denorm: bool) -> u32 {
        let [a, b] = if denorm {
            [old, cmp]
        } else {
            [old, cmp].map(|x| self.qword_ftz(x))
        };
        let either = self.op64(op::BITWISE_OR, a, b);
        let mag = self.opk64(op::BITWISE_AND, either, i64::MAX as u64);
        let zeros = self.testk64(op::I_EQUAL, mag, 0);
        let equal = self.test(op::I_EQUAL, a, b);
        let equal = self.or_b(equal, zeros);
        let na = self.qword_nan(a);
        let nb = self.qword_nan(b);
        let nan = self.or_b(na, nb);
        let valid = self.not_b(nan);
        let take = self.and_b(equal, valid);
        self.sel64(take, value, old)
    }

    fn qword_extreme(&mut self, old: u32, src: u32, max: bool, denorm: bool) -> u32 {
        let [a, b] = if denorm {
            [old, src]
        } else {
            [old, src].map(|x| self.qword_ftz(x))
        };
        let [ka, kb] = [a, b].map(|x| {
            let sign = self.testk64(op::U_GREATER_THAN_EQUAL, x, 1 << 63);
            let neg = self.cu64(u64::MAX);
            let pos = self.cu64(1 << 63);
            let mask = self.sel64(sign, neg, pos);
            self.op64(op::BITWISE_XOR, x, mask)
        });
        let take = self.test(
            if max {
                op::U_GREATER_THAN
            } else {
                op::U_LESS_THAN
            },
            kb,
            ka,
        );
        let value = self.sel64(take, b, a);
        let nan_b = self.qword_nan(b);
        let value = self.sel64(nan_b, a, value);
        let nan_a = self.qword_nan(a);
        let value = self.sel64(nan_a, b, value);
        [a, b].into_iter().fold(value, |r, x| {
            let quiet = self.opk64(op::BITWISE_OR, x, 1 << 51);
            let signal = self.test(op::I_NOT_EQUAL, x, quiet);
            let nan = self.qword_nan(x);
            let win = self.and_b(nan, signal);
            self.sel64(win, quiet, r)
        })
    }

    pub(super) fn qword_atomic(
        &mut self,
        p: u32,
        operation: Qword,
        value: u32,
        compare: Option<u32>,
    ) -> u32 {
        let device = self.cu(1);
        let relaxed = self.cu(0);
        match operation {
            Qword::Direct(opcode) => self.m.emit(opcode, self.u64t, &[p, device, relaxed, value]),
            Qword::Compare => self.m.emit(
                op::ATOMIC_COMPARE_EXCHANGE,
                self.u64t,
                &[
                    p,
                    device,
                    relaxed,
                    relaxed,
                    value,
                    compare.expect("qword compare operand"),
                ],
            ),
            Qword::Sub => {
                let zero = self.cu64(0);
                let v = self.op64(op::I_SUB, zero, value);
                self.m
                    .emit(op::ATOMIC_I_ADD, self.u64t, &[p, device, relaxed, v])
            }
            Qword::Inc | Qword::Dec | Qword::FloatCompare | Qword::FloatExtreme(_) => {
                let low = self.var(0);
                let high = self.var(0);
                self.st(low, relaxed);
                self.st(high, relaxed);
                let [header, retry, done] = [(); 3].map(|_| self.m.id());
                self.m.emit_void(op::BRANCH, &[header]);
                self.m.emit_void(op::LABEL, &[header]);
                let lo = self.ld(low);
                let hi = self.ld(high);
                let old = self.pair(lo, hi);
                let denorm = self.half_mode & 0x40 != 0;
                let next = match operation {
                    Qword::Inc => {
                        let at_limit = self.test(op::U_GREATER_THAN_EQUAL, old, value);
                        let zero = self.cu64(0);
                        let increment = self.opk64(op::I_ADD, old, 1);
                        self.sel64(at_limit, zero, increment)
                    }
                    Qword::Dec => {
                        let zero = self.testk64(op::I_EQUAL, old, 0);
                        let above = self.test(op::U_GREATER_THAN, old, value);
                        let wrap = self.or_b(zero, above);
                        let decrement = self.opk64(op::I_SUB, old, 1);
                        self.sel64(wrap, value, decrement)
                    }
                    Qword::FloatCompare => {
                        self.qword_cmp(old, compare.expect("qword compare operand"), value, denorm)
                    }
                    Qword::FloatExtreme(max) => self.qword_extreme(old, value, max, denorm),
                    _ => unreachable!(),
                };
                let observed = self.m.emit(
                    op::ATOMIC_COMPARE_EXCHANGE,
                    self.u64t,
                    &[p, device, relaxed, relaxed, next, old],
                );
                let success = self.test(op::I_EQUAL, observed, old);
                self.m.emit_void(op::LOOP_MERGE, &[done, retry, 0]);
                self.m
                    .emit_void(op::BRANCH_CONDITIONAL, &[success, done, retry]);
                self.m.emit_void(op::LABEL, &[retry]);
                let lo = self.lo(observed);
                let hi = self.hi(observed);
                self.st(low, lo);
                self.st(high, hi);
                self.m.emit_void(op::BRANCH, &[header]);
                self.m.emit_void(op::LABEL, &[done]);
                old
            }
        }
    }

    fn atomic_extreme(&mut self, old: u32, src: u32, max: bool) -> u32 {
        let [a, b] = if self.input_denorm {
            [old, src]
        } else {
            [old, src].map(|x| self.flush_bits(x))
        };
        let [ka, kb] = [a, b].map(|x| {
            let negative = self.testk(op::U_GREATER_THAN, x, 0x7fffffff);
            let mask = self.selk(negative, u32::MAX, 0x80000000);
            self.op(op::BITWISE_XOR, x, mask)
        });
        let take = self.test(
            if max {
                op::U_GREATER_THAN
            } else {
                op::U_LESS_THAN
            },
            kb,
            ka,
        );
        let r = self.sel(take, b, a);
        let bn = self.is_nan(b);
        let r = self.sel(bn, a, r);
        let an = self.is_nan(a);
        let r = self.sel(an, b, r);
        [a, b].into_iter().fold(r, |r, x| {
            let quiet = self.opk(op::BITWISE_OR, x, 0x00400000);
            let signal = self.test(op::I_NOT_EQUAL, x, quiet);
            let nan = self.is_nan(x);
            let win = self.and_b(nan, signal);
            self.sel(win, quiet, r)
        })
    }

    /// Start by comparing against zero. A miss supplies the full next
    /// candidate atomically, so no non-atomic load can race another wave.
    pub(super) fn atomic_float(&mut self, p: u32, src: u32, max: bool, target: Target) -> u32 {
        let scope = match target {
            Target::Buffer => 1,
            Target::Lds => 2,
        };
        let scope = self.cu(scope);
        let relaxed = self.cu(0);
        let value = self.var(0);
        self.st(value, relaxed);
        let [header, retry, done] = [(); 3].map(|_| self.m.id());
        self.m.emit_void(op::BRANCH, &[header]);
        self.m.emit_void(op::LABEL, &[header]);
        let old = self.ld(value);
        let new = self.atomic_extreme(old, src, max);
        let observed = self.m.emit(
            op::ATOMIC_COMPARE_EXCHANGE,
            self.u32t,
            &[p, scope, relaxed, relaxed, new, old],
        );
        let success = self.test(op::I_EQUAL, observed, old);
        self.m.emit_void(op::LOOP_MERGE, &[done, retry, 0]);
        self.m
            .emit_void(op::BRANCH_CONDITIONAL, &[success, done, retry]);
        self.m.emit_void(op::LABEL, &[retry]);
        self.st(value, observed);
        self.m.emit_void(op::BRANCH, &[header]);
        self.m.emit_void(op::LABEL, &[done]);
        old
    }
}
