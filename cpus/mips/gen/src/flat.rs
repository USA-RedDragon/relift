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

fn ident(c: u8) -> bool {
    c.is_ascii_alphanumeric() || c == b'_'
}

/// The binding a `let` line declares: (kind, number, byte where its value
/// starts).
fn binding(line: &str) -> Option<(usize, u32, usize)> {
    let t = line.trim_start();
    let rest = t.strip_prefix("let ")?;
    for (k, (p, ty, _, _)) in KINDS.iter().enumerate() {
        let Some(r) = rest.strip_prefix(p) else {
            continue;
        };
        let n = r.bytes().take_while(u8::is_ascii_digit).count();
        if n == 0 {
            continue;
        }
        let num: u32 = r[..n].parse().ok()?;
        let after = &r[n..];
        let decl = if ty.is_empty() {
            " = ".to_owned()
        } else {
            format!(": {ty} = ")
        };
        if let Some(v) = after.strip_prefix(decl.as_str()) {
            return Some((k, num, line.len() - v.len()));
        }
    }
    None
}

/// `code` (one template function) with its bindings in arrays when it has
/// more than [`LIMIT`] of them, else as it is.
#[must_use]
pub fn flatten(code: &str) -> String {
    let lines: Vec<&str> = code.lines().collect();
    let mut kind_of: std::collections::HashMap<(char, u32), usize> =
        std::collections::HashMap::new();
    let mut max = [0u32; 4];
    let mut count = 0usize;
    for l in &lines {
        if let Some((k, n, _)) = binding(l) {
            let first = KINDS[k].0.as_bytes()[0] as char;
            kind_of.insert((first, n), k);
            max[k] = max[k].max(n + 1);
            count += 1;
        }
    }
    if count <= LIMIT {
        return code.to_owned();
    }
    let rename = |s: &str| -> String {
        let b = s.as_bytes();
        let mut out = String::with_capacity(s.len() + 16);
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
            if (c == b'v' || c == b's') && (i == 0 || !ident(b[i - 1])) {
                let mut j = i + 1;
                while j < b.len() && b[j].is_ascii_digit() {
                    j += 1;
                }
                if j > i + 1 && (j == b.len() || !ident(b[j])) {
                    let n: u32 = s[i + 1..j].parse().unwrap_or(u32::MAX);
                    if let Some(&k) = kind_of.get(&(c as char, n)) {
                        out.push_str(KINDS[k].2);
                        out.push('[');
                        out.push_str(&s[i + 1..j]);
                        out.push(']');
                        i = j;
                        continue;
                    }
                }
            }
            out.push(c as char);
            i += 1;
        }
        out
    };
    let mut out = String::with_capacity(code.len() + 1024);
    let mut opened = false;
    for l in &lines {
        if let Some((_, _, at)) = binding(l) {
            let pad = &l[..l.len() - l.trim_start().len()];
            let t = l.trim_start();
            let name_end = t[4..]
                .bytes()
                .position(|c| !ident(c))
                .map_or(t.len(), |p| p + 4);
            out.push_str(pad);
            out.push_str(&rename(&t[4..name_end]));
            out.push_str(" = ");
            out.push_str(&rename(&l[at..]));
        } else {
            out.push_str(&rename(l));
        }
        out.push('\n');
        if !opened && l.starts_with("pub(super) fn ") && l.ends_with('{') {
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
    if !code.ends_with('\n') {
        out.pop();
    }
    out
}
