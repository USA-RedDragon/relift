//! Rust dispatch tables, read with syn: the arms of the first `match` that
//! starts inside a `coverage:region` of a `.rs` file.
//!
//! An arm pattern is an integer literal, a path to a `const` of the same
//! file with an integer value, an or-pattern of those, or a range of them
//! (`A..=B`). Wildcards and bindings handle no id.

use std::collections::BTreeMap;

use syn::spanned::Spanned;
use syn::visit::Visit;

use crate::scan::{self, Region};

/// The integer `const`s of a file, by name.
fn consts(file: &syn::File) -> BTreeMap<String, i128> {
    struct V(BTreeMap<String, i128>);
    impl<'ast> Visit<'ast> for V {
        fn visit_item_const(&mut self, c: &'ast syn::ItemConst) {
            if let Some(v) = int_expr(&c.expr, &BTreeMap::new()) {
                self.0.insert(c.ident.to_string(), v);
            }
        }
    }
    let mut v = V(BTreeMap::new());
    v.visit_file(file);
    v.0
}

fn int_expr(e: &syn::Expr, names: &BTreeMap<String, i128>) -> Option<i128> {
    match e {
        syn::Expr::Lit(l) => match &l.lit {
            syn::Lit::Int(i) => scan::parse_int(&i.to_string()),
            _ => None,
        },
        syn::Expr::Path(p) => names
            .get(&p.path.segments.last()?.ident.to_string())
            .copied(),
        syn::Expr::Paren(p) => int_expr(&p.expr, names),
        syn::Expr::Group(g) => int_expr(&g.expr, names),
        syn::Expr::Unary(u) if matches!(u.op, syn::UnOp::Neg(_)) => {
            int_expr(&u.expr, names).map(|v| -v)
        }
        _ => None,
    }
}

/// One arm key: a value, or an inclusive range.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Key {
    One(i128, usize),
    Range(i128, i128, usize),
    Unread(String, usize),
}

fn pat_keys(p: &syn::Pat, names: &BTreeMap<String, i128>, out: &mut Vec<Key>) {
    let line = p.span().start().line;
    match p {
        syn::Pat::Or(o) => {
            for c in &o.cases {
                pat_keys(c, names, out);
            }
        }
        syn::Pat::Paren(x) => pat_keys(&x.pat, names, out),
        syn::Pat::Lit(l) => match int_expr(&syn::Expr::Lit(l.clone()), names) {
            Some(v) => out.push(Key::One(v, line)),
            None => out.push(Key::Unread(
                "a literal that is no integer".to_string(),
                line,
            )),
        },
        syn::Pat::Path(x) => match int_expr(&syn::Expr::Path(x.clone()), names) {
            Some(v) => out.push(Key::One(v, line)),
            None => out.push(Key::Unread(
                x.path
                    .segments
                    .iter()
                    .map(|s| s.ident.to_string())
                    .collect::<Vec<_>>()
                    .join("::"),
                line,
            )),
        },
        syn::Pat::Range(r) => {
            let lo = r.start.as_deref().and_then(|e| int_expr(e, names));
            let hi = r.end.as_deref().and_then(|e| int_expr(e, names));
            let closed = matches!(r.limits, syn::RangeLimits::Closed(_));
            match (lo, hi) {
                (Some(lo), Some(hi)) => {
                    out.push(Key::Range(lo, if closed { hi } else { hi - 1 }, line))
                }
                _ => out.push(Key::Unread("an open range".to_string(), line)),
            }
        }
        // A bare name is a const of the file, or else a binding.
        syn::Pat::Ident(i) if i.subpat.is_none() => {
            if let Some(v) = names.get(&i.ident.to_string()) {
                out.push(Key::One(*v, line));
            }
        }
        // `_`, other bindings and struct patterns name no id.
        _ => {}
    }
}

/// The arm keys of the first `match` that starts inside the region, its
/// lines counted in the whole file.
pub fn match_keys(text: &str, region: &Region) -> Result<Vec<Key>, String> {
    let file = syn::parse_file(text)
        .map_err(|e| format!("{}: does not parse as Rust: {e}", region.file))?;
    let names = consts(&file);
    let first = region.line;
    let last = region.line + region.body.lines().count();
    struct V<'a> {
        first: usize,
        last: usize,
        found: Option<&'a syn::ExprMatch>,
    }
    impl<'a> Visit<'a> for V<'a> {
        fn visit_expr_match(&mut self, m: &'a syn::ExprMatch) {
            let line = m.span().start().line;
            if self.found.is_none() && line >= self.first && line < self.last {
                self.found = Some(m);
                return;
            }
            syn::visit::visit_expr_match(self, m);
        }
    }
    let mut v = V {
        first,
        last,
        found: None,
    };
    v.visit_file(&file);
    let Some(m) = v.found else {
        return Err(format!(
            "{}:{}: coverage:region {} holds no match",
            region.file,
            region.line - 1,
            region.name
        ));
    };
    let mut keys = Vec::new();
    for arm in &m.arms {
        pat_keys(&arm.pat, &names, &mut keys);
    }
    Ok(keys)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::scan::Sources;
    use std::path::Path;

    #[test]
    fn arms_resolve_consts_ors_and_ranges() {
        let t = "pub const A: u32 = 4;\nconst B: u32 = 0x10;\nfn f(k: u32) {\n    // coverage:region w/r\n    match k {\n        A | 1 => {}\n        B if k > 0 => {}\n        20..=22 => {}\n        _ => {}\n    }\n    // coverage:end\n    match k { 99 => {} _ => {} }\n}\n";
        let s = Sources::from_texts(Path::new("/r"), &[("x.rs", t)]);
        let keys = match_keys(t, &s.regions[0]).unwrap();
        assert_eq!(
            keys,
            [
                Key::One(4, 6),
                Key::One(1, 6),
                Key::One(16, 7),
                Key::Range(20, 22, 8)
            ]
        );
    }
}
