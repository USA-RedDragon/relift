//! The data form of the templates' straight-line builder statements: each
//! run of at least [`MIN_RUN`] statements that make one builder or state
//! call on value slots becomes a static table of
//! `relift_cpu_x86_rt::lift::tab::Op`s and one call of its interpreter,
//! which makes the same calls in the same order: `tab::run` in a template,
//! `tab::run_at` in a shared helper, whose slot `k` is the template's slot
//! `i_v[k]` (`crate::outline`). Link-time
//! optimization otherwise inlines and compiles each of those calls again
//! (some 140,000 over the templates), which made relift's release link
//! take more than twice as long. Works on formatted crate text, after
//! [`crate::split`].

use std::collections::HashMap;
use std::fmt::Write as _;

/// The fewest statements a run needs to become a table.
const MIN_RUN: usize = 2;

/// The `use` line the tables need, put after the template runtime's.
const USE: &str = "use relift_cpu_x86_rt::lift::tab::{self, Op};";

/// The `use` line the table's `use` goes after.
const AFTER: &str = "use relift_cpu_x86_rt::lift::rt::";

/// One statement of the text: its lines `[start, end)`, its indent, and its
/// table entry with whether its slots are a helper's, if it has one.
struct Stmt {
    start: usize,
    end: usize,
    ind: String,
    op: Option<(String, bool)>,
}

/// A run that becomes one table: its lines, indent, whether its slots are a
/// helper's, and its entries.
struct Run {
    start: usize,
    end: usize,
    ind: String,
    at: bool,
    ops: Vec<String>,
}

/// `text`, a formatted template crate's `lib.rs`, with its runs as tables;
/// the text unchanged when it has none.
pub fn tables(text: &str) -> String {
    let lines: Vec<&str> = text.lines().collect();
    let mut stmts: Vec<Stmt> = Vec::new();
    let mut i = 0;
    while i < lines.len() {
        let t = lines[i].trim_start();
        if starts_stmt(t) {
            let mut j = i;
            let mut joined = String::new();
            while j < lines.len() {
                joined.push_str(lines[j].trim());
                if lines[j].trim_end().ends_with(';') {
                    break;
                }
                j += 1;
            }
            if j < lines.len() {
                let ind = lines[i][..lines[i].len() - t.len()].to_string();
                stmts.push(Stmt {
                    start: i,
                    end: j + 1,
                    ind,
                    op: op_of(&compact(&joined)),
                });
                i = j + 1;
                continue;
            }
        }
        i += 1;
    }
    let mut runs: Vec<Run> = Vec::new();
    let mut k = 0;
    while k < stmts.len() {
        let Some((first, at)) = &stmts[k].op else {
            k += 1;
            continue;
        };
        let (start, mut end, ind) = (stmts[k].start, stmts[k].end, stmts[k].ind.clone());
        let mut ops = vec![first.clone()];
        let mut m = k + 1;
        while m < stmts.len()
            && stmts[m].start == end
            && stmts[m].ind == ind
            && let Some((op, a)) = &stmts[m].op
            && a == at
        {
            ops.push(op.clone());
            end = stmts[m].end;
            m += 1;
        }
        if ops.len() >= MIN_RUN && ops.iter().any(|o| !o.starts_with("Op::Used(")) {
            runs.push(Run {
                start,
                end,
                ind,
                at: *at,
                ops,
            });
        }
        k = m.max(k + 1);
    }
    if runs.is_empty() {
        return text.to_string();
    }
    let mut ids: HashMap<String, usize> = HashMap::new();
    let mut statics = String::new();
    let mut out = String::with_capacity(text.len());
    let mut next = 0;
    for (n, l) in lines.iter().enumerate() {
        if let Some(Run {
            start,
            end,
            ind,
            at,
            ops,
        }) = runs.get(next)
            && n >= *start
        {
            if n == *start {
                let body = ops.join(", ");
                let fresh = ids.len();
                let id = *ids.entry(body.clone()).or_insert(fresh);
                if id == fresh {
                    let _ = writeln!(
                        statics,
                        "\n/// Table {id}.\nstatic T{id}: [Op; {}] = [{body}];",
                        ops.len()
                    );
                }
                if *at {
                    let _ = writeln!(out, "{ind}tab::run_at(b, st, v, i_v, &T{id});");
                } else {
                    let _ = writeln!(out, "{ind}tab::run(b, st, &mut v, &T{id});");
                }
            }
            if n + 1 == *end {
                next += 1;
            }
            continue;
        }
        out.push_str(l);
        out.push('\n');
        if l.starts_with(AFTER) {
            out.push_str(USE);
            out.push('\n');
        }
    }
    out.push_str(&statics);
    out
}

