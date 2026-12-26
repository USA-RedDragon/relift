//! Sail mappings (`mapping f : A <-> B = { ... }` and the clauses of a
//! scattered `mapping clause f = a <-> b`) read in the decode direction: a
//! mapping whose bit-vector side is an instruction word becomes one decode
//! row per alternative, with the nested mappings of its bit side (register
//! fields, enum fields) expanded row by row, so every row has literal fixed
//! bits and typed fields only, as [`crate::stage::clauses`] reads them.

use std::collections::HashMap;

use crate::ast::{Clause, Expr, Lit, Pat, Stmt, Typ, TypArg};
use crate::model::Model;
use crate::parse::Parser;

/// One row of a mapping, as written.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Row {
    /// `a <-> b when g`: both directions.
    Both(String, String, Option<String>),
    /// `forwards a => b`: the left-to-right direction only.
    Forwards(String, String),
    /// `backwards b if g => a`: the right-to-left direction only, written
    /// here as (left, right, guard) like [`Row::Both`].
    Backwards(String, String, Option<String>),
}

/// One decode row of a mapping: the bit pattern, the bindings of the
/// mapping's left side from its fields, the guard and the left side.
#[derive(Clone, Debug)]
pub struct DecodeRow {
    /// A concatenation of binary literals and `name : bits(N)` fields.
    pub pat: Pat,
    /// The `let`s that bind the left side's names from the fields.
    pub lets: Vec<Stmt>,
    /// The conjunction of the clause's guard and the nested rows' guards.
    pub guard: Option<Expr>,
    /// The left side: the value the word decodes to.
    pub value: Expr,
    /// The left side's names that a nested row fixes to a literal or an
    /// enum member.
    pub fixed: Vec<(String, Expr)>,
    /// The text of the mapping clause.
    pub raw: String,
}

impl DecodeRow {
    /// The row as a function clause taking the word, whose guard and body
    /// see the bindings, with body `body(value)`.
    #[must_use]
    pub fn clause(&self, body: Expr) -> Clause {
        let scoped = |e: Expr| {
            if self.lets.is_empty() {
                return e;
            }
            let mut ss = self.lets.clone();
            ss.push(Stmt::Expr(e));
            Expr::Block(ss)
        };
        Clause {
            params: self.pat.clone(),
            guard: self.guard.clone().map(scoped),
            body: scoped(body),
        }
    }
}

/// A piece of a bit side, before the widths are settled.
#[derive(Clone, Debug)]
enum Piece {
    Lit(u32, u128),
    Field(String, Option<u32>),
}

/// One alternative of a bit side.
#[derive(Clone, Debug, Default)]
struct Alt {
    pieces: Vec<Piece>,
    lets: Vec<Stmt>,
    guards: Vec<Expr>,
    fixed: Vec<(String, Expr)>,
    parts: Vec<(String, u32, u32, String)>,
}

/// A parsed atom of a bit side.
#[derive(Clone, Debug)]
enum Atom {
    Lit(u32, u128),
    Id(String),
    Typed(String, Typ),
    Slice(String, u32, u32),
    App(String, Vec<Expr>),
}

/// Splits `s` at the top-level occurrences of `sep` (outside brackets and
/// strings), `word` when `sep` must stand alone as a word.
fn split_top(s: &str, sep: &str, word: bool) -> Vec<String> {
    let b = s.as_bytes();
    let mut out = Vec::new();
    let (mut depth, mut in_str, mut start, mut i) = (0i32, false, 0usize, 0usize);
    while i < b.len() {
        let c = b[i];
        if c == b'"' && (i == 0 || b[i - 1] != b'\\') {
            in_str = !in_str;
        }
        if !in_str {
            match c {
                b'(' | b'[' | b'{' => depth += 1,
                b')' | b']' | b'}' => depth -= 1,
                _ => {}
            }
            if depth == 0 && s[i..].starts_with(sep) {
                let edge =
                    |k: Option<&u8>| k.is_none_or(|c| !(c.is_ascii_alphanumeric() || *c == b'_'));
                let ok = !word
                    || (edge(i.checked_sub(1).and_then(|j| b.get(j)))
                        && edge(b.get(i + sep.len())));
                if ok {
                    out.push(s[start..i].to_string());
                    i += sep.len();
                    start = i;
                    continue;
                }
            }
        }
        i += 1;
    }
    out.push(s[start..].to_string());
    out
}

