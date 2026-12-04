//! Shared helpers for the runs of statements that many templates repeat.
//!
//! The staged evaluator writes every Sail function inline, so the same
//! statements (the flags of an operation, an effective address and its
//! segment checks, one lane of a vector operation) recur thousands of
//! times over the templates, each time on other slots of the template's
//! value arrays. A run that recurs becomes one helper function: it takes
//! the values of the slots its statements name as arrays, works on those
//! with constant indices (no bounds checks), and returns the slots a
//! template reads after it; each place the run was becomes one call that
//! passes that place's slots and assigns the returned ones. A helper makes
//! the same builder calls in the same order as the statements it replaces,
//! so the lifted IR is the same.

use std::collections::HashMap;
use std::fmt::Write as _;
use std::hash::{Hash, Hasher};

/// The window lengths tried, longest first.
const LENGTHS: &[usize] = &[512, 340, 228, 152, 100, 68, 45, 30, 20, 14, 10, 8, 6];

/// One template line, parsed for matching.
struct Line {
    /// Whether the line may be part of a helper.
    ok: bool,
    /// The line with every slot reference blanked, interned.
    shape: u32,
    /// The slot references in order: (array, slot).
    refs: Vec<(u32, u32)>,
    /// For each reference, the global index of the previous reference to
    /// the same slot in the same arm.
    prev: Vec<Option<usize>>,
    /// The global index of the line's first reference.
    first_ref: usize,
}

/// The slot references of `t`: (byte start, byte end, array, slot).
fn slots(t: &str) -> Vec<(usize, usize, String, u32)> {
    let b = t.as_bytes();
    let ident = |c: u8| c.is_ascii_alphanumeric() || c == b'_';
    let mut out = Vec::new();
    let mut i = 0;
    let mut in_str = false;
    while i < b.len() {
        let c = b[i];
        if in_str {
            if c == b'\\' {
                i += 2;
                continue;
            }
            if c == b'"' {
                in_str = false;
            }
            i += 1;
            continue;
        }
        if c == b'"' {
            in_str = true;
            i += 1;
            continue;
        }
        if ident(c) && (i == 0 || !ident(b[i - 1])) {
            let mut j = i;
            while j < b.len() && ident(b[j]) {
                j += 1;
            }
            let name = &t[i..j];
            let is_array = name == "v" || (name.starts_with("s_") && name.len() > 2);
            if is_array && j < b.len() && b[j] == b'[' {
                let mut k = j + 1;
                while k < b.len() && b[k].is_ascii_digit() {
                    k += 1;
                }
                if k > j + 1 && k < b.len() && b[k] == b']' {
                    let n: u32 = t[j + 1..k].parse().unwrap_or(0);
                    out.push((i, k + 1, name.to_string(), n));
                    i = k + 1;
                    continue;
                }
            }
            i = j;
            continue;
        }
        i += 1;
    }
    out
}

/// Whether statement `t` (trimmed) may go into a helper: a plain statement
/// with no control flow out of the template and no name of the template's
/// own (its encoding, its word).
fn movable(t: &str) -> bool {
    let simple = t.ends_with(';') || (t.starts_with("if ") && t.ends_with('}'));
    let count = |c: char| t.chars().filter(|&x| x == c).count();
    simple
        && count('{') == count('}')
        && count('(') == count(')')
        && count('[') == count(']')
        && !t.contains('"')
        && !t.starts_with("let ")
        && !t.starts_with("const ")
        && !t.starts_with("xh::")
        && !t.contains("return")
        && !t.contains("ENC")
        && !t.contains('?')
        && !has_ident(t, "word")
        && !t.contains("unreachable!")
}

fn has_ident(t: &str, name: &str) -> bool {
    t.split(|c: char| !(c.is_ascii_alphanumeric() || c == '_'))
        .any(|w| w == name)
}

/// A finished outlining: the templates' new text and the helpers' crate
/// body.
pub struct Outlined {
    /// The templates, in the order given.
    pub codes: Vec<String>,
    /// The helper functions' source.
    pub helpers: String,
    /// How many helpers there are.
    pub count: usize,
}

/// A helper call at a line: the helper, how many lines it replaces, and
/// the slots it is given.
type Call = (usize, usize, Vec<(u32, u32)>);

