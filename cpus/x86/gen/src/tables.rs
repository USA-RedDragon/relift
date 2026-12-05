//! The x86 templates' data form: the shared pass of `relift_sail::tables`
//! with this CPU's [`SPEC`]. Templates name their slots `v[N]` already
//! (`crate::flatten`), tables may hold state calls, and shared helpers run
//! theirs on the caller's slots (`crate::outline`). Works on formatted crate
//! text, after [`crate::split`].

use relift_sail::tables::Spec;

/// The x86 templates.
pub const SPEC: Spec = Spec {
    flatten: false,
    state: true,
    use_line: "use relift_cpu_x86_rt::lift::tab::{self, Op};",
    after: "use relift_cpu_x86_rt::lift::rt::",
    run: "tab::run(b, st, &mut v, ",
    run_at: Some("tab::run_at(b, st, v, i_v, "),
};

/// `text`, a formatted template crate's `lib.rs`, with its runs as tables.
///
/// # Errors
///
/// As `relift_sail::tables::tables`: a table-shaped call the pass cannot
/// read, named by `file` and line.
pub fn tables(file: &str, text: &str) -> Result<String, String> {
    relift_sail::tables::tables(&SPEC, file, text)
}

#[cfg(test)]
mod tests {
    use super::*;

    const HEAD: &str = "use relift_cpu_x86_rt::lift::rt::{self, St};\n\npub fn A(b: &mut Builder, st: &mut St<'_>) {\n";

    #[test]
    fn a_table_shaped_call_it_cannot_read_fails_naming_the_line() {
        let text =
            format!("{HEAD}    v[1] = b.not(v[0]);\n    v[2] = b.bin(BinOp::Add, v[1]);\n}}\n");
        let e = tables("x.rs", &text).expect_err("an unread call");
        assert!(
            e.starts_with("x.rs:5: b.bin with the wrong number of arguments"),
            "{e}"
        );
        let text = format!("{HEAD}    v[2] = b.extract(v[0], 99999999, Width::new(8));\n}}\n");
        let e = tables("x.rs", &text).expect_err("an unread call");
        assert!(
            e.starts_with("x.rs:4: a table-shaped call the pass cannot read"),
            "{e}"
        );
        let text = format!("{HEAD}    v[3] = b.select(xp30, v[1], v[2]);\n}}\n");
        assert_eq!(
            tables("x.rs", &text).expect("a local operand stays code"),
            text
        );
    }

    #[test]
    fn a_register_a_function_computes_is_left_as_code_without_an_error() {
        let text = format!(
            "{HEAD}    v[1] = st.get(b, regs::seg(0));\n    st.set(b, regs::st(2), v[1], None);\n}}\n"
        );
        assert_eq!(tables("x.rs", &text).expect("tables"), text);
        let text = format!("{HEAD}    v[1] = st.get(b, regs::CF, 3);\n}}\n");
        assert!(tables("x.rs", &text).is_err());
    }

    #[test]
    fn a_scalar_operand_is_left_as_code_without_an_error() {
        let text = format!(
            "{HEAD}    v[1] = b.konst(Width::new(8), (s_u128[3]) as u128);\n    v[2] = st.get(b, regs::xmm((s_i128[1]) as u32));\n}}\n"
        );
        assert_eq!(tables("x.rs", &text).expect("tables"), text);
    }

    #[test]
    fn a_call_rustfmt_broke_over_lines_joins_the_run() {
        let text = "use relift_cpu_x86_rt::lift::rt::{self, St};\n\npub fn h0(b: &mut Builder, st: &mut St<'_>, v: &mut [Value], i_v: &[u16; 3]) {\n    v[usize::from(i_v[2])] = b.bin(\n        BinOp::LShr,\n        v[usize::from(i_v[0])],\n        v[usize::from(i_v[1])],\n    );\n    v[usize::from(i_v[1])] = b.not(v[usize::from(i_v[2])]);\n}\n";
        let out = tables("t.rs", text).expect("tables");
        assert!(out.contains("    tab::run_at(b, st, v, i_v, &T0);\n}"));
        assert!(out.contains("[Op::Bin(2, BinOp::LShr, 0, 1), Op::Not(1, 2)];"));
    }

    #[test]
    fn a_run_becomes_one_table_and_one_call() {
        let text = format!(
            "{HEAD}    v[1] = b.konst(Width::new(8), 0x7f);\n    v[2] =\n        b.extract(v[1], 4, Width::new(4));\n    st.set(b, regs::CF, v[2], None);\n    x(v[2]);\n}}\n"
        );
        let out = tables("t.rs", &text).expect("tables");
        assert!(out.contains("use relift_cpu_x86_rt::lift::tab::{self, Op};"));
        assert!(out.contains("    tab::run(b, st, &mut v, &T0);\n    x(v[2]);"));
        assert!(out.contains(
            "static T0: [Op; 3] = [Op::Konst(1, Width::new(8), 0x7fu128), Op::Extract(2, 1, 4, Width::new(4)), Op::Set(regs::CF, 2)];"
        ));
        assert!(!out.contains("b.konst"));
    }

    #[test]
    fn a_lone_statement_or_an_expression_operand_stays_code() {
        let text = format!(
            "{HEAD}    v[1] = b.konst(Width::new(8), (s_u128[3]) as u128);\n    v[2] = b.not(v[1]);\n    s_bool[1] = true;\n    v[3] = b.not(v[2]);\n}}\n"
        );
        assert_eq!(tables("t.rs", &text).expect("tables"), text);
    }

    #[test]
    fn a_helper_s_run_uses_its_slot_map() {
        let text = "use relift_cpu_x86_rt::lift::rt::{self, St};\n\npub fn h0(b: &mut Builder, st: &mut St<'_>, v: &mut [Value], i_v: &[u16; 3]) {\n    v[usize::from(i_v[1])] = b.not(v[usize::from(i_v[0])]);\n    v[usize::from(i_v[2])] =\n        b.and(v[usize::from(i_v[1])], v[usize::from(i_v[0])]);\n}\n";
        let out = tables("t.rs", text).expect("tables");
        assert!(out.contains("    tab::run_at(b, st, v, i_v, &T0);\n}"));
        assert!(out.contains("[Op::Not(1, 0), Op::And(2, 1, 0)];"));
    }

    #[test]
    fn a_run_of_byte_uses_alone_stays_code() {
        let text = format!("{HEAD}    st.used(1);\n    st.used(2);\n}}\n");
        assert_eq!(tables("t.rs", &text).expect("tables"), text);
    }

    #[test]
    fn runs_at_another_depth_stay_apart_and_equal_runs_share_a_table() {
        let text = format!(
            "{HEAD}    v[1] = b.not(v[0]);\n    v[2] = b.not(v[1]);\n    if s_bool[0] {{\n        v[1] = b.not(v[0]);\n        v[2] = b.not(v[1]);\n    }}\n}}\n"
        );
        let out = tables("t.rs", &text).expect("tables");
        assert_eq!(out.matches("&T0);").count(), 2);
        assert!(!out.contains("T1"));
    }
}
