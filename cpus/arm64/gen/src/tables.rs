//! The data form of the templates' straight-line builder statements. Works
//! on a formatted class file (`cpus/arm64/src/lift/sail/generated/*.rs`):
//! each template's values `vN` become the slots `v[N]` of one array, and
//! each run of at least [`MIN_RUN`] statements that make one builder call
//! on slots and literals becomes a static table of
//! `crate::lift::sail::tab::Op`s and one call of `tab::run`, which makes the
//! same calls in the same order with the same operands, so the lifted IR is
//! the same. As code, those calls were most of the templates' 10.9 MB of
//! machine code, which every release link compiled again; the AArch64
//! machine outliner holds a function's code until codegen ends, so they set
//! much of the arm64 link's peak memory.

use std::collections::HashMap;
use std::fmt::Write as _;

/// The fewest statements a run needs to become a table.
const MIN_RUN: usize = 2;

/// The `use` line the tables need, put after [`AFTER`].
const USE: &str = "use crate::lift::sail::tab::{self, Op};";

/// The `use` line the tables' `use` goes after.
const AFTER: &str = "use crate::lift::sail::rt::";

/// `text`, a formatted class file, in the data form.
pub fn tables(text: &str) -> String {
    let flat = flatten(text);
    let lines: Vec<&str> = flat.lines().collect();
    let mut stmts: Vec<(usize, usize, String, Option<String>)> = Vec::new();
    let mut i = 0;
    while i < lines.len() {
        let t = lines[i].trim_start();
        if t.starts_with("v[") {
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
                stmts.push((i, j + 1, ind, op_of(&compact(&joined))));
                i = j + 1;
                continue;
            }
        }
        i += 1;
    }
    let mut runs: Vec<(usize, usize, String, Vec<String>)> = Vec::new();
    let mut k = 0;
    while k < stmts.len() {
        let Some(first) = &stmts[k].3 else {
            k += 1;
            continue;
        };
        let (start, mut end, ind) = (stmts[k].0, stmts[k].1, stmts[k].2.clone());
        let mut ops = vec![first.clone()];
        let mut m = k + 1;
        while m < stmts.len()
            && stmts[m].0 == end
            && stmts[m].2 == ind
            && let Some(op) = &stmts[m].3
        {
            ops.push(op.clone());
            end = stmts[m].1;
            m += 1;
        }
        if ops.len() >= MIN_RUN {
            runs.push((start, end, ind, ops));
        }
        k = m.max(k + 1);
    }
    let mut ids: HashMap<String, usize> = HashMap::new();
    let mut statics = String::new();
    let mut out = String::with_capacity(flat.len());
    let mut next = 0;
    for (n, l) in lines.iter().enumerate() {
        if let Some((start, end, ind, ops)) = runs.get(next)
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
                let _ = writeln!(out, "{ind}tab::run(b, &mut v, &T{id});");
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

/// `text` with each template's values `vN` as slots `v[N]` of one array,
/// declared at the top of the template.
fn flatten(text: &str) -> String {
    let mut out = String::with_capacity(text.len() + text.len() / 8);
    let mut cur: Vec<String> = Vec::new();
    let mut inside = false;
    for line in text.lines() {
        if !inside && line.starts_with("pub(super) fn ") {
            inside = true;
        }
        if inside {
            cur.push(line.to_string());
            if line == "}" {
                out.push_str(&flatten_fn(&cur));
                cur.clear();
                inside = false;
            }
        } else {
            out.push_str(line);
            out.push('\n');
        }
    }
    for l in cur {
        out.push_str(&l);
        out.push('\n');
    }
    out
}

/// One template, `lines` from its signature to its closing brace, flattened.
fn flatten_fn(lines: &[String]) -> String {
    let mut max: Option<u32> = None;
    let mut body = String::new();
    let mut sig = true;
    let mut head = String::new();
    for l in lines {
        if sig {
            head.push_str(l);
            head.push('\n');
            if l.trim_end().ends_with('{') {
                sig = false;
            }
            continue;
        }
        let r = rename(l, &mut max);
        let t = r.trim_start();
        let ind = &r[..r.len() - t.len()];
        match t.strip_prefix("let v[") {
            Some(rest) => {
                let _ = writeln!(body, "{ind}v[{rest}");
            }
            None => {
                body.push_str(&r);
                body.push('\n');
            }
        }
    }
    match max {
        Some(m) => format!(
            "{head}    let mut v = vec![relift_ir::Value(0); {}];\n{body}",
            m + 1
        ),
        None => format!("{head}{body}"),
    }
}

/// `line` with each identifier `vN` as `v[N]`, noting the largest `N`;
/// string literals are left alone.
fn rename(line: &str, max: &mut Option<u32>) -> String {
    let b = line.as_bytes();
    let ident = |x: u8| x.is_ascii_alphanumeric() || x == b'_';
    let mut out = String::with_capacity(line.len() + 16);
    let mut i = 0;
    let mut in_str = false;
    while i < b.len() {
        let c = b[i];
        if in_str {
            out.push(c as char);
            if c == b'\\' && i + 1 < b.len() {
                out.push(b[i + 1] as char);
                i += 2;
                continue;
            }
            in_str = c != b'"';
            i += 1;
            continue;
        }
        if c == b'"' {
            in_str = true;
            out.push('"');
            i += 1;
            continue;
        }
        if ident(c) && (i == 0 || !ident(b[i - 1])) {
            let mut j = i;
            while j < b.len() && ident(b[j]) {
                j += 1;
            }
            let w = &line[i..j];
            match w.strip_prefix('v').and_then(|n| n.parse::<u32>().ok()) {
                Some(n) if w.len() > 1 && w.as_bytes()[1].is_ascii_digit() => {
                    *max = Some(max.map_or(n, |m| m.max(n)));
                    let _ = write!(out, "v[{n}]");
                }
                _ => out.push_str(w),
            }
            i = j;
            continue;
        }
        out.push(c as char);
        i += 1;
    }
    out
}

/// `s` without whitespace.
fn compact(s: &str) -> String {
    s.chars().filter(|c| !c.is_whitespace()).collect()
}

/// The table entry of compact statement `s`, or `None` when it is no plain
/// builder call on slots and literals.
fn op_of(s: &str) -> Option<String> {
    let s = s.strip_suffix(';')?;
    let (d, rhs) = s.strip_prefix("v[")?.split_once("]=")?;
    let d = lit_u16(d)?;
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

fn slot(s: &str) -> Option<u16> {
    lit_u16(s.strip_prefix("v[")?.strip_suffix(']')?)
}

fn lit_u16(s: &str) -> Option<u16> {
    (!s.is_empty() && s.bytes().all(|c| c.is_ascii_digit()))
        .then(|| s.parse().ok())
        .flatten()
}

/// A width written `Width::new(N)` or `Width::WN`, as written.
fn width(s: &str) -> Option<String> {
    if let Some(n) = s
        .strip_prefix("Width::new(")
        .and_then(|r| r.strip_suffix(')'))
    {
        let n: u32 = n.parse().ok()?;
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

fn name(s: &str) -> Option<&str> {
    (!s.is_empty() && s.bytes().all(|c| c.is_ascii_alphanumeric())).then_some(s)
}

#[cfg(test)]
mod tests {
    use super::*;

    const HEAD: &str = "use crate::lift::sail::rt::{self, Kind, St, Target};\n\npub(super) fn A(word: u32, b: &mut Builder, st: &mut St) -> Result<(), LiftError> {\n";

    #[test]
    fn values_become_slots_and_a_run_becomes_one_table() {
        let text = format!(
            "{HEAD}    let s1: u128 = (w >> 0) & 0x1f;\n    let v2 = st.v_read(b, s1 as u32, 64);\n    let v3 = b.extract(v2, 0, Width::new(8));\n    let v4 =\n        b.konst(Width::new(8), 0x7f);\n    st.v_set(b, s1 as u32, v4, None);\n    Ok(())\n}}\n"
        );
        let out = tables(&text);
        assert!(out.contains("    let mut v = vec![relift_ir::Value(0); 5];\n"));
        assert!(out.contains("    v[2] = st.v_read(b, s1 as u32, 64);\n    tab::run(b, &mut v, &T0);\n    st.v_set(b, s1 as u32, v[4], None);"));
        assert!(out.contains("static T0: [Op; 2] = [Op::Extract(3, 2, 0, Width::new(8)), Op::Konst(4, Width::new(8), 0x7fu128)];"));
        assert!(out.contains("use crate::lift::sail::tab::{self, Op};"));
    }

    #[test]
    fn a_template_without_values_is_unchanged() {
        let text = format!("{HEAD}    let s1: u128 = (w >> 0) & 0x1f;\n    Ok(())\n}}\n");
        let out = tables(&text);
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
        let out = tables(&text);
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
        let out = tables(&text);
        assert_eq!(out.matches("&T0);").count(), 2);
        assert!(!out.contains("T1"));
    }
}
