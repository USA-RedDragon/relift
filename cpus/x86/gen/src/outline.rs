//! Shared helpers for the runs of statements that many templates repeat.
//!
//! The staged evaluator writes every Sail function inline, so the same
//! statements (the flags of an operation, an effective address and its
//! segment checks, one lane of a vector operation) recur thousands of
//! times over the templates, each time on other slots of the template's
//! value arrays. A run that recurs becomes one helper function: it takes
//! the template's arrays and, per array, the template slots its own slots
//! stand for, and reads and writes the template's slots in place; each
//! place the run was becomes one call that passes the template's arrays and
//! that place's slot numbers (a constant table). Nothing is copied in or
//! out: passing the slots' values by array and returning the written ones
//! made every call site and helper copy and clear hundreds of values, which
//! link-time optimization compiled again at each of the 15,000 calls. A
//! helper makes the same builder calls in the same order as the statements
//! it replaces, and writes the same slots, so the lifted IR is the same.
//!
//! A helper reads slot `k` as `a[usize::from(i_a[k]) & m_a]`, with
//! `m_a = a.len() - 1` once per array. Template arrays have power-of-two
//! lengths, so for every slot a template passes (always under its array's
//! length) the mask leaves the index as it is; it only lets the compiler see
//! the index is in range, which drops a bounds check per access (about a
//! third of the helpers' machine code, which the release link compiled
//! again at each of the 33,000 accesses).

use std::collections::HashMap;
use std::fmt::Write as _;
use std::hash::{Hash, Hasher};

use relift_sail::ir::{self, Ex, Stmt};
use relift_sail::stage::Line as Ln;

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

/// Whether `a` names a template value array (`v`, `s_<type>`).
fn is_array(a: &str) -> bool {
    a == "v" || (a.starts_with("s_") && a.len() > 2)
}

/// A slot of a template value array: (array, slot).
fn slot_ref(e: &Ex) -> Option<(&str, u32)> {
    ir::plain_slot(e).filter(|(a, _)| is_array(a))
}

/// Whether frame text or a CPU layer's statement text `t` (trimmed) may go
/// into a helper: a plain statement with no control flow out of the
/// template and no name of the template's own (its encoding, its word).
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

/// [`movable`] of a statement, read from its tree: a slot write, an
/// effect or a guarded one whose pieces name nothing of the template's
/// own and leave no bracket open. A CPU layer's text is read as text.
fn movable_stmt(s: &Stmt) -> bool {
    match s {
        Stmt::Let { .. } | Stmt::Throw(_) => false,
        Stmt::Text(_) | Stmt::Code(_) => movable(s.to_string().trim()),
        Stmt::Set(..) | Stmt::If(..) | Stmt::Expr(_) => {
            let mut ok = true;
            let mut depth = [0i64; 3];
            s.pieces(&mut |p| {
                ok &= !(p.contains('"')
                    || p.contains("return")
                    || p.contains("ENC")
                    || p.contains('?')
                    || p.contains("unreachable!")
                    || has_ident(p, "word"));
                for c in p.chars() {
                    match c {
                        '{' => depth[0] += 1,
                        '}' => depth[0] -= 1,
                        '(' => depth[1] += 1,
                        ')' => depth[1] -= 1,
                        '[' => depth[2] += 1,
                        ']' => depth[2] -= 1,
                        _ => {}
                    }
                }
            });
            ok && depth == [0; 3]
        }
    }
}

fn has_ident(t: &str, name: &str) -> bool {
    t.split(|c: char| !(c.is_ascii_alphanumeric() || c == '_'))
        .any(|w| w == name)
}

/// A finished outlining: the templates' new lines and the helpers.
pub struct Outlined {
    /// The templates, in the order given.
    pub codes: Vec<Vec<Ln>>,
    /// The helper functions, each as its lines.
    pub helpers: Vec<Vec<Ln>>,
    /// How many helpers there are.
    pub count: usize,
}

/// A helper call at a line: the helper, how many lines it replaces, and
/// the slots it is given.
type Call = (usize, usize, Vec<(u32, u32)>);

struct Helper {
    body: Vec<Ln>,
    /// The arrays the statements name, with how many slots of each.
    arrays: Vec<(String, usize)>,
    /// For each slot in first-use order: its array's position in `arrays`
    /// and its index among the helper's slots of that array.
    local: Vec<(usize, usize)>,
    w: bool,
    pc: bool,
}

/// A line's blanked shape and its slot references in order.
fn shape_of(l: &Ln) -> (String, Vec<(String, u32)>) {
    match l {
        Ln::Raw(r) => (r.trim().to_string(), Vec::new()),
        Ln::Stmt(s) => {
            let mut refs = Vec::new();
            let blank = s.map(&mut |e| {
                let (a, n) = slot_ref(e)?;
                refs.push((a.to_string(), n));
                Some(ir::atom(format!("{a}[]")))
            });
            (blank.to_string(), refs)
        }
    }
}

