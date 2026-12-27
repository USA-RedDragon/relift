//! The data form of the Sail templates' straight-line statements, shared by
//! every template generator (`cpus/*/gen`).
//!
//! Works on the generated templates as IR lines: each run of at least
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
//!
//! [`Pass`] does the same on templates as IR lines, before any text is
//! printed: it reads builder calls from the statement trees, and only a
//! CPU layer's own statement text (state calls) by its text.

use std::cell::Cell;
use std::collections::HashMap;
use std::fmt::Write as _;

use crate::ir::{self, Ex, Stmt};
use crate::stage::Line;

/// The fewest statements a run needs to become a table.
const MIN_RUN: usize = 2;

/// What a CPU's templates look like to the pass.
#[derive(Clone, Copy, Debug)]
pub struct Spec {
    /// Whether templates name their values `vN` (rewritten to slots `v[N]`
    /// of one array, declared at the top of each template); `false` when
    /// the generator already writes slots.
    pub flatten: bool,
    /// Whether flattened slots are stored in a fixed array instead of a vector.
    pub stack_slots: bool,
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

/// The tables pass over the templates of one file as IR lines (see the
/// module documentation): [`Pass::template`] for each template in file
/// order, then [`Pass::finish`] on the printed file.
pub struct Pass<'s> {
    spec: &'s Spec,
    file: String,
    ids: HashMap<String, usize>,
    statics: String,
    runs: usize,
}