/// Parses one row text of a mapping.
pub(crate) fn parse_row(text: &str) -> Option<Row> {
    let t = text.trim();
    let dir = |kw: &str| {
        t.strip_prefix(kw)
            .filter(|r| r.starts_with(char::is_whitespace))
            .map(str::trim)
    };
    if let Some(r) = dir("forwards") {
        let [a, b] = split_top(r, "=>", false).try_into().ok()?;
        return Some(Row::Forwards(a.trim().into(), b.trim().into()));
    }
    if let Some(r) = dir("backwards") {
        let [b, a] = split_top(r, "=>", false).try_into().ok()?;
        let mut bg = split_top(&b, "if", true);
        let g = (bg.len() > 1).then(|| bg.split_off(1).join("if").trim().to_string());
        return Some(Row::Backwards(a.trim().into(), bg[0].trim().into(), g));
    }
    let [a, b] = split_top(t, "<->", false).try_into().ok()?;
    let mut bw = split_top(&b, "when", true);
    let g = (bw.len() > 1).then(|| bw.split_off(1).join("when").trim().to_string());
    Some(Row::Both(a.trim().into(), bw[0].trim().into(), g))
}

/// The rows of a braced mapping body.
pub(crate) fn body_rows(body: &str) -> Vec<String> {
    split_top(body, ",", false)
        .into_iter()
        .map(|r| r.trim().to_string())
        .filter(|r| !r.is_empty())
        .collect()
}

/// The two sides of a mapping type `A <-> B`.
pub(crate) fn type_sides(t: &str) -> Option<(String, String)> {
    let [a, b] = split_top(t, "<->", false).try_into().ok()?;
    Some((a.trim().to_string(), b.trim().to_string()))
}

fn lit_int(e: &Expr) -> Option<u32> {
    match e {
        Expr::Lit(Lit::Int(n)) => u32::try_from(*n).ok(),
        _ => None,
    }
}

impl Model {
    /// The type of mapping `name`: (left, right), from its own header or
    /// from its `val` declaration.
    #[must_use]
    pub fn mapping_type(&self, name: &str) -> Option<(String, String)> {
        if let Some(t) = self.mapping_types.get(name) {
            return Some(t.clone());
        }
        let raw = self.vals.get(name)?;
        let (_, rest) = raw.split_once(':')?;
        type_sides(rest)
    }

    /// The parsed rows of mapping `name`, in order.
    #[must_use]
    pub fn mapping_rows(&self, name: &str) -> Vec<Row> {
        self.mappings
            .get(name)
            .into_iter()
            .flatten()
            .filter_map(|r| parse_row(r))
            .collect()
    }

    /// The width of a type written `bits(N)` (or a synonym of one) with a
    /// literal `N`.
    fn bits_width(&self, t: &str) -> Option<u32> {
        let t = t.trim();
        let t = self.types.get(t).map_or(t, |s| s.trim());
        let n = t.strip_prefix("bits(")?.strip_suffix(')')?;
        n.trim().parse().ok()
    }

    /// The width of field `name` of the left side `value`, a constructor
    /// call whose argument `name` has a `bits(N)` type in its union clause.
    fn field_width(&self, value: &Expr, name: &str) -> Option<u32> {
        let Expr::Call(c, args) = value else {
            return None;
        };
        let i = args.iter().position(|a| *a == Expr::Id(name.into()))?;
        let ty = self.ctor_types.get(c)?;
        let ty = ty.trim();
        let parts = match ty.strip_prefix('(').and_then(|t| t.strip_suffix(')')) {
            Some(inner) if args.len() > 1 => split_top(inner, ",", false),
            _ => vec![ty.to_string()],
        };
        self.bits_width(parts.get(i)?)
    }