/// Whether trimmed line `t` starts a statement that may be a table entry.
fn starts_stmt(t: &str) -> bool {
    t.starts_with("v[") || t.starts_with("st.set(b,") || t.starts_with("st.used(")
}

/// `s` without whitespace.
fn compact(s: &str) -> String {
    s.chars().filter(|c| !c.is_whitespace()).collect()
}

/// The table entry of compact statement `s` and whether its slots are a
/// helper's (`v[usize::from(i_v[N])]`, all of them), or `None` when it is
/// no plain builder or state call on slots and literals.
fn op_of(s: &str) -> Option<(String, bool)> {
    const AT: &str = "v[usize::from(i_v[";
    if s.contains(AT) {
        let plain = s.replace(AT, "v[").replace("])]", "]");
        return (!plain.contains("i_v") && !plain.contains("usize"))
            .then(|| op_plain(&plain))
            .flatten()
            .map(|o| (o, true));
    }
    op_plain(s).map(|o| (o, false))
}

/// The table entry of compact statement `s` whose slots are written `v[N]`.
fn op_plain(s: &str) -> Option<String> {
    let s = s.strip_suffix(';')?;
    if let Some(a) = s.strip_prefix("st.used(").and_then(|r| r.strip_suffix(')')) {
        return Some(format!("Op::Used({})", lit_u32(a)?));
    }
    if let Some(r) = s
        .strip_prefix("st.set(b,regs::")
        .and_then(|r| r.strip_suffix(",None)"))
    {
        let (reg, a) = r.split_once(',')?;
        return Some(format!("Op::Set(regs::{}, {})", reg_name(reg)?, slot(a)?));
    }
    let (d, rhs) = s.strip_prefix("v[")?.split_once("]=")?;
    let d = lit_u16(d)?;
    if let Some(r) = rhs
        .strip_prefix("st.get(b,regs::")
        .and_then(|r| r.strip_suffix(')'))
    {
        return Some(format!("Op::Get({d}, regs::{})", reg_name(r)?));
    }
    let (call, args) = rhs.strip_prefix("b.")?.split_once('(')?;
    let args: Vec<&str> = args.strip_suffix(')')?.split(',').collect();
    Some(match (call, args.as_slice()) {
        ("konst", [w, k]) => format!("Op::Konst({d}, {}, {})", width(w)?, konst(k)?),
        ("extract", [a, lo, w]) => {
            format!(
                "Op::Extract({d}, {}, {}, {})",
                slot(a)?,
                lit_u16(lo)?,
                width(w)?
            )
        }
        ("concat", [a, b]) => format!("Op::Concat({d}, {}, {})", slot(a)?, slot(b)?),
        ("sext", [a, w]) => format!("Op::Sext({d}, {}, {})", slot(a)?, width(w)?),
        ("zext", [a, w]) => format!("Op::Zext({d}, {}, {})", slot(a)?, width(w)?),
        ("bin", [o, a, b]) => format!(
            "Op::Bin({d}, BinOp::{}, {}, {})",
            name(o.strip_prefix("BinOp::")?)?,
            slot(a)?,
            slot(b)?
        ),
        ("cmp", [o, a, b]) => format!(
            "Op::Cmp({d}, CmpOp::{}, {}, {})",
            name(o.strip_prefix("CmpOp::")?)?,
            slot(a)?,
            slot(b)?
        ),
        ("select", [c, a, b]) => {
            format!("Op::Select({d}, {}, {}, {})", slot(c)?, slot(a)?, slot(b)?)
        }
        ("not", [a]) => format!("Op::Not({d}, {})", slot(a)?),
        ("and", [a, b]) => format!("Op::And({d}, {}, {})", slot(a)?, slot(b)?),
        ("or", [a, b]) => format!("Op::Or({d}, {}, {})", slot(a)?, slot(b)?),
        _ => return None,
    })
}