impl<'s> Pass<'s> {
    /// A pass for the file `file` (named in errors).
    #[must_use]
    pub fn new(spec: &'s Spec, file: &str) -> Pass<'s> {
        Pass {
            spec,
            file: file.to_string(),
            ids: HashMap::new(),
            statics: String::new(),
            runs: 0,
        }
    }

    /// One template's lines, flattened when the spec says so, with its runs
    /// as table calls.
    ///
    /// # Errors
    ///
    /// A table-shaped call the pass cannot read, or a helper's run for a
    /// CPU without helpers: the file, the function and the statement.
    pub fn template(&mut self, lines: &[Line]) -> Result<Vec<Line>, String> {
        let flat;
        let lines = if self.spec.flatten {
            flat = flatten_ir(lines, self.spec.stack_slots);
            &flat
        } else {
            lines
        };
        let fname = lines
            .iter()
            .find_map(|l| match l {
                Line::Raw(r) if r.contains("fn ") => Some(r.as_str()),
                _ => None,
            })
            .unwrap_or("");
        let err = |e: String, s: &Stmt| format!("{}: {fname}: {e}: {s}", self.file);
        let mut ops: Vec<Option<(String, bool)>> = Vec::with_capacity(lines.len());
        for l in lines {
            let Line::Stmt(s) = l else {
                ops.push(None);
                continue;
            };
            if let Stmt::If(_, inner) = s
                && candidate(self.spec, inner)
                && stmt_op(self.spec, inner).is_none()
            {
                unread_stmt(self.spec, inner).map_err(|e| err(e, inner))?;
            }
            if !candidate(self.spec, s) {
                ops.push(None);
                continue;
            }
            let op = stmt_op(self.spec, s);
            if op.is_none() {
                unread_stmt(self.spec, s).map_err(|e| err(e, s))?;
            }
            ops.push(op);
        }
        let mut out = Vec::with_capacity(lines.len());
        let mut k = 0;
        while k < lines.len() {
            let Some((first, at)) = &ops[k] else {
                out.push(lines[k].clone());
                k += 1;
                continue;
            };
            let mut run = vec![first.clone()];
            let mut m = k + 1;
            while let Some(Some((op, a))) = ops.get(m)
                && a == at
            {
                run.push(op.clone());
                m += 1;
            }
            if run.len() < MIN_RUN || run.iter().all(|o| o.starts_with("Op::Used(")) {
                out.extend(lines[k..m].iter().cloned());
                k = m;
                continue;
            }
            let call = if *at {
                self.spec.run_at
            } else {
                Some(self.spec.run)
            };
            let call = call.ok_or_else(|| {
                format!(
                    "{}: {fname}: a helper's run, but the CPU has no helpers",
                    self.file
                )
            })?;
            let body = run.join(", ");
            let fresh = self.ids.len();
            let id = *self.ids.entry(body.clone()).or_insert(fresh);
            if id == fresh {
                let _ = writeln!(
                    self.statics,
                    "\n/// Table {id}.\nstatic T{id}: [Op; {}] = [{body}];",
                    run.len()
                );
            }
            self.runs += 1;
            out.push(Line::Stmt(Stmt::Text(format!("{call}&T{id});").into())));
            k = m;
        }
        Ok(out)
    }

    /// The printed file `text` with the tables' `use` line and the tables;
    /// `text` as it is when no template had a run and nothing was flattened.
    #[must_use]
    pub fn finish(self, text: &str) -> String {
        if self.runs == 0 && !self.spec.flatten {
            return text.to_string();
        }
        let mut out = String::with_capacity(text.len() + self.statics.len() + 64);
        for l in text.lines() {
            out.push_str(l);
            out.push('\n');
            if l.starts_with(self.spec.after) {
                out.push_str(self.spec.use_line);
                out.push('\n');
            }
        }
        out.push_str(&self.statics);
        out
    }
}

/// Whether statement `s` may be a table entry: a write of a value slot, or
/// (for a CPU whose tables hold state) a register write or byte mark.
fn candidate(spec: &Spec, s: &Stmt) -> bool {
    match s {
        Stmt::Set(l, _) => matches!(l, Ex::Index(a, _) if &**a == "v"),
        Stmt::Code(_) | Stmt::Text(_) => starts_stmt(spec, s.to_string().trim_start()),
        _ => false,
    }
}

/// The table entry of statement `s` and whether its slots are a helper's:
/// read from the tree for a builder call, from the text for a CPU layer's
/// statement.
fn stmt_op(spec: &Spec, s: &Stmt) -> Option<(String, bool)> {
    if let Stmt::Set(lhs, Ex::Call(f, args)) = s
        && let Some(call) = f.strip_prefix("b.")
    {
        let (d, at) = slot_of(lhs)?;
        return builder_op(call, d, at, args).map(|o| (o, at));
    }
    op_of(spec, &compact(&s.to_string()))
}

/// [`unread`] of statement `s`, read as [`stmt_op`] reads it.
fn unread_stmt(spec: &Spec, s: &Stmt) -> Result<(), String> {
    if let Stmt::Set(_, Ex::Call(f, args)) = s
        && let Some(call) = f.strip_prefix("b.")
    {
        let Some(&(_, n)) = CALLS.iter().find(|(c, _)| *c == call) else {
            return Ok(());
        };
        if !args.iter().all(table_arg) {
            return Ok(());
        }
        if args.len() != n {
            return Err(format!("b.{call} with the wrong number of arguments"));
        }
        return Err("a table-shaped call the pass cannot read".into());
    }
    unread(spec, &compact(&s.to_string()))
}

/// A value slot and whether it is a helper's: `v[N]`, or
/// `v[usize::from(i_v[N]) & m_v]`.
fn slot_of(e: &Ex) -> Option<(u16, bool)> {
    let Ex::Index(a, i) = e else {
        return None;
    };
    if &**a != "v" {
        return None;
    }
    match &**i {
        Ex::Atom(n) => Some((lit_u16(n)?, false)),
        Ex::Bin(x, "&", m) if matches!(&**m, Ex::Atom(m) if &**m == "m_v") => match &**x {
            Ex::Call(f, args) if &**f == "usize::from" => match args.as_slice() {
                [Ex::Index(ia, k)] if &**ia == "i_v" => match &**k {
                    Ex::Atom(k) => Some((lit_u16(k)?, true)),
                    _ => None,
                },
                _ => None,
            },
            _ => None,
        },
        _ => None,
    }
}

/// Whether an argument has a form a table entry holds (see
/// [`table_operands`]).
fn table_arg(e: &Ex) -> bool {
    if slot_of(e).is_some() {
        return true;
    }
    match e {
        Ex::Atom(a) => table_operands(a),
        Ex::Call(f, args) if &**f == "Width::new" => {
            matches!(args.as_slice(), [Ex::Atom(n)] if n.bytes().all(|c| c.is_ascii_digit()))
        }
        _ => false,
    }
}

/// The table entry of `v[d] = b.<call>(args)`, with slots of one form.
fn builder_op(call: &str, d: u16, at: bool, args: &[Ex]) -> Option<String> {
    let slot = |e: &Ex| -> Option<u16> {
        let (n, a) = slot_of(e)?;
        (a == at).then_some(n)
    };
    let atom = |e: &Ex| -> Option<String> {
        match e {
            Ex::Atom(a) => Some(a.to_string()),
            Ex::Call(f, xs) if &**f == "Width::new" => match xs.as_slice() {
                [Ex::Atom(n)] => Some(format!("Width::new({n})")),
                _ => None,
            },
            _ => None,
        }
    };
    let w = |e: &Ex| width(&atom(e)?);
    let k = |e: &Ex| konst(&atom(e)?);
    let lo = |e: &Ex| lit_u16(&atom(e)?);
    let op = |e: &Ex, p: &str| -> Option<String> {
        let a = atom(e)?;
        name(a.strip_prefix(p)?).map(str::to_string)
    };
    Some(match (call, args) {
        ("konst", [x, c]) => format!("Op::Konst({d}, {}, {})", w(x)?, k(c)?),
        ("extract", [a, l, x]) => {
            format!("Op::Extract({d}, {}, {}, {})", slot(a)?, lo(l)?, w(x)?)
        }
        ("concat", [a, b]) => format!("Op::Concat({d}, {}, {})", slot(a)?, slot(b)?),
        ("sext", [a, x]) => format!("Op::Sext({d}, {}, {})", slot(a)?, w(x)?),
        ("zext", [a, x]) => format!("Op::Zext({d}, {}, {})", slot(a)?, w(x)?),
        ("bin", [o, a, b]) => format!(
            "Op::Bin({d}, BinOp::{}, {}, {})",
            op(o, "BinOp::")?,
            slot(a)?,
            slot(b)?
        ),
        ("cmp", [o, a, b]) => format!(
            "Op::Cmp({d}, CmpOp::{}, {}, {})",
            op(o, "CmpOp::")?,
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

/// One template's lines with its values `vN` as slots `v[N]` of one
/// array, declared after the signature.
fn flatten_ir(lines: &[Line], stack_slots: bool) -> Vec<Line> {
    let Some(sig) = lines.iter().position(|l| {
        matches!(l, Line::Raw(r) if r.starts_with("pub(super) fn ") && r.trim_end().ends_with('{'))
    }) else {
        return lines.to_vec();
    };
    let max: Cell<Option<u32>> = Cell::new(None);
    let num = |w: &str| -> Option<u32> {
        let n = w.strip_prefix('v')?;
        (n.as_bytes().first()?.is_ascii_digit())
            .then(|| n.parse().ok())
            .flatten()
    };
    let slot = |w: &str| -> Option<Ex> {
        let n = num(w)?;
        max.set(Some(max.get().map_or(n, |m| m.max(n))));
        Some(ir::slot("v", n))
    };
    let mut body = Vec::with_capacity(lines.len());
    for l in &lines[sig + 1..] {
        body.push(match l {
            Line::Raw(r) => Line::Raw(ir::rename_text(r, &|w: &str| {
                slot(w).map(|e| e.to_string())
            })),
            Line::Stmt(Stmt::Let {
                name,
                ty: None,
                rhs,
            }) if num(name).is_some() => {
                let d = slot(name).unwrap_or_else(|| ir::atom(name.clone()));
                Line::Stmt(Stmt::Set(d, rhs.subst(&slot)))
            }
            Line::Stmt(Stmt::Text(t))
                if let Some(r) = t.strip_prefix("let ")
                    && let Some((n, rest)) = r.split_once(" = ")
                    && num(n).is_some()
                    && let Some(rest) = rest.strip_suffix(';') =>
            {
                let d = slot(n).unwrap_or_else(|| ir::atom(n));
                Line::Stmt(Stmt::Set(d, ir::subst_text(&rest.into(), &slot)))
            }
            Line::Stmt(s) => Line::Stmt(s.subst(&slot)),
        });
    }
    let mut out = lines[..=sig].to_vec();
    if let Some(m) = max.get() {
        let storage = if stack_slots { "" } else { "vec!" };
        out.push(Line::Raw(format!(
            "    let mut v = {storage}[relift_ir::Value(0); {}];",
            m + 1
        )));
    }
    out.extend(body);
    out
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

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ir::{atom, b, num, slot, width};
    use crate::stage::render;

    const PLAIN: Spec = Spec {
        flatten: false,
        stack_slots: false,
        state: true,
        use_line: "use t::{self, Op};",
        after: "use rt::",
        run: "tab::run(b, st, &mut v, ",
        run_at: None,
    };

    const FLAT: Spec = Spec {
        flatten: true,
        stack_slots: false,
        state: false,
        use_line: "use t::{self, Op};",
        after: "use rt::",
        run: "tab::run(b, &mut v, ",
        run_at: None,
    };

    fn func(sig: &str, body: Vec<Stmt>) -> Vec<Line> {
        let mut l = vec![Line::Raw(sig.into())];
        l.extend(body.into_iter().map(Line::Stmt));
        l.push(Line::Raw("}".into()));
        l
    }

    fn let_v(n: u32, rhs: Ex) -> Stmt {
        Stmt::Let {
            name: format!("v{n}").into(),
            ty: None,
            rhs,
        }
    }

    fn run(spec: &Spec, f: &[Line]) -> Result<String, String> {
        let mut p = Pass::new(spec, "f.rs");
        let l = p.template(f)?;
        Ok(p.finish(&format!("use rt::x;\n\n{}", render(&l))))
    }

    const SIG: &str =
        "pub(super) fn A(word: u32, b: &mut Builder, st: &mut St) -> Result<(), LiftError> {";

    #[test]
    fn a_spec_without_state_leaves_state_calls_as_code() {
        let f = func(
            SIG,
            vec![
                Stmt::Text("let v1 = st.get(b, regs::CF);".into()),
                let_v(2, b("not", vec![atom("v1")])),
                let_v(3, b("not", vec![atom("v2")])),
            ],
        );
        let out = run(&FLAT, &f).expect("tables");
        assert!(out.contains("v[1] = st.get(b, regs::CF);\ntab::run(b, &mut v, &T0);\n"));
        assert!(out.contains("    let mut v = vec![relift_ir::Value(0); 4];\n"));
        assert!(out.contains("static T0: [Op; 2] = [Op::Not(2, 1), Op::Not(3, 2)];"));
        assert!(out.contains("use rt::x;\nuse t::{self, Op};\n"));
    }

    #[test]
    fn fixed_slots_preserve_the_builder_operations() {
        let f = func(
            SIG,
            vec![
                Stmt::Text("let v1 = st.get(b, regs::CF);".into()),
                let_v(2, b("not", vec![atom("v1")])),
                let_v(3, b("not", vec![atom("v2")])),
            ],
        );
        let vector = run(&FLAT, &f).expect("vector slots");
        let array = run(
            &Spec {
                stack_slots: true,
                ..FLAT
            },
            &f,
        )
        .expect("fixed slots");
        assert!(array.contains("    let mut v = [relift_ir::Value(0); 4];\n"));
        assert_eq!(array, vector.replacen("vec![", "[", 1));
    }

    #[test]
    fn a_spec_with_state_tables_state_calls() {
        let f = func(
            "pub fn A(b: &mut Builder, st: &mut St<'_>) {",
            vec![
                Stmt::Set(slot("v", 1), Ex::Text("st.get(b, regs::CF)".into())),
                Stmt::Code(Ex::Seq(vec![
                    Ex::Text("st.set(b, regs::ZF, ".into()),
                    slot("v", 1),
                    Ex::Text(", None);".into()),
                ])),
            ],
        );
        let out = run(&PLAIN, &f).expect("tables");
        assert!(out.contains("tab::run(b, st, &mut v, &T0);\n}"));
        assert!(out.contains("[Op::Get(1, regs::CF), Op::Set(regs::ZF, 1)];"));
    }

    #[test]
    fn a_helper_s_masked_slots_read_as_its_slots_and_need_helpers() {
        let at = |k: u32| {
            Ex::Index(
                "v".into(),
                Box::new(ir::bin(
                    ir::call("usize::from", vec![slot("i_v", k)]),
                    "&",
                    atom("m_v"),
                )),
            )
        };
        let f = func(
            "pub fn h0(b: &mut Builder, st: &mut St<'_>, v: &mut [Value], i_v: &[u16; 2]) {",
            vec![
                Stmt::Set(at(1), b("not", vec![at(0)])),
                Stmt::Set(at(0), b("not", vec![at(1)])),
            ],
        );
        let spec = Spec {
            run_at: Some("tab::run_at(b, st, v, i_v, "),
            ..PLAIN
        };
        let out = run(&spec, &f).expect("tables");
        assert!(out.contains("tab::run_at(b, st, v, i_v, &T0);\n}"));
        assert!(out.contains("[Op::Not(1, 0), Op::Not(0, 1)];"));
        assert!(run(&PLAIN, &f).is_err());
    }

    #[test]
    fn a_table_shaped_call_it_cannot_read_fails_naming_it() {
        let f = func(
            SIG,
            vec![let_v(1, b("bin", vec![atom("BinOp::Add"), atom("v0")]))],
        );
        let e = run(&FLAT, &f).expect_err("an unread call");
        assert!(
            e.contains("f.rs: ") && e.contains("b.bin with the wrong number of arguments"),
            "{e}"
        );
        let f = func(
            SIG,
            vec![let_v(
                2,
                b("extract", vec![atom("v0"), num(99_999_999), width(8)]),
            )],
        );
        let e = run(&FLAT, &f).expect_err("an unread call");
        assert!(
            e.contains("a table-shaped call the pass cannot read"),
            "{e}"
        );
        let f = func(
            SIG,
            vec![
                Stmt::Text("let xp30 = if s19 { v1 } else { v2 };".into()),
                let_v(3, b("select", vec![atom("xp30"), atom("v1"), atom("v2")])),
                let_v(4, b("konst", vec![width(8), atom("s3")])),
            ],
        );
        assert!(
            !run(&FLAT, &f)
                .expect("operands no table holds stay code")
                .contains("tab::run(")
        );
    }

    #[test]
    fn equal_runs_share_a_table_and_byte_marks_alone_stay_code() {
        let two = || {
            vec![
                let_v(1, b("not", vec![atom("v0")])),
                let_v(2, b("not", vec![atom("v1")])),
            ]
        };
        let mut p = Pass::new(&FLAT, "f.rs");
        let a = render(&p.template(&func(SIG, two())).expect("a"));
        let c = render(&p.template(&func(SIG, two())).expect("b"));
        assert!(a.contains("&T0);") && c.contains("&T0);"));
        assert!(!p.finish("").contains("T1"));
        let f = func(
            "pub fn A(b: &mut Builder, st: &mut St<'_>) {",
            vec![
                Stmt::Text("st.used(1);".into()),
                Stmt::Text("st.used(2);".into()),
            ],
        );
        assert!(!run(&PLAIN, &f).expect("tables").contains("tab::run"));
    }
}