    /// Whether `e` is a value with no names in it: a literal, an enum
    /// member, or a struct of such values.
    fn closed(&self, e: &Expr) -> bool {
        match e {
            Expr::Lit(_) => true,
            Expr::Id(n) => self.enum_of.contains_key(n),
            Expr::Struct(fs) => fs.iter().all(|(_, v)| self.closed(v)),
            _ => false,
        }
    }

    fn atom(&self, p: &mut Parser<'_>) -> Result<Atom, String> {
        let t = p.peek_text().to_string();
        if t.starts_with("0b") || t.starts_with("0x") {
            return match p.lit()? {
                Lit::Bits { width, value } => Ok(Atom::Lit(width, value)),
                l => Err(format!("bit side literal {l:?}")),
            };
        }
        let name = p.ident()?;
        if p.at("[") {
            p.skip()?;
            let hi = p.expr(0)?;
            let lo = if p.at("..") {
                p.skip()?;
                p.expr(0)?
            } else {
                hi.clone()
            };
            p.expect("]")?;
            let (Some(h), Some(l)) = (lit_int(&hi), lit_int(&lo)) else {
                return Err(format!("{name}[..] with a bound that is no number"));
            };
            return Ok(Atom::Slice(name, h, l));
        }
        if p.at("(") {
            p.skip()?;
            let mut args = Vec::new();
            while !p.at(")") {
                args.push(p.expr(0)?);
                if p.at(",") {
                    p.skip()?;
                }
            }
            p.expect(")")?;
            return Ok(Atom::App(name, args));
        }
        if p.at(":") {
            p.skip()?;
            return Ok(Atom::Typed(name, p.typ()?));
        }
        Ok(Atom::Id(name))
    }

    fn atoms(&self, text: &str) -> Result<Vec<Atom>, String> {
        let mut p = Parser::new(text, None)?;
        let mut out = vec![self.atom(&mut p)?];
        while p.at("@") {
            p.skip()?;
            out.push(self.atom(&mut p)?);
        }
        if !p.peek_text().is_empty() {
            return Err(format!("bit side {text:?}: trailing {:?}", p.peek_text()));
        }
        Ok(out)
    }

    /// The alternatives of the bit side `text` whose left side is `value`;
    /// `fresh` numbers the field names the expansion makes up.
    fn expand(&self, text: &str, value: &Expr, fresh: &mut usize) -> Result<Vec<Alt>, String> {
        let mut alts = vec![Alt::default()];
        for a in self.atoms(text)? {
            let opts: Vec<Alt> = match a {
                Atom::Lit(w, v) => vec![Alt {
                    pieces: vec![Piece::Lit(w, v)],
                    ..Alt::default()
                }],
                Atom::Id(n) => vec![Alt {
                    pieces: vec![Piece::Field(n.clone(), self.field_width(value, &n))],
                    ..Alt::default()
                }],
                Atom::Typed(n, t) => {
                    let w = match &t {
                        Typ::App(b, args) if b == "bits" => match args.first() {
                            Some(TypArg::Expr(e)) => lit_int(e),
                            _ => None,
                        },
                        Typ::Id(s) => self.bits_width(s),
                        _ => None,
                    };
                    vec![Alt {
                        pieces: vec![Piece::Field(n, w)],
                        ..Alt::default()
                    }]
                }
                Atom::Slice(n, h, l) => {
                    if h < l {
                        return Err(format!("{n}[{h}..{l}]"));
                    }
                    *fresh += 1;
                    let f = format!("__m{fresh}");
                    vec![Alt {
                        pieces: vec![Piece::Field(f.clone(), Some(h - l + 1))],
                        parts: vec![(n, h, l, f)],
                        ..Alt::default()
                    }]
                }
                Atom::App(m, args) => self.expand_app(&m, &args, fresh)?,
            };
            let mut next = Vec::new();
            for base in &alts {
                for o in &opts {
                    let mut x = base.clone();
                    x.pieces.extend(o.pieces.iter().cloned());
                    x.lets.extend(o.lets.iter().cloned());
                    x.guards.extend(o.guards.iter().cloned());
                    x.fixed.extend(o.fixed.iter().cloned());
                    x.parts.extend(o.parts.iter().cloned());
                    next.push(x);
                }
            }
            alts = next;
        }
        Ok(alts)
    }