/// The index of slot reference `v[N]`.
fn slot(s: &str) -> Option<u16> {
    lit_u16(s.strip_prefix("v[")?.strip_suffix(']')?)
}

fn lit_u16(s: &str) -> Option<u16> {
    (s.bytes().all(|c| c.is_ascii_digit()) && !s.is_empty())
        .then(|| s.parse().ok())
        .flatten()
}

fn lit_u32(s: &str) -> Option<u32> {
    (s.bytes().all(|c| c.is_ascii_digit()) && !s.is_empty())
        .then(|| s.parse().ok())
        .flatten()
}

/// A width written `Width::new(N)` or `Width::WN`, as written.
fn width(s: &str) -> Option<String> {
    if let Some(n) = s
        .strip_prefix("Width::new(")
        .and_then(|r| r.strip_suffix(')'))
    {
        let n = lit_u32(n)?;
        return (1..=128).contains(&n).then(|| format!("Width::new({n})"));
    }
    let n = s.strip_prefix("Width::W")?;
    matches!(n, "1" | "8" | "16" | "32" | "64" | "128").then(|| s.to_string())
}

/// An integer literal for a `u128`: decimal or `0x` hex, with or without
/// the `u128` suffix.
fn konst(s: &str) -> Option<String> {
    let s = s.strip_suffix("u128").unwrap_or(s);
    let ok = match s.strip_prefix("0x") {
        Some(h) => !h.is_empty() && h.bytes().all(|c| c.is_ascii_hexdigit()),
        None => !s.is_empty() && s.bytes().all(|c| c.is_ascii_digit()),
    };
    ok.then(|| format!("{s}u128"))
}

/// A register constant's name (`CF`, `MMX_LAST`); not a call.
fn reg_name(s: &str) -> Option<&str> {
    (!s.is_empty()
        && s.bytes()
            .all(|c| c.is_ascii_uppercase() || c.is_ascii_digit() || c == b'_'))
    .then_some(s)
}

/// An operator variant's name.
fn name(s: &str) -> Option<&str> {
    (!s.is_empty() && s.bytes().all(|c| c.is_ascii_alphanumeric())).then_some(s)
}

#[cfg(test)]
mod tests {
    use super::*;

    const HEAD: &str = "use relift_cpu_x86_rt::lift::rt::{self, St};\n\npub fn A(b: &mut Builder, st: &mut St<'_>) {\n";

    #[test]
    fn a_run_becomes_one_table_and_one_call() {
        let text = format!(
            "{HEAD}    v[1] = b.konst(Width::new(8), 0x7f);\n    v[2] =\n        b.extract(v[1], 4, Width::new(4));\n    st.set(b, regs::CF, v[2], None);\n    x(v[2]);\n}}\n"
        );
        let out = tables(&text);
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
        assert_eq!(tables(&text), text);
    }

    #[test]
    fn a_helper_s_run_uses_its_slot_map() {
        let text = "use relift_cpu_x86_rt::lift::rt::{self, St};\n\npub fn h0(b: &mut Builder, st: &mut St<'_>, v: &mut [Value], i_v: &[u16; 3]) {\n    v[usize::from(i_v[1])] = b.not(v[usize::from(i_v[0])]);\n    v[usize::from(i_v[2])] =\n        b.and(v[usize::from(i_v[1])], v[usize::from(i_v[0])]);\n}\n";
        let out = tables(text);
        assert!(out.contains("    tab::run_at(b, st, v, i_v, &T0);\n}"));
        assert!(out.contains("[Op::Not(1, 0), Op::And(2, 1, 0)];"));
    }

    #[test]
    fn a_run_of_byte_uses_alone_stays_code() {
        let text = format!("{HEAD}    st.used(1);\n    st.used(2);\n}}\n");
        assert_eq!(tables(&text), text);
    }

    #[test]
    fn runs_at_another_depth_stay_apart_and_equal_runs_share_a_table() {
        let text = format!(
            "{HEAD}    v[1] = b.not(v[0]);\n    v[2] = b.not(v[1]);\n    if s_bool[0] {{\n        v[1] = b.not(v[0]);\n        v[2] = b.not(v[1]);\n    }}\n}}\n"
        );
        let out = tables(&text);
        assert_eq!(out.matches("&T0);").count(), 2);
        assert!(!out.contains("T1"));
    }
}
