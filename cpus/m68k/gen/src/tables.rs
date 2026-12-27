//! The 68000 templates' data form: the shared pass of
//! `relift_sail::tables` with this CPU's [`SPEC`]. Templates name their
//! values `vN`, which become slots of one array, and tables hold builder
//! calls only; state, bus and exception calls stay code.

use relift_sail::tables::Spec;

/// The 68000 templates.
pub const SPEC: Spec = Spec {
    flatten: true,
    stack_slots: true,
    state: false,
    use_line: "use crate::lift::tab::{self, Op};",
    after: "use crate::lift::rt::",
    run: "tab::run(b, &mut v, ",
    run_at: None,
};