    /// The alternatives of a nested mapping `m(arg)` on a bit side: one per
    /// row of `m` that decodes.
    fn expand_app(&self, m: &str, args: &[Expr], fresh: &mut usize) -> Result<Vec<Alt>, String> {
        let [arg] = args else {
            return Err(format!("{m} with {} arguments on a bit side", args.len()));
        };
        let (a, b) = self
            .mapping_type(m)
            .ok_or_else(|| format!("{m} on a bit side is no mapping"))?;
        let bits_right = self.bits_width(&b).is_some();
        if !bits_right && self.bits_width(&a).is_none() {
            return Err(format!("mapping {m} has no bit side"));
        }
        let width = self.bits_width(if bits_right { &b } else { &a });
        let mut out = Vec::new();
        for row in self.mapping_rows(m) {
            let (l, r, g) = match row {
                Row::Both(l, r, g) if bits_right => (l, r, g),
                Row::Both(r, l, g) => (l, r, g),
                Row::Backwards(l, r, g) if bits_right => (l, r, g),
                Row::Forwards(r, l) if !bits_right => (l, r, None),
                _ => continue,
            };
            let lv = Parser::new(&l, None)?.expr(0)?;
            let mut inner = self.expand(&r, &lv, fresh)?;
            for alt in &mut inner {
                if let [Piece::Field(_, w @ None)] = alt.pieces.as_mut_slice() {
                    *w = width;
                }
                self.settle(alt, width)?;
                let mut renames = Vec::new();
                for p in &mut alt.pieces {
                    if let Piece::Field(n, _) = p
                        && !n.starts_with("__m")
                    {
                        *fresh += 1;
                        let f = format!("__m{fresh}");
                        renames.push(Stmt::Let(Pat::Id(n.clone()), Expr::Id(f.clone())));
                        *n = f;
                    }
                }
                renames.append(&mut alt.lets);
                alt.lets = renames;
                let scoped = |e: Expr, lets: &[Stmt]| {
                    if lets.is_empty() {
                        return e;
                    }
                    let mut ss = lets.to_vec();
                    ss.push(Stmt::Expr(e));
                    Expr::Block(ss)
                };
                let lets = std::mem::take(&mut alt.lets);
                let mut guards: Vec<Expr> = std::mem::take(&mut alt.guards)
                    .into_iter()
                    .map(|e| scoped(e, &lets))
                    .collect();
                if let Some(g) = &g {
                    guards.push(scoped(Parser::new(g, None)?.expr(0)?, &lets));
                }
                alt.guards = guards;
                alt.fixed.clear();
                match arg {
                    Expr::Id(v) if !self.closed(arg) => {
                        if self.closed(&lv) {
                            alt.fixed.push((v.clone(), lv.clone()));
                        }
                        alt.lets = vec![Stmt::Let(Pat::Id(v.clone()), scoped(lv.clone(), &lets))];
                    }
                    e if self.closed(e) => {
                        if !self.closed(&lv) {
                            return Err(format!("{m}({e:?}) against a row with names"));
                        }
                        if lv != *e {
                            alt.pieces.clear();
                            continue;
                        }
                    }
                    e => return Err(format!("{m}({e:?}) on a bit side")),
                }
            }
            out.extend(inner.into_iter().filter(|a| !a.pieces.is_empty()));
        }
        Ok(out)
    }