struct Helper {
    body: Vec<String>,
    /// The arrays the statements name, with how many slots of each.
    arrays: Vec<(String, usize)>,
    /// For each slot in first-use order: its array's position in `arrays`
    /// and its index in the helper's own array of that type.
    local: Vec<(usize, usize)>,
    /// Whether each slot (first-use order) is assigned in the run.
    written: Vec<bool>,
    /// The slots (first-use order) the helper returns.
    outs: Vec<usize>,
    w: bool,
    pc: bool,
}

/// Outlines the runs `codes` (flattened templates) repeat.
pub fn outline(codes: &[String]) -> Outlined {
    let mut text: Vec<&str> = Vec::new();
    let mut owner: Vec<usize> = Vec::new();
    for (k, c) in codes.iter().enumerate() {
        for l in c.lines() {
            text.push(l);
            owner.push(k);
        }
    }
    let mut shapes: HashMap<String, u32> = HashMap::new();
    let mut arrays: HashMap<String, u32> = HashMap::new();
    let mut lines: Vec<Line> = Vec::with_capacity(text.len());
    let mut nrefs = 0usize;
    let mut last: HashMap<(u32, u32), usize> = HashMap::new();
    for (i, l) in text.iter().enumerate() {
        let t = l.trim();
        if t.ends_with("=> {") || t.starts_with("pub fn ") || (i > 0 && owner[i] != owner[i - 1]) {
            last.clear();
        }
        let ok = movable(t);
        let sl = slots(t);
        let mut shape = String::with_capacity(t.len());
        let mut at = 0;
        let mut refs = Vec::new();
        let mut prev = Vec::new();
        for (s, e, a, n) in &sl {
            shape.push_str(&t[at..*s]);
            shape.push_str(a);
            shape.push_str("[]");
            at = *e;
            let na = arrays.len() as u32;
            let aid = *arrays.entry(a.clone()).or_insert(na);
            let key = (aid, *n);
            prev.push(last.get(&key).copied());
            last.insert(key, nrefs + refs.len());
            refs.push(key);
        }
        shape.push_str(&t[at..]);
        let ns = shapes.len() as u32;
        let sid = *shapes.entry(shape).or_insert(ns);
        lines.push(Line {
            ok,
            shape: sid,
            first_ref: nrefs,
            refs,
            prev,
        });
        nrefs = lines.last().map_or(nrefs, |l| l.first_ref + l.refs.len());
    }
    let n = lines.len();
    let mut last_use: HashMap<(usize, u32, u32), usize> = HashMap::new();
    for (i, l) in lines.iter().enumerate() {
        for r in &l.refs {
            last_use.insert((owner[i], r.0, r.1), i);
        }
    }
    let mut taken = vec![false; n];
    let mut calls: Vec<Option<Call>> = (0..n).map(|_| None).collect();
    let mut helpers: Vec<Helper> = Vec::new();
    let names: Vec<String> = {
        let mut v: Vec<(u32, String)> = arrays.iter().map(|(k, v)| (*v, k.clone())).collect();
        v.sort();
        v.into_iter().map(|(_, k)| k).collect()
    };
    for &len in LENGTHS {
        let mut run = vec![0usize; n + 1];
        for i in (0..n).rev() {
            run[i] = if lines[i].ok && !taken[i] {
                run[i + 1] + 1
            } else {
                0
            };
        }
        let mut by: HashMap<u64, Vec<usize>> = HashMap::new();
        for (i, r) in run.iter().enumerate().take(n) {
            if *r >= len {
                by.entry(window_hash(&lines, i, len)).or_default().push(i);
            }
        }
        let mut cands: Vec<(usize, usize, u64)> = by
            .iter()
            .filter(|(_, v)| v.len() >= 2)
            .map(|(h, v)| (v.len(), v[0], *h))
            .collect();
        cands.sort_by(|a, b| b.0.cmp(&a.0).then(a.1.cmp(&b.1)));
        for (_, _, h) in cands {
            let starts = &by[&h];
            let (key, _) = canon(&lines, starts[0], len);
            let mut pick = Vec::new();
            let mut end = 0usize;
            for &s in starts {
                if s < end || taken[s..s + len].iter().any(|&t| t) {
                    continue;
                }
                let (k2, slots) = canon(&lines, s, len);
                if k2 != key {
                    continue;
                }
                pick.push((s, slots));
                end = s + len;
            }
            let c = pick.len();
            if c < 2 || c * len <= c + len + 4 {
                continue;
            }
            let id = helpers.len();
            let mut h = helper_of(&text[pick[0].0..pick[0].0 + len]);
            let mut live = vec![false; h.written.len()];
            for (s, slots) in &pick {
                for (k, r) in slots.iter().enumerate() {
                    let after = last_use
                        .get(&(owner[*s], r.0, r.1))
                        .is_some_and(|&u| u >= s + len);
                    live[k] |= h.written[k] && after;
                }
            }
            h.outs = (0..live.len()).filter(|&k| live[k]).collect();
            helpers.push(h);
            for (s, slots) in pick {
                for t in &mut taken[s..s + len] {
                    *t = true;
                }
                calls[s] = Some((id, len, slots));
            }
        }
    }
    let mut out: Vec<String> = vec![String::new(); codes.len()];
    let mut i = 0;
    while i < n {
        let o = &mut out[owner[i]];
        match &calls[i] {
            Some((id, len, slots)) => {
                let ind = &text[i][..text[i].len() - text[i].trim_start().len()];
                let _ = writeln!(o, "{ind}{}", call_line(*id, &helpers[*id], slots, &names));
                i += len;
            }
            None => {
                o.push_str(text[i]);
                o.push('\n');
                i += 1;
            }
        }
    }
    let mut src = String::new();
    for (id, h) in helpers.iter().enumerate() {
        let _ = writeln!(src, "{}", helper_text(id, h));
    }
    Outlined {
        codes: out,
        helpers: src,
        count: helpers.len(),
    }
}

