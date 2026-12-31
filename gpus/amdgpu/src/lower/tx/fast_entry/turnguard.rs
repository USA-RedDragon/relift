use super::{Guard, Res, Tx, Wave, op};

/// The pretest is the block terminator. Its fallthrough is never dispatched
/// after a sticky fault, but an empty EXEC at the ceiling may still exit.
pub(super) fn check(t: &mut Tx, wave: Wave, exit: u32) -> Res<()> {
    let ok = wave.ok(t);
    let enter = t.not_b(exit);
    let success = t.and_b(ok, enter);
    t.when(success, |t| {
        let counter = t.var(0);
        let used = t.ld(counter);
        let exhausted = t.testk(op::U_GREATER_THAN_EQUAL, used, Guard::TURNS);
        super::super::fast_scalar::reject(
            t,
            wave.fault,
            exhausted,
            super::super::fast_body::LOOP_LIMIT,
        );
        let next = t.opk(op::I_ADD, used, 1);
        t.st(counter, next);
        Ok(())
    })
}