    /// Settles the widths of `alt` (at most one field without one takes
    /// what `total` leaves) and binds each name its slices cover.
    fn settle(&self, alt: &mut Alt, total: Option<u32>) -> Result<(), String> {
        let unknown: Vec<usize> = (0..alt.pieces.len())
            .filter(|i| matches!(alt.pieces[*i], Piece::Field(_, None)))
            .collect();
        if unknown.len() > 1 {
            return Err("more than one field of unknown width".into());
        }
        if let Some(&i) = unknown.first() {
            let total = total.ok_or("a field of unknown width in a word of unknown width")?;
            let known: u32 = alt
                .pieces
                .iter()
                .map(|p| match p {
                    Piece::Lit(w, _) | Piece::Field(_, Some(w)) => *w,
                    Piece::Field(_, None) => 0,
                })
                .sum();
            let w = total
                .checked_sub(known)
                .filter(|w| *w > 0)
                .ok_or("the fields are wider than the word")?;
            if let Piece::Field(_, slot) = &mut alt.pieces[i] {
                *slot = Some(w);
            }
        }
        let mut names: Vec<String> = alt.parts.iter().map(|p| p.0.clone()).collect();
        names.sort();
        names.dedup();
        for n in names {
            let mut ps: Vec<&(String, u32, u32, String)> =
                alt.parts.iter().filter(|p| p.0 == n).collect();
            ps.sort_by_key(|p| std::cmp::Reverse(p.1));
            let mut next = ps[0].1 + 1;
            for p in &ps {
                if p.1 + 1 != next {
                    return Err(format!("the slices of {n} leave gaps or overlap"));
                }
                next = p.2;
            }
            if next != 0 {
                return Err(format!("the slices of {n} do not reach bit 0"));
            }
            let mut e = Expr::Id(ps[ps.len() - 1].3.clone());
            for p in ps.iter().rev().skip(1) {
                e = Expr::Binop("@".into(), Box::new(Expr::Id(p.3.clone())), Box::new(e));
            }
            alt.lets.push(Stmt::Let(Pat::Id(n), e));
        }
        alt.parts.clear();
        Ok(())
    }

    /// The decode rows of mapping `name` for words of `bits` bits: every
    /// clause whose right side is the word, each nested mapping of the bit
    /// side expanded row by row (a nested row whose fixed left value is not
    /// the one the clause names is dropped). Rows that take no word (a
    /// `forwards` row) are skipped.
    ///
    /// # Errors
    ///
    /// A clause whose sides do not parse, a nested call that is no mapping,
    /// or fields whose widths cannot be settled.
    pub fn decode_rows(&self, name: &str, bits: u32) -> Result<Vec<DecodeRow>, String> {
        self.decode_rows_where(name, bits, |_| true)
    }

