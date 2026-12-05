//! The arm64 templates' data form: the shared pass of
//! `relift_sail::tables` with this CPU's [`SPEC`]. Templates name their
//! values `vN`, which become slots of one array, and tables hold builder
//! calls only.

use relift_sail::tables::Spec;

/// The arm64 templates.
pub const SPEC: Spec = Spec {
    flatten: true,
    state: false,
    use_line: "use crate::lift::sail::tab::{self, Op};",
    after: "use crate::lift::sail::rt::",
    run: "tab::run(b, &mut v, ",
    run_at: None,
};

/// `text`, a formatted class file, in the data form.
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

    const HEAD: &str = "use crate::lift::sail::rt::{self, Kind, St, Target};\n\npub(super) fn A(word: u32, b: &mut Builder, st: &mut St) -> Result<(), LiftError> {\n";

    #[test]
    fn a_table_shaped_call_it_cannot_read_fails_naming_the_line() {
        let text = format!("{HEAD}    let v1 = b.bin(BinOp::Add, v0);\n    Ok(())\n}}\n");
        let e = tables("x.rs", &text).expect_err("an unread call");
        assert!(
            e.contains("x.rs:") && e.contains("b.bin with the wrong number of arguments"),
            "{e}"
        );
        let text =
            format!("{HEAD}    let v2 = b.extract(v0, 99999999, Width::new(8));\n    Ok(())\n}}\n");
        let e = tables("x.rs", &text).expect_err("an unread call");
        assert!(
            e.contains("a table-shaped call the pass cannot read"),
            "{e}"
        );
        let text = format!(
            "{HEAD}    let xp30 = if s19 {{ v1 }} else {{ v2 }};\n    let v3 = b.select(xp30, v1, v2);\n    Ok(())\n}}\n"
        );
        assert!(
            !tables("x.rs", &text)
                .expect("a local operand stays code")
                .contains("tab::run(")
        );
    }

    #[test]
    fn a_scalar_from_a_tuple_is_left_as_code_without_an_error() {
        let text = format!(
            "{HEAD}    let (s7w, s7t, s7ok) = rt::decode_bit_masks(0x0u128, s3, s4, true, 32);\n    let v9 = b.konst(Width::new(32), s7w);\n    Ok(())\n}}\n"
        );
        assert!(!tables("t.rs", &text).expect("tables").contains("tab::run("));
    }

    #[test]
    fn values_become_slots_and_a_run_becomes_one_table() {
        let text = format!(
            "{HEAD}    let s1: u128 = (w >> 0) & 0x1f;\n    let v2 = st.v_read(b, s1 as u32, 64);\n    let v3 = b.extract(v2, 0, Width::new(8));\n    let v4 =\n        b.konst(Width::new(8), 0x7f);\n    st.v_set(b, s1 as u32, v4, None);\n    Ok(())\n}}\n"
        );
        let out = tables("t.rs", &text).expect("tables");
        assert!(out.contains("    let mut v = vec![relift_ir::Value(0); 5];\n"));
        assert!(out.contains("    v[2] = st.v_read(b, s1 as u32, 64);\n    tab::run(b, &mut v, &T0);\n    st.v_set(b, s1 as u32, v[4], None);"));
        assert!(out.contains("static T0: [Op; 2] = [Op::Extract(3, 2, 0, Width::new(8)), Op::Konst(4, Width::new(8), 0x7fu128)];"));
        assert!(out.contains("use crate::lift::sail::tab::{self, Op};"));
    }

    #[test]
    fn a_template_without_values_is_unchanged() {
        let text = format!("{HEAD}    let s1: u128 = (w >> 0) & 0x1f;\n    Ok(())\n}}\n");
        let out = tables("t.rs", &text).expect("tables");
        assert_eq!(out, text.replace(
            "use crate::lift::sail::rt::{self, Kind, St, Target};\n",
            "use crate::lift::sail::rt::{self, Kind, St, Target};\nuse crate::lift::sail::tab::{self, Op};\n",
        ));
    }

    #[test]
    fn a_scalar_operand_or_a_lone_call_stays_code() {
        let text = format!(
            "{HEAD}    let v1 = b.konst(Width::new(8), (s3) as u128);\n    let v2 = b.not(v1);\n    let s4: bool = true;\n    let v5 = b.not(v2);\n    Ok(())\n}}\n"
        );
        let out = tables("t.rs", &text).expect("tables");
        assert!(!out.contains("tab::run"));
        assert!(
            out.contains(
                "    v[1] = b.konst(Width::new(8), (s3) as u128);\n    v[2] = b.not(v[1]);"
            )
        );
    }

    #[test]
    fn equal_runs_share_a_table() {
        let text = format!(
            "{HEAD}    match word & 1 {{\n        0 => {{\n            let v1 = b.not(v0);\n            let v2 = b.not(v1);\n        }}\n        _ => {{\n            let v1 = b.not(v0);\n            let v2 = b.not(v1);\n        }}\n    }}\n    Ok(())\n}}\n"
        );
        let out = tables("t.rs", &text).expect("tables");
        assert_eq!(out.matches("&T0);").count(), 2);
        assert!(!out.contains("T1"));
    }
}
