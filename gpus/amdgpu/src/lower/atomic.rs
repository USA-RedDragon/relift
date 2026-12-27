//! gfx1036 RADV RAPHAEL_MENDOCINO: BUFFER_ATOMIC_FMIN/FMAX and DS_MIN/MAX_F32
//! on all 256 ordered pairs of signed zero, least/largest subnormal, least
//! normal, one, infinity and distinct quiet/signaling NaNs of both signs.
//! Native gfx1036 BUFFER tests with IEEE off and on preserve input denormals
//! for MODE d0/f0 and flush to signed zero for c0/e0. MIN chooses -0 over
//! +0 and MAX chooses +0. MODE dependence is unverified for DS and GLOBAL;
//! the existing DS path still flushes. Signaling NaNs win
//! and are quieted; a number beats a quiet NaN. Source wins NaN ties. The
//! returned word is always the unmodified old value. PS5 parity is assumed.

use super::tx::Tx;
use relift_gpu_nv::spirv::op;

pub(super) enum Target {
    Buffer,
    Lds,
}

impl Tx {
    fn atomic_extreme(&mut self, old: u32, src: u32, max: bool, preserve: bool) -> u32 {
        let [a, b] = if preserve {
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
        let (scope, preserve) = match target {
            Target::Buffer => (1, self.input_denorm),
            Target::Lds => (2, false),
        };
        let scope = self.cu(scope);
        let relaxed = self.cu(0);
        let value = self.var(0);
        self.st(value, relaxed);
        let [header, retry, done] = [(); 3].map(|_| self.m.id());
        self.m.emit_void(op::BRANCH, &[header]);
        self.m.emit_void(op::LABEL, &[header]);
        let old = self.ld(value);
        let new = self.atomic_extreme(old, src, max, preserve);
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