    /// [`Model::decode_rows`] of the clauses whose left side `keep` takes;
    /// the others are not expanded.
    ///
    /// # Errors
    ///
    /// As [`Model::decode_rows`], for the clauses kept.
    pub fn decode_rows_where(
        &self,
        name: &str,
        bits: u32,
        keep: impl Fn(&Expr) -> bool,
    ) -> Result<Vec<DecodeRow>, String> {
        let mut out = Vec::new();
        let mut fresh = 0usize;
        for raw in self.mappings.get(name).into_iter().flatten() {
            let (l, r, g) = match parse_row(raw) {
                Some(Row::Both(l, r, g) | Row::Backwards(l, r, g)) => (l, r, g),
                Some(Row::Forwards(..)) => continue,
                None => return Err(format!("{name}: a clause that does not parse: {raw}")),
            };
            let value = Parser::new(&l, None)
                .and_then(|mut p| p.expr(0))
                .map_err(|e| format!("{name}: {l}: {e}"))?;
            if !keep(&value) {
                continue;
            }
            let alts = self
                .expand(&r, &value, &mut fresh)
                .map_err(|e| format!("{name}: {l}: {e}"))?;
            for mut alt in alts {
                self.settle(&mut alt, Some(bits))
                    .map_err(|e| format!("{name}: {l}: {e}"))?;
                let mut guards = alt.guards;
                if let Some(g) = &g {
                    guards.push(Parser::new(g, None)?.expr(0)?);
                }
                let guard = guards
                    .into_iter()
                    .reduce(|a, b| Expr::Binop("&".into(), Box::new(a), Box::new(b)));
                let pat = Pat::Concat(
                    alt.pieces
                        .into_iter()
                        .map(|p| match p {
                            Piece::Lit(w, v) => Pat::Lit(Lit::Bits { width: w, value: v }),
                            Piece::Field(n, w) => Pat::Typed(
                                Box::new(Pat::Id(n)),
                                Typ::App(
                                    "bits".into(),
                                    vec![TypArg::Expr(Expr::Lit(Lit::Int(i128::from(
                                        w.unwrap_or(0),
                                    ))))],
                                ),
                            ),
                        })
                        .collect(),
                );
                out.push(DecodeRow {
                    pat,
                    lets: alt.lets,
                    guard,
                    value: value.clone(),
                    fixed: alt.fixed,
                    raw: format!("mapping clause {name} = {raw}"),
                });
            }
        }
        Ok(out)
    }

    /// Defines function `name` from clauses built in code, each with the
    /// text [`crate::stage`] shows for it (the clause it came from): a
    /// decode group made from [`Model::decode_rows`]. Replaces any function
    /// of that name.
    pub fn define(&mut self, name: &str, clauses: Vec<(String, Clause)>) {
        let (raws, cls): (Vec<String>, Vec<Clause>) = clauses.into_iter().unzip();
        self.funcs.insert(name.to_string(), raws);
        self.built.insert(name.to_string(), std::rc::Rc::new(cls));
    }
}