fn window_hash(lines: &[Line], i: usize, len: usize) -> u64 {
    let mut h = std::collections::hash_map::DefaultHasher::new();
    let r0 = lines[i].first_ref;
    for l in &lines[i..i + len] {
        l.shape.hash(&mut h);
        for (k, p) in l.prev.iter().enumerate() {
            let me = l.first_ref + k;
            match p {
                Some(p) if *p >= r0 => (me - p).hash(&mut h),
                _ => 0usize.hash(&mut h),
            }
        }
    }
    h.finish()
}

/// The window's exact form (shapes and the pattern of slot equality) and
/// its slots in first-use order.
fn canon(lines: &[Line], i: usize, len: usize) -> (Vec<u64>, Vec<(u32, u32)>) {
    let mut key = Vec::new();
    let mut order: Vec<(u32, u32)> = Vec::new();
    let mut idx: HashMap<(u32, u32), usize> = HashMap::new();
    for l in &lines[i..i + len] {
        key.push(u64::from(l.shape));
        for r in &l.refs {
            let k = match idx.get(r) {
                Some(k) => *k,
                None => {
                    idx.insert(*r, order.len());
                    order.push(*r);
                    order.len() - 1
                }
            };
            key.push((u64::from(r.0) << 32) | k as u64);
        }
    }
    (key, order)
}

fn helper_of(text: &[&str]) -> Helper {
    let mut idx: HashMap<(String, u32), usize> = HashMap::new();
    let mut arrays: Vec<(String, usize)> = Vec::new();
    let mut local: Vec<(usize, usize)> = Vec::new();
    let mut written: Vec<bool> = Vec::new();
    let mut body = Vec::new();
    let mut w = false;
    let mut pc = false;
    for l in text {
        let t = l.trim();
        w |= has_ident(t, "w");
        pc |= has_ident(t, "pc");
        let mut s = String::new();
        let mut at = 0;
        for (a, e, name, n) in slots(t) {
            s.push_str(&t[at..a]);
            let k = match idx.get(&(name.clone(), n)) {
                Some(k) => *k,
                None => {
                    let p = match arrays.iter().position(|(x, _)| *x == name) {
                        Some(p) => p,
                        None => {
                            arrays.push((name.clone(), 0));
                            arrays.len() - 1
                        }
                    };
                    local.push((p, arrays[p].1));
                    arrays[p].1 += 1;
                    written.push(false);
                    idx.insert((name.clone(), n), local.len() - 1);
                    local.len() - 1
                }
            };
            let rest = &t[e..];
            written[k] |= rest.starts_with(" = ");
            let _ = write!(s, "{name}[{}]", local[k].1);
            at = e;
        }
        s.push_str(&t[at..]);
        body.push(s);
    }
    Helper {
        body,
        arrays,
        local,
        written,
        outs: Vec::new(),
        w,
        pc,
    }
}

