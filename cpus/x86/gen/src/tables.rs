//! The x86 templates' data form: the shared pass of `relift_sail::tables`
//! with this CPU's [`SPEC`]. Templates name their slots `v[N]` already
//! (`crate::flatten`), tables may hold state calls, and shared helpers run
//! theirs on the caller's slots (`crate::outline`). The generator runs the
//! pass on each crate's templates as IR, after `crate::split`.

use relift_sail::tables::Spec;

/// The x86 templates.
pub const SPEC: Spec = Spec {
    flatten: false,
    stack_slots: false,
    state: true,
    use_line: "use relift_cpu_x86_rt::lift::tab::{self, Op};",
    after: "use relift_cpu_x86_rt::lift::rt::",
    run: "tab::run(b, st, &mut v, ",
    run_at: Some("tab::run_at(b, st, v, i_v, "),
};

#[cfg(test)]
mod tests {
    use super::*;
    use relift_sail::ir::{Ex, Stmt, atom, b, slot, width};
    use relift_sail::stage::{Line, render};
    use relift_sail::tables::Pass;

    #[test]
    fn state_calls_join_runs_and_computed_registers_stay_code() {
        let f = vec![
            Line::Raw("pub fn A(b: &mut Builder, st: &mut St<'_>) {".into()),
            Line::Stmt(Stmt::Set(
                slot("v", 1),
                b("konst", vec![width(8), atom("0x7f")]),
            )),
            Line::Stmt(Stmt::Code(Ex::Seq(vec![
                Ex::Text("st.set(b, regs::CF, ".into()),
                slot("v", 1),
                Ex::Text(", None);".into()),
            ]))),
            Line::Stmt(Stmt::Set(
                slot("v", 2),
                Ex::Text("st.get(b, regs::seg(0))".into()),
            )),
            Line::Stmt(Stmt::Text("st.used(1);".into())),
            Line::Raw("}".into()),
        ];
        let mut p = Pass::new(&SPEC, "t.rs");
        let out = render(&p.template(&f).expect("tables"));
        assert!(out.contains(
            "tab::run(b, st, &mut v, &T0);\nv[2] = st.get(b, regs::seg(0));\nst.used(1);"
        ));
        let file = p.finish("use relift_cpu_x86_rt::lift::rt::{self, St};\n");
        assert!(file.contains("[Op::Konst(1, Width::new(8), 0x7fu128), Op::Set(regs::CF, 1)];"));
        assert!(file.contains("use relift_cpu_x86_rt::lift::tab::{self, Op};"));
    }
}
