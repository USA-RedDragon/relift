//! The data form of the Sail templates' straight-line statements, shared by
//! every template generator (`cpus/*/gen`).
//!
//! Works on a formatted file of generated templates: each run of at least
//! [`MIN_RUN`] statements that make one builder call (or, for a CPU whose
//! [`Spec::state`] allows it, one state call) on value slots and literals
//! becomes a static table of `relift_rtables::Op`s and one call of its
//! interpreter, which makes the same calls in the same order with the same
//! operands, so the lifted IR is the same. Equal tables are written once.
//! A CPU describes its templates with a [`Spec`]; its generator's `tables`
//! command runs [`tables`] over the files `regen.sh` wrote. As code, those
//! calls were most of relift's machine code, and the AArch64 machine
//! outliner holds a function's code until codegen ends, so they set the
//! arm64 release link's peak memory (`.work/design/sail-tables.md`).
//!
//! A table-shaped call whose operands all have a form a table holds but
//! which the pass does not read fails the pass, naming the file and line;
//! an operand of another form (a scalar, a local value, a computed
//! register) stays code by design.

use std::collections::HashMap;
use std::fmt::Write as _;

/// The fewest statements a run needs to become a table.
const MIN_RUN: usize = 2;

/// What a CPU's templates look like to the pass.
#[derive(Clone, Copy, Debug)]
pub struct Spec {
    /// Whether templates name their values `vN` (rewritten to slots `v[N]`
    /// of one array, declared at the top of each template); `false` when
    /// the generator already writes slots.
    pub flatten: bool,
    /// Whether tables may hold state calls: register reads and writes by a
    /// constant register (`st.get`, `st.set`) and byte marks (`st.used`).
    pub state: bool,
    /// The `use` line the tables need.
    pub use_line: &'static str,
    /// The line the `use` line goes after (its start).
    pub after: &'static str,
    /// A table call up to its table argument, as `tab::run(b, &mut v, `.
    pub run: &'static str,
    /// The same for a shared helper whose slots are the caller's
    /// (`v[usize::from(i_v[N])]`), when the CPU has such helpers.
    pub run_at: Option<&'static str>,
}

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
///
/// # Errors
///
/// A builder or state call of a table shape that is not a table entry and
/// has no scalar operand, which the pass would otherwise leave as code
/// unnoticed: `file` and the line, with the statement.
pub fn tables(spec: &Spec, file: &str, text: &str) -> Result<String, String> {
    let flat;
    let text = if spec.flatten {
        flat = flatten(text);
        flat.as_str()
    } else {
        text
    };
    let lines: Vec<&str> = text.lines().collect();
    let mut stmts: Vec<Stmt> = Vec::new();
    let mut i = 0;
    while i < lines.len() {
        let t = lines[i].trim_start();
        if starts_stmt(spec, t) {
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
                let c = compact(&joined);
                let op = op_of(spec, &c);
                if op.is_none() {
                    unread(spec, &c).map_err(|e| format!("{file}:{}: {e}: {c}", i + 1))?;
                }
                stmts.push(Stmt {
                    start: i,
                    end: j + 1,
                    ind,
                    op,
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
    if runs.is_empty() && !spec.flatten {
        return Ok(text.to_string());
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
                let call = if *at { spec.run_at } else { Some(spec.run) };
                let call = call.ok_or_else(|| {
                    format!(
                        "{file}:{}: a helper's run, but the CPU has no helpers",
                        start + 1
                    )
                })?;
                let _ = writeln!(out, "{ind}{call}&T{id});");
            }
            if n + 1 == *end {
                next += 1;
            }
            continue;
        }
        out.push_str(l);
        out.push('\n');
        if l.starts_with(spec.after) {
            out.push_str(spec.use_line);
            out.push('\n');
        }
    }
    out.push_str(&statics);
    Ok(out)
}

/// The builder calls a table entry can make, with their argument counts.
const CALLS: &[(&str, usize)] = &[
    ("konst", 2),
    ("extract", 3),
    ("concat", 2),
    ("sext", 2),
    ("zext", 2),
    ("bin", 3),
    ("cmp", 3),
    ("select", 3),
    ("not", 1),
    ("and", 2),
    ("or", 2),
];

/// Checks compact statement `s` that is no table entry: `Ok` when it is no
/// table shape or has an operand computed from scalars (which a table
/// cannot hold), an error when it is a table shape the pass failed to read.
fn unread(spec: &Spec, s: &str) -> Result<(), String> {
    let p = s.replace("v[usize::from(i_v[", "v[").replace("])]", "]");
    let p = p.strip_suffix(';').unwrap_or(&p);
    let state_call = |r: &str| r.starts_with("st.");
    if !spec.state && (state_call(p) || p.split_once("]=").is_some_and(|(_, r)| state_call(r))) {
        return Ok(());
    }
    let args = if let Some(a) = p.strip_prefix("st.used(") {
        a.strip_suffix(')').unwrap_or(a).to_string()
    } else if let Some(a) = p.strip_prefix("st.get(b,") {
        match const_reg(a.strip_suffix(')').unwrap_or(a)) {
            Some(a) => a,
            None => return Ok(()),
        }
    } else if let Some(a) = p.strip_prefix("st.set(b,") {
        match a.strip_suffix(",None)").and_then(const_reg) {
            Some(a) => a,
            None => return Ok(()),
        }
    } else if let Some((_, rhs)) = p.strip_prefix("v[").and_then(|r| r.split_once("]=")) {
        if let Some(a) = rhs.strip_prefix("st.get(b,") {
            match const_reg(a.strip_suffix(')').unwrap_or(a)) {
                Some(a) => a,
                None => return Ok(()),
            }
        } else {
            let Some((call, a)) = rhs.strip_prefix("b.").and_then(|r| r.split_once('(')) else {
                return Ok(());
            };
            let Some(&(_, n)) = CALLS.iter().find(|(c, _)| *c == call) else {
                return Ok(());
            };
            let a = a.strip_suffix(')').unwrap_or(a);
            if table_operands(a) && top_level_args(a) != n {
                return Err(format!("b.{call} with the wrong number of arguments"));
            }
            a.to_string()
        }
    } else {
        return Ok(());
    };
    if !table_operands(&args) {
        Ok(())
    } else {
        Err("a table-shaped call the pass cannot read".into())
    }
}

/// `a`, the arguments of a state call, when its register (the first
/// argument) is a constant `regs::NAME`; `None` for a register a function
/// computes (`regs::seg(0)`), which no static table can hold.
fn const_reg(a: &str) -> Option<String> {
    let reg = a.split(',').next()?.strip_prefix("regs::")?;
    reg_name(reg).map(|_| a.to_string())
}

/// Whether every top-level argument in `a` has a form a table entry holds:
/// a slot `v[N]`, an integer literal, a width, an operator, a constant
/// register or `None`. An argument of any other form (a scalar, a local
/// value, an expression) is one no table can hold.
fn table_operands(a: &str) -> bool {
    let mut depth = 0i32;
    let mut parts = Vec::new();
    let mut cur = String::new();
    for c in a.chars() {
        match c {
            '(' | '[' => depth += 1,
            ')' | ']' => depth -= 1,
            _ => {}
        }
        if c == ',' && depth == 0 {
            parts.push(std::mem::take(&mut cur));
        } else {
            cur.push(c);
        }
    }
    parts.push(cur);
    let digits = |s: &str| !s.is_empty() && s.bytes().all(|c| c.is_ascii_digit());
    let word = |s: &str| !s.is_empty() && s.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_');
    parts.iter().all(|p| {
        let lit = p.strip_suffix("u128").unwrap_or(p);
        p.strip_prefix("v[")
            .and_then(|r| r.strip_suffix(']'))
            .is_some_and(digits)
            || digits(lit)
            || lit
                .strip_prefix("0x")
                .is_some_and(|h| !h.is_empty() && h.bytes().all(|c| c.is_ascii_hexdigit()))
            || p.strip_prefix("Width::new(")
                .and_then(|r| r.strip_suffix(')'))
                .is_some_and(digits)
            || p.strip_prefix("Width::W").is_some_and(digits)
            || p.strip_prefix("BinOp::").is_some_and(word)
            || p.strip_prefix("CmpOp::").is_some_and(word)
            || p.strip_prefix("regs::").is_some_and(word)
            || p == "None"
    })
}

/// The number of arguments in `a`, split at commas outside brackets.
fn top_level_args(a: &str) -> usize {
    if a.is_empty() {
        return 0;
    }
    let mut depth = 0i32;
    let mut n = 1;
    for c in a.chars() {
        match c {
            '(' | '[' => depth += 1,
            ')' | ']' => depth -= 1,
            ',' if depth == 0 => n += 1,
            _ => {}
        }
    }
    n
}

/// Whether trimmed line `t` starts a statement that may be a table entry.
fn starts_stmt(spec: &Spec, t: &str) -> bool {
    t.starts_with("v[") || (spec.state && (t.starts_with("st.set(b,") || t.starts_with("st.used(")))
}

/// `s` without whitespace, without the trailing comma rustfmt writes after
/// the last argument of a call it breaks over lines, and with a helper's
/// masked slot (`v[usize::from(i_v[N]) & m_v]`, the same slot for the
/// power-of-two arrays the templates pass) written as its plain form.
fn compact(s: &str) -> String {
    let c: String = s.chars().filter(|c| !c.is_whitespace()).collect();
    c.replace(",)", ")").replace(")&m_v]", ")]")
}

/// The table entry of compact statement `s` and whether its slots are a
/// helper's (`v[usize::from(i_v[N])]`, all of them), or `None` when it is
/// no plain builder or state call on slots and literals.
fn op_of(spec: &Spec, s: &str) -> Option<(String, bool)> {
    const AT: &str = "v[usize::from(i_v[";
    if s.contains(AT) {
        let plain = s.replace(AT, "v[").replace("])]", "]");
        return (!plain.contains("i_v") && !plain.contains("usize"))
            .then(|| op_plain(spec, &plain))
            .flatten()
            .map(|o| (o, true));
    }
    op_plain(spec, s).map(|o| (o, false))
}

/// The table entry of compact statement `s` whose slots are written `v[N]`.
fn op_plain(spec: &Spec, s: &str) -> Option<String> {
    let s = s.strip_suffix(';')?;
    if !spec.state
        && (s.starts_with("st.")
            || s.split_once("]=")
                .is_some_and(|(_, r)| r.starts_with("st.")))
    {
        return None;
    }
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

#[cfg(test)]
mod tests {
    use super::*;

    const PLAIN: Spec = Spec {
        flatten: false,
        state: true,
        use_line: "use t::{self, Op};",
        after: "use rt::",
        run: "tab::run(b, st, &mut v, ",
        run_at: None,
    };

    const FLAT: Spec = Spec {
        flatten: true,
        state: false,
        use_line: "use t::{self, Op};",
        after: "use rt::",
        run: "tab::run(b, &mut v, ",
        run_at: None,
    };

    #[test]
    fn a_spec_without_state_leaves_state_calls_as_code() {
        let text = "use rt::x;\n\npub(super) fn A(word: u32, b: &mut Builder, st: &mut St) -> Result<(), LiftError> {\n    let v1 = st.get(b, regs::CF);\n    let v2 = b.not(v1);\n    let v3 = b.not(v2);\n    Ok(())\n}\n";
        let out = tables(&FLAT, "f.rs", text).expect("tables");
        assert!(out.contains("    v[1] = st.get(b, regs::CF);\n    tab::run(b, &mut v, &T0);\n"));
        assert!(out.contains("static T0: [Op; 2] = [Op::Not(2, 1), Op::Not(3, 2)];"));
    }

    #[test]
    fn a_spec_with_state_tables_state_calls() {
        let text = "use rt::x;\n\npub fn A(b: &mut Builder, st: &mut St<'_>) {\n    v[1] = st.get(b, regs::CF);\n    st.set(b, regs::ZF, v[1], None);\n}\n";
        let out = tables(&PLAIN, "f.rs", text).expect("tables");
        assert!(out.contains("    tab::run(b, st, &mut v, &T0);\n}"));
        assert!(out.contains("[Op::Get(1, regs::CF), Op::Set(regs::ZF, 1)];"));
    }

    #[test]
    fn a_helper_s_masked_slots_read_as_its_slots() {
        let spec = Spec {
            run_at: Some("tab::run_at(b, st, v, i_v, "),
            ..PLAIN
        };
        let text = "use rt::x;\n\npub fn h0(b: &mut Builder, st: &mut St<'_>, v: &mut [Value], i_v: &[u16; 2]) {\n    let m_v = v.len().wrapping_sub(1);\n    v[usize::from(i_v[1]) & m_v] = b.not(v[usize::from(i_v[0]) & m_v]);\n    v[usize::from(i_v[0]) & m_v] = b.not(v[usize::from(i_v[1]) & m_v]);\n}\n";
        let out = tables(&spec, "f.rs", text).expect("tables");
        assert!(out.contains("    tab::run_at(b, st, v, i_v, &T0);\n}"));
        assert!(out.contains("[Op::Not(1, 0), Op::Not(0, 1)];"));
    }

    #[test]
    fn a_helper_run_for_a_cpu_without_helpers_fails() {
        let text = "use rt::x;\n\npub fn h0(b: &mut Builder, v: &mut [Value], i_v: &[u16; 2]) {\n    v[usize::from(i_v[1])] = b.not(v[usize::from(i_v[0])]);\n    v[usize::from(i_v[0])] = b.not(v[usize::from(i_v[1])]);\n}\n";
        assert!(tables(&PLAIN, "f.rs", text).is_err());
    }
}
