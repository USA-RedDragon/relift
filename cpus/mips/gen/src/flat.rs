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

use relift_sail::ir::{self, Stmt};
use relift_sail::stage::{Line, Template};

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

/// The binding a statement declares: (kind, number, the value's text with
/// its `;`). A `let` the CPU layer wrote as text counts by its text.
fn binding(s: &Stmt) -> Option<(usize, u32, String)> {
    let (name, ty, value) = match s {
        Stmt::Let { name, ty, rhs } => (name.to_string(), ty.unwrap_or(""), format!("{rhs};")),
        Stmt::Text(t) => {
            let rest = t.trim_start().strip_prefix("let ")?;
            let (lhs, v) = rest.split_once(" = ")?;
            if lhs.contains(':') {
                return None;
            }
            (lhs.to_string(), "", v.to_string())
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
/// [`LIMIT`] of them, as text; else its text as it is.
#[must_use]
pub fn flatten(t: &Template) -> String {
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
        return t.code.clone();
    }
    let slot = |w: &str| -> Option<String> {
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
        Some(format!("{}[{digits}]", KINDS[k].2))
    };
    let mut out = String::with_capacity(t.code.len() + 1024);
    let mut opened = false;
    for l in &t.lines {
        match l {
            Line::Stmt(s) => match binding(s) {
                Some((_, _, value)) => {
                    let name = s.def().map_or_else(
                        || {
                            let t = s.to_string();
                            t[4..].split(" = ").next().unwrap_or("").to_string()
                        },
                        str::to_string,
                    );
                    out.push_str(&ir::rename_text(&name, &slot));
                    out.push_str(" = ");
                    out.push_str(&ir::rename_text(&value, &slot));
                }
                None => out.push_str(&s.rename(&slot).to_string()),
            },
            Line::Raw(r) => out.push_str(&ir::rename_text(r, &slot)),
        }
        out.push('\n');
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
                    out.push_str(&format!(
                        "    let mut {arr}: Vec<{ty}> = vec![{init}; {}];\n",
                        max[k]
                    ));
                }
            }
            opened = true;
        }
    }
    out
}
