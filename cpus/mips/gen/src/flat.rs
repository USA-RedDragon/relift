//! Large templates with their bindings in arrays.
//!
//! The staged evaluator writes one `let` per value, and rustc gives every
//! `let` a lexical scope nested in the one before, so LLVM's debug-info
//! writer recurses once per binding. The GTE command template has about
//! 18,000 of them and overflowed rustc's stack (SIGBUS on macOS, SIGSEGV on
//! Linux). In a template over [`LIMIT`] bindings every `let vN = e;`
//! becomes `v[N] = e;` and every `sN` of type `T` a slot of a `T` array, so
//! the function has a handful of scopes whatever its size. The builder
//! calls and their order do not change, so the lifted IR is the same.

use std::collections::HashMap;
use std::fmt::Write as _;

use relift_sail::ir::{self, Ex, Stmt};
use relift_sail::stage::{self, Line, Template};

/// Templates with more `let` bindings than this are flattened.
pub const LIMIT: usize = 1000;

/// The binding kinds: the name prefix and declared type, the array, its
/// element type and its initial element.
const KINDS: &[(&str, &str, &str, &str)] = &[
    ("v", "", "v", "relift_ir::Value"),
    ("s", "u128", "su", "u128"),
    ("s", "i128", "si", "i128"),
    ("s", "bool", "sb", "bool"),
];

/// The binding a statement declares: (kind, number, its value). A `let`
/// the CPU layer wrote as text counts by its text.
fn binding(s: &Stmt) -> Option<(usize, u32, Ex)> {
    let (name, ty, value) = match s {
        Stmt::Let { name, ty, rhs } => (name.to_string(), ty.unwrap_or(""), rhs.clone()),
        Stmt::Text(t) => {
            let rest = t.trim_start().strip_prefix("let ")?;
            let (lhs, v) = rest.split_once(" = ")?;
            if lhs.contains(':') {
                return None;
            }
            (lhs.to_string(), "", Ex::Text(v.strip_suffix(';')?.into()))
        }
        _ => return None,
    };
    let (k, n) = KINDS.iter().enumerate().find_map(|(k, (p, t, _, _))| {
        let n = name.strip_prefix(p)?;
        (*t == ty && !n.is_empty() && n.bytes().all(|c| c.is_ascii_digit()))
            .then(|| (k, n.parse::<u32>().ok()))
    })?;
    Some((k, n?, value))
}

/// `t`'s lines with their bindings in arrays when it has more than
/// [`LIMIT`] of them; else its text as it is. A name is resolved to the
/// kind of its latest binding, in line order: the arms of a split template
/// number their bindings alike, with kinds of their own. The R3000A COP2 tape also
/// splits into bounded codegen functions.
pub fn flatten(t: &Template, shard_cop2: bool) -> Result<String, &'static str> {
    let mut kind_of: HashMap<(char, u32), usize> = HashMap::new();
    let mut max = [0u32; 4];
    let mut count = 0usize;
    for l in &t.lines {
        if let Line::Stmt(s) = l
            && let Some((k, n, _)) = binding(s)
        {
            let first = KINDS[k].0.as_bytes()[0] as char;
            kind_of.insert((first, n), k);
            max[k] = max[k].max(n + 1);
            count += 1;
        }
    }
    if count <= LIMIT {
        return Ok(t.code.clone());
    }
    let slot_in = |kind_of: &HashMap<(char, u32), usize>, w: &str| -> Option<Ex> {
        let c = w.chars().next()?;
        let digits = &w[1..];
        if !(c == 'v' || c == 's')
            || digits.is_empty()
            || !digits.bytes().all(|b| b.is_ascii_digit())
        {
            return None;
        }
        let n: u32 = digits.parse().unwrap_or(u32::MAX);
        let &k = kind_of.get(&(c, n))?;
        Some(ir::slot(KINDS[k].2, n))
    };
    let mut out = Vec::with_capacity(t.lines.len() + 4);
    let mut opened = false;
    for l in &t.lines {
        out.push(match l {
            Line::Stmt(s) => Line::Stmt(match binding(s) {
                Some((k, n, value)) => {
                    let value = value.subst(&|w: &str| slot_in(&kind_of, w));
                    let first = KINDS[k].0.as_bytes()[0] as char;
                    kind_of.insert((first, n), k);
                    Stmt::Set(ir::slot(KINDS[k].2, n), value)
                }
                None => s.subst(&|w: &str| slot_in(&kind_of, w)),
            }),
            Line::Raw(r) => Line::Raw(ir::rename_text(r, &|w: &str| {
                slot_in(&kind_of, w).map(|e| e.to_string())
            })),
        });
        if let Line::Raw(r) = l
            && !opened
            && r.starts_with("pub(super) fn ")
            && r.ends_with('{')
        {
            for (k, (_, _, arr, ty)) in KINDS.iter().enumerate() {
                if max[k] > 0 {
                    let init = if k == 0 {
                        "relift_ir::Value(0)"
                    } else if *ty == "bool" {
                        "false"
                    } else {
                        "0"
                    };
                    out.push(Line::Raw(format!(
                        "    let mut {arr}: Vec<{ty}> = vec![{init}; {}];",
                        max[k]
                    )));
                }
            }
            opened = true;
        }
    }
    if shard_cop2 {
        return split_cop2(&out);
    }
    Ok(stage::render(&out))
}

/// Give LLVM bounded bodies without changing slot or builder-call order.
fn split_cop2(lines: &[Line]) -> Result<String, &'static str> {
    const SHARD_STMTS: usize = 512;
    let first = lines
        .iter()
        .position(|l| matches!(l, Line::Stmt(_)))
        .ok_or("COP2 has no statements")?;
    let [body @ .., Line::Raw(ok), Line::Raw(close)] = &lines[first..] else {
        return Err("unexpected COP2 epilogue");
    };
    if ok != "Ok(())" || close != "}" || body.iter().any(|l| !matches!(l, Line::Stmt(_))) {
        return Err("cannot shard a COP2 template with more than one statement sequence");
    }
    let mut code = stage::render(&lines[..first]);
    let shards = body.chunks(SHARD_STMTS);
    for i in 0..shards.len() {
        let _ = writeln!(
            code,
            "cop2_part_{i:02}::emit(b, st, w, pc, &mut v, &mut su, &mut si, &mut sb)?;"
        );
    }
    code.push_str("Ok(())\n}\n");
    for (i, statements) in shards.enumerate() {
        let _ = writeln!(
            code,
            "\nmod cop2_part_{i:02} {{\nuse super::*;\n\n#[inline(never)]\n\
             pub(super) fn emit(b: &mut Builder, st: &mut St, w: u128, pc: u128, \
             v: &mut [relift_ir::Value], su: &mut [u128], si: &mut [i128], sb: &mut [bool]) -> Result<(), LiftError> {{\n\
             const ENC: Encoding = Encoding::Cop2;"
        );
        code.push_str(&stage::render(statements));
        code.push_str("Ok(())\n}\n}\n");
    }
    Ok(code)
}