/// The right side of each row of mapping `name` without a guard, keyed by
/// its left side as written, for a lookup in the forwards direction.
#[must_use]
pub fn forwards_table(m: &Model, name: &str) -> HashMap<String, String> {
    let mut out = HashMap::new();
    for r in m.mapping_rows(name) {
        if let Row::Both(l, r, None) | Row::Forwards(l, r) = r {
            out.entry(l).or_insert(r);
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn model() -> Model {
        let mut m = Model::default();
        m.load_text(
            "enum uop = {LUI, AUIPC}\n\
             newtype regidx = Regidx : bits(5)\n\
             type csreg = bits(12)\n\
             union clause instruction = UTYPE : (bits(20), regidx, uop)\n\
             union clause instruction = JAL : (bits(21), regidx)\n\
             union clause instruction = CSRI : (csreg, bits(5), regidx)\n\
             val encdec : instruction <-> bits(32)\n\
             mapping encdec_reg : regidx <-> bits(5) = {\n\
             \x20 forwards Regidx(r) => r,\n\
             \x20 backwards r if r[4] == 0b0 => Regidx(r),\n\
             }\n\
             mapping encdec_uop : uop <-> bits(7) = {\n\
             \x20 LUI   <-> 0b0110111,\n\
             \x20 AUIPC <-> 0b0010111\n\
             }\n\
             mapping clause encdec = UTYPE(imm, rd, op)\n\
             \x20 <-> imm @ encdec_reg(rd) @ encdec_uop(op)\n\
             mapping clause encdec = JAL(imm @ 0b0, rd)\n\
             \x20 <-> imm[19] @ imm[9..0] @ imm[10] @ imm[18..11] @ encdec_reg(rd) @ 0b1101111\n\
             mapping clause encdec = CSRI(csr, imm, rd)\n\
             \x20 <-> csr @ imm @ 0b101 @ encdec_reg(rd) @ 0b1110011 when xlen == 64\n",
        );
        m
    }

    fn bits(r: &DecodeRow) -> (u32, u32) {
        let Pat::Concat(ps) = &r.pat else {
            panic!("a concatenation")
        };
        let (mut w, mut mask, mut val) = (0u32, 0u32, 0u32);
        for p in ps {
            let (pw, m, v) = match p {
                Pat::Lit(Lit::Bits { width, value }) => {
                    (*width, (1u32 << width) - 1, *value as u32)
                }
                Pat::Typed(_, Typ::App(_, a)) => match a.as_slice() {
                    [TypArg::Expr(Expr::Lit(Lit::Int(n)))] => (*n as u32, 0, 0),
                    _ => panic!("a width"),
                },
                _ => panic!("a piece"),
            };
            w += pw;
            mask = mask.checked_shl(pw).unwrap_or(0) | m;
            val = val.checked_shl(pw).unwrap_or(0) | v;
        }
        assert_eq!(w, 32);
        (mask, val)
    }

    #[test]
    fn rows_parse_in_every_direction() {
        assert_eq!(
            parse_row("A(x) <-> 0b1 @ x when f(x, y)"),
            Some(Row::Both(
                "A(x)".into(),
                "0b1 @ x".into(),
                Some("f(x, y)".into())
            ))
        );
        assert_eq!(
            parse_row("backwards r if r[4] == 0b0 => R(r)"),
            Some(Row::Backwards(
                "R(r)".into(),
                "r".into(),
                Some("r[4] == 0b0".into())
            ))
        );
        assert_eq!(
            parse_row("forwards R(r) => r"),
            Some(Row::Forwards("R(r)".into(), "r".into()))
        );
    }

    #[test]
    fn nested_mappings_expand_to_one_row_per_alternative() {
        let m = model();
        let rows = m.decode_rows("encdec", 32).expect("rows");
        assert_eq!(rows.len(), 4);
        let jal = m
            .decode_rows_where(
                "encdec",
                32,
                |v| matches!(v, Expr::Call(c, _) if c == "JAL"),
            )
            .expect("rows");
        assert_eq!(jal.len(), 1);
        assert_eq!(bits(&rows[0]), (0x7F, 0x37));
        assert_eq!(bits(&rows[1]), (0x7F, 0x17));
        assert_eq!(
            rows[0].fixed,
            vec![("op".to_string(), Expr::Id("LUI".into()))]
        );
        assert!(rows[0].guard.is_some());
        assert_eq!(bits(&rows[2]), (0x7F, 0x6F));
        assert_eq!(bits(&rows[3]), (0x707F, 0x5073));
        assert!(rows[3].guard.is_some());
        let Pat::Concat(ps) = &rows[3].pat else {
            panic!("a concatenation")
        };
        assert_eq!(
            ps[0],
            Pat::Typed(
                Box::new(Pat::Id("csr".into())),
                Typ::App("bits".into(), vec![TypArg::Expr(Expr::Lit(Lit::Int(12)))])
            )
        );
        let jal_lets = &rows[2].lets;
        assert!(
            jal_lets
                .iter()
                .any(|s| matches!(s, Stmt::Let(Pat::Id(n), Expr::Binop(..)) if n == "imm"))
        );
    }

    #[test]
    fn defined_groups_are_the_functions_the_evaluator_reads() {
        let mut m = model();
        let rows = m.decode_rows("encdec", 32).expect("rows");
        let cls: Vec<(String, Clause)> = rows
            .iter()
            .map(|r| (r.raw.clone(), r.clause(r.value.clone())))
            .collect();
        m.define("__Decode", cls);
        let got = m.func("__Decode").expect("defined").expect("clauses");
        assert_eq!(got.len(), 4);
        let pats = crate::stage::clauses(&m, "__Decode", 32);
        assert_eq!(pats.len(), 4);
        assert_eq!((pats[2].mask, pats[2].value), (0x7F, 0x6F));
    }
}
