//! The arm64 templates' data form: the shared pass of
//! `relift_sail::tables` with this CPU's [`SPEC`]. Templates name their
//! values `vN`, which become slots of one array, and tables hold builder
//! calls only. The generator runs the pass on each class file's templates
//! as IR.

use relift_sail::tables::Spec;

/// The arm64 templates.
pub const SPEC: Spec = Spec {
    flatten: true,
    stack_slots: false,
    state: false,
    use_line: "use crate::lift::sail::tab::{self, Op};",
    after: "use crate::lift::sail::rt::",
    run: "tab::run(b, &mut v, ",
    run_at: None,
};

#[cfg(test)]
mod tests {
    use super::*;
    use relift_sail::ir::{Ex, Stmt, atom, b, num, width};
    use relift_sail::stage::{Line, render};
    use relift_sail::tables::Pass;

    fn let_v(n: u32, rhs: Ex) -> Line {
        Line::Stmt(Stmt::Let {
            name: format!("v{n}").into(),
            ty: None,
            rhs,
        })
    }

    #[test]
    fn values_become_slots_and_a_run_becomes_one_table() {
        let f = vec![
            Line::Raw("pub(super) fn A(word: u32, b: &mut Builder, st: &mut St) -> Result<(), LiftError> {".into()),
            Line::Stmt(Stmt::Text("let v2 = st.v_read(b, s1 as u32, 64);".into())),
            let_v(3, b("extract", vec![atom("v2"), num(0), width(8)])),
            let_v(4, b("konst", vec![width(8), atom("0x7f")])),
            Line::Stmt(Stmt::Text("st.v_set(b, s1 as u32, v4, None);".into())),
            Line::Raw("}".into()),
        ];
        let mut p = Pass::new(&SPEC, "t.rs");
        let out = render(&p.template(&f).expect("tables"));
        assert!(out.contains("    let mut v = vec![relift_ir::Value(0); 5];\n"));
        assert!(out.contains(
            "v[2] = st.v_read(b, s1 as u32, 64);\ntab::run(b, &mut v, &T0);\nst.v_set(b, s1 as u32, v[4], None);"
        ));
        let file = p.finish("use crate::lift::sail::rt::{self, Kind, St, Target};\n");
        assert!(file.contains("use crate::lift::sail::tab::{self, Op};"));
        assert!(file.contains(
            "static T0: [Op; 2] = [Op::Extract(3, 2, 0, Width::new(8)), Op::Konst(4, Width::new(8), 0x7fu128)];"
        ));
    }
}