/// Outlines the runs `codes` (flattened templates) repeat.
pub fn outline(codes: &[Vec<Ln>]) -> Outlined {
    let mut text: Vec<&Ln> = Vec::new();
    let mut owner: Vec<usize> = Vec::new();
    for (k, c) in codes.iter().enumerate() {
        for l in c {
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
        let frame = match l {
            Ln::Raw(r) => {
                let t = r.trim();
                t.ends_with("=> {") || t.starts_with("pub fn ")
            }
            Ln::Stmt(_) => false,
        };
        if frame || (i > 0 && owner[i] != owner[i - 1]) {
            last.clear();
        }
        let ok = match l {
            Ln::Raw(r) => movable(r.trim()),
            Ln::Stmt(s) => movable_stmt(s),
        };
        let (shape, sl) = shape_of(l);
        let mut refs = Vec::new();
        let mut prev = Vec::new();
        for (a, n) in sl {
            let na = arrays.len() as u32;
            let aid = *arrays.entry(a).or_insert(na);
            let key = (aid, n);
            prev.push(last.get(&key).copied());
            last.insert(key, nrefs + refs.len());
            refs.push(key);
        }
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
    let mut taken = vec![false; n];
    let mut calls: Vec<Option<Call>> = (0..n).map(|_| None).collect();
    let mut helpers: Vec<Helper> = Vec::new();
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
            helpers.push(helper_of(&text[pick[0].0..pick[0].0 + len]));
            for (s, slots) in pick {
                for t in &mut taken[s..s + len] {
                    *t = true;
                }
                calls[s] = Some((id, len, slots));
            }
        }
    }
    let mut out: Vec<Vec<Ln>> = vec![Vec::new(); codes.len()];
    let mut i = 0;
    while i < n {
        let o = &mut out[owner[i]];
        match &calls[i] {
            Some((id, len, slots)) => {
                o.push(Ln::Stmt(call_stmt(*id, &helpers[*id], slots)));
                i += len;
            }
            None => {
                o.push(text[i].clone());
                i += 1;
            }
        }
    }
    let src = helpers
        .iter()
        .enumerate()
        .map(|(id, h)| helper_lines(id, h))
        .collect();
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

fn helper_of(text: &[&Ln]) -> Helper {
    let mut idx: HashMap<(String, u32), usize> = HashMap::new();
    let mut arrays: Vec<(String, usize)> = Vec::new();
    let mut local: Vec<(usize, usize)> = Vec::new();
    let mut body = Vec::new();
    let mut w = false;
    let mut pc = false;
    for l in text {
        let s = match l {
            Ln::Raw(r) => {
                let t = r.trim();
                w |= has_ident(t, "w");
                pc |= has_ident(t, "pc");
                body.push(Ln::Raw(t.to_string()));
                continue;
            }
            Ln::Stmt(s) => s,
        };
        s.pieces(&mut |p| {
            w |= has_ident(p, "w");
            pc |= has_ident(p, "pc");
        });
        let m = s.map(&mut |e| {
            let (name, n) = slot_ref(e)?;
            let k = match idx.get(&(name.to_string(), n)) {
                Some(k) => *k,
                None => {
                    let p = match arrays.iter().position(|(x, _)| x == name) {
                        Some(p) => p,
                        None => {
                            arrays.push((name.to_string(), 0));
                            arrays.len() - 1
                        }
                    };
                    local.push((p, arrays[p].1));
                    arrays[p].1 += 1;
                    idx.insert((name.to_string(), n), local.len() - 1);
                    local.len() - 1
                }
            };
            Some(at_slot(name, local[k].1))
        });
        body.push(Ln::Stmt(m));
    }
    Helper {
        body,
        arrays,
        local,
        w,
        pc,
    }
}

/// A helper's slot `k` of array `a`: `a[usize::from(i_a[k]) & m_a]`.
fn at_slot(a: &str, k: usize) -> Ex {
    let i = ir::call("usize::from", vec![ir::slot(&format!("i_{a}"), k as u32)]);
    Ex::Index(
        a.into(),
        Box::new(ir::bin(i, "&", ir::atom(format!("m_{a}")))),
    )
}

fn array_type(name: &str) -> String {
    match name.strip_prefix("s_") {
        Some(t) => t.to_string(),
        None => "Value".to_string(),
    }
}

fn helper_lines(id: usize, h: &Helper) -> Vec<Ln> {
    let mut sig = format!("pub fn h{id}(b: &mut Builder, st: &mut St<'_>");
    if h.w {
        sig.push_str(", w: u128");
    }
    if h.pc {
        sig.push_str(", pc: u128");
    }
    for (a, k) in &h.arrays {
        let _ = write!(sig, ", {a}: &mut [{}], i_{a}: &[u16; {k}]", array_type(a));
    }
    sig.push_str(") {");
    let mut out = vec![
        Ln::Raw(format!("/// Shared statements {id}.")),
        Ln::Raw("#[inline(never)]".into()),
        Ln::Raw(sig),
    ];
    for (a, _) in &h.arrays {
        out.push(Ln::Raw(format!("let m_{a} = {a}.len().wrapping_sub(1);")));
    }
    out.extend(h.body.iter().cloned());
    out.push(Ln::Raw("}".into()));
    out
}

fn call_stmt(id: usize, h: &Helper, slots: &[(u32, u32)]) -> Stmt {
    let mut args = vec![ir::atom("b"), ir::atom("st")];
    if h.w {
        args.push(ir::atom("w"));
    }
    if h.pc {
        args.push(ir::atom("pc"));
    }
    for (p, (a, _)) in h.arrays.iter().enumerate() {
        let vals: Vec<String> = (0..slots.len())
            .filter(|&k| h.local[k].0 == p)
            .map(|k| slots[k].1.to_string())
            .collect();
        args.push(ir::atom(format!("&mut {a}")));
        args.push(ir::atom(format!("&[{}]", vals.join(", "))));
    }
    Stmt::Expr(ir::call(&format!("xh::h{id}"), args))
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_sail::stage::render;

    fn set(d: u32, rhs: Ex) -> Ln {
        Ln::Stmt(Stmt::Set(ir::slot("v", d), rhs))
    }

    fn add(a: u32, b: u32) -> Ex {
        ir::b(
            "bin",
            vec![ir::atom("BinOp::Add"), ir::slot("v", a), ir::slot("v", b)],
        )
    }

    fn text(code: &[Ln], helpers: &[Vec<Ln>]) -> (String, String) {
        let h: String = helpers.iter().map(|h| render(h) + "\n").collect();
        (render(code), h)
    }

    #[test]
    fn a_repeated_run_becomes_one_helper_with_each_place_s_slots() {
        let body = |a: u32, b: u32| -> Vec<Ln> {
            (0..8).map(|k| set(b + k, add(a, b + k + 100))).collect()
        };
        let mut t1 = vec![Ln::Raw("pub fn A() {".into())];
        t1.extend(body(1, 10));
        t1.push(Ln::Stmt(Stmt::Expr(ir::call("x", vec![ir::slot("v", 17)]))));
        t1.extend([Ln::Raw("Ok(())".into()), Ln::Raw("}".into())]);
        let mut t2 = vec![Ln::Raw("pub fn B() {".into())];
        t2.extend(body(7, 40));
        t2.extend([Ln::Raw("Ok(())".into()), Ln::Raw("}".into())]);
        let o = outline(&[t1, t2]);
        assert_eq!(o.count, 1);
        let (c0, h) = text(&o.codes[0], &o.helpers);
        let (c1, _) = text(&o.codes[1], &[]);
        assert!(c0.contains("xh::h0(b, st, &mut v, &[10, 1, 110, 11, 111, 12, 112, 13,"));
        assert!(c0.contains("17, 117]);\nx(v[17]);"));
        assert!(c1.contains("xh::h0(b, st, &mut v, &[40, 7, 140, 41, 141,"));
        assert!(h.contains(
            "v[usize::from(i_v[0]) & m_v] = b.bin(BinOp::Add, v[usize::from(i_v[1]) & m_v], v[usize::from(i_v[2]) & m_v]);"
        ));
        assert!(
            h.contains("v: &mut [Value], i_v: &[u16; 17]) {\nlet m_v = v.len().wrapping_sub(1);\n")
        );
    }

    #[test]
    fn runs_with_another_pattern_of_slot_reuse_stay_apart() {
        let not = |a: u32| ir::b("not", vec![ir::slot("v", a)]);
        let mut a = vec![Ln::Raw("pub fn A() {".into())];
        a.extend((0..8).map(|k| set(k + 1, not(k))));
        a.push(Ln::Raw("}".into()));
        let mut b = vec![Ln::Raw("pub fn B() {".into())];
        b.extend((0..8).map(|k| set(k + 1, not(0))));
        b.push(Ln::Raw("}".into()));
        let o = outline(&[a, b]);
        assert_eq!(o.count, 0);
    }

    #[test]
    fn a_statement_naming_the_word_or_returning_stays_in_the_template() {
        assert!(movable_stmt(&Stmt::Set(ir::slot("v", 1), add(2, 3))));
        let word = Stmt::Set(ir::slot("v", 1), ir::call("f", vec![ir::atom("word")]));
        assert!(!movable_stmt(&word));
        let throw = Stmt::If(ir::atom("s1"), Box::new(Stmt::Throw("Undefined")));
        assert!(!movable_stmt(&throw));
    }
}