fn array_type(name: &str) -> String {
    match name.strip_prefix("s_") {
        Some(t) => t.to_string(),
        None => "Value".to_string(),
    }
}

fn helper_text(id: usize, h: &Helper) -> String {
    let mut s = format!(
        "/// Shared statements {id}.\n#[inline(never)]\npub fn h{id}(b: &mut Builder, st: &mut St<'_>"
    );
    if h.w {
        s.push_str(", w: u128");
    }
    if h.pc {
        s.push_str(", pc: u128");
    }
    for (a, k) in &h.arrays {
        let _ = write!(s, ", mut {a}: [{}; {k}]", array_type(a));
    }
    s.push(')');
    if !h.outs.is_empty() {
        let tys: Vec<String> = h
            .outs
            .iter()
            .map(|&k| array_type(&h.arrays[h.local[k].0].0))
            .collect();
        let _ = write!(s, " -> ({},)", tys.join(", "));
    }
    s.push_str(" {\n");
    for l in &h.body {
        s.push_str(l);
        s.push('\n');
    }
    if !h.outs.is_empty() {
        let vals: Vec<String> = h
            .outs
            .iter()
            .map(|&k| format!("{}[{}]", h.arrays[h.local[k].0].0, h.local[k].1))
            .collect();
        let _ = writeln!(s, "({},)", vals.join(", "));
    }
    s.push_str("}\n");
    s
}

fn call_line(id: usize, h: &Helper, slots: &[(u32, u32)], names: &[String]) -> String {
    let place = |k: usize| format!("{}[{}]", names[slots[k].0 as usize], slots[k].1);
    let mut s = String::new();
    if !h.outs.is_empty() {
        let outs: Vec<String> = h.outs.iter().map(|&k| place(k)).collect();
        let _ = write!(s, "({},) = ", outs.join(", "));
    }
    let _ = write!(s, "xh::h{id}(b, st");
    if h.w {
        s.push_str(", w");
    }
    if h.pc {
        s.push_str(", pc");
    }
    for (p, _) in h.arrays.iter().enumerate() {
        let vals: Vec<String> = (0..slots.len())
            .filter(|&k| h.local[k].0 == p)
            .map(place)
            .collect();
        let _ = write!(s, ", [{}]", vals.join(", "));
    }
    s.push_str(");");
    s
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_repeated_run_becomes_one_helper_with_each_place_s_slots() {
        let body = |a: u32, b: u32| {
            (0..8)
                .map(|k| {
                    format!(
                        "v[{}] = b.bin(BinOp::Add, v[{a}], v[{}]);\n",
                        b + k,
                        b + k + 100
                    )
                })
                .collect::<String>()
        };
        let t1 = format!("pub fn A() {{\n{}x(v[17]);\nOk(())\n}}\n", body(1, 10));
        let t2 = format!("pub fn B() {{\n{}Ok(())\n}}\n", body(7, 40));
        let o = outline(&[t1, t2]);
        assert_eq!(o.count, 1);
        assert!(
            o.codes[0].contains("(v[17],) = xh::h0(b, st, [v[10], v[1], v[110], v[11], v[111],")
        );
        assert!(o.codes[1].contains("(v[47],) = xh::h0(b, st, [v[40], v[7], v[140],"));
        assert!(o.helpers.contains("v[0] = b.bin(BinOp::Add, v[1], v[2]);"));
        assert!(o.helpers.contains("mut v: [Value; 17]) -> (Value,) {"));
        assert!(o.helpers.contains("(v[15],)\n}"));
    }

    #[test]
    fn runs_with_another_pattern_of_slot_reuse_stay_apart() {
        let a = (0..8)
            .map(|k| format!("v[{}] = b.not(v[{}]);\n", k + 1, k))
            .collect::<String>();
        let b = (0..8)
            .map(|k| format!("v[{}] = b.not(v[0]);\n", k + 1))
            .collect::<String>();
        let o = outline(&[
            format!("pub fn A() {{\n{a}}}\n"),
            format!("pub fn B() {{\n{b}}}\n"),
        ]);
        assert_eq!(o.count, 0);
    }
}
