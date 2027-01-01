//! The statement IR the staged evaluator writes: one template arm is a
//! list of [`Stmt`]s whose right sides are [`Ex`] trees. Passes after the
//! evaluator (dead definitions, alignment hoisting, flattening, splitting,
//! tables) read and rewrite this form; Rust text is made once, by
//! `Display`, when a file is written.
//!
//! The leaves are atoms: a local (`v3`, `s7`, `w`, `pc`), a literal
//! (`0x1fu128`, `3i128`, `(-3i128)`, `true`) or a path (`BinOp::Add`). A CPU layer
//! that still writes Rust text gives [`Ex::Text`] or [`Stmt::Text`]; the
//! passes read those leaves by their tokens.

use std::fmt;
use std::rc::Rc;

/// An expression.
#[derive(Clone, Debug, PartialEq)]
pub enum Ex {
    /// A local, a literal or a path.
    Atom(Rc<str>),
    /// `f(args)`: a builder call (`b.bin`), a helper (`rt::sext`) or a
    /// constructor (`Width::new`, `Some`).
    Call(Rc<str>, Vec<Ex>),
    /// `recv.f(args)`.
    Method(Box<Ex>, &'static str, Vec<Ex>),
    /// `a op b`, unparenthesized.
    Bin(Box<Ex>, &'static str, Box<Ex>),
    /// `!a`.
    Not(Box<Ex>),
    /// `(a)`.
    Paren(Box<Ex>),
    /// `a as T`.
    Cast(Box<Ex>, &'static str),
    /// `if c { a } else { b }`.
    If(Box<Ex>, Box<Ex>, Box<Ex>),
    /// Rust text a CPU layer wrote.
    Text(Rc<str>),
    /// `a[i]`: a slot of a template's value array (`v[3]`, `s_u128[5]`),
    /// or of a helper's (`v[usize::from(i_v[2]) & m_v]`).
    Index(Rc<str>, Box<Ex>),
    /// Pieces printed one after another: CPU-layer text whose slots are
    /// [`Ex::Index`] nodes between [`Ex::Text`] pieces.
    Seq(Vec<Ex>),
}

/// A statement.
#[derive(Clone, Debug, PartialEq)]
pub enum Stmt {
    /// `let name: ty = rhs;` for a static value (`ty` given) or
    /// `let name = rhs;` for a dynamic one.
    Let {
        /// The local.
        name: Rc<str>,
        /// The Rust type of a static value.
        ty: Option<&'static str>,
        /// Its value.
        rhs: Ex,
    },
    /// `if cond { stmt }`: an effect under a static guard.
    If(Ex, Box<Stmt>),
    /// `return Err(LiftError::kind(ENC));`.
    Throw(&'static str),
    /// A statement a CPU layer wrote as Rust text.
    Text(Rc<str>),
    /// `lhs = rhs;`: a flattened template's write of a slot.
    Set(Ex, Ex),
    /// A CPU layer's statement with its slots structured (see [`Ex::Seq`]).
    Code(Ex),
    /// `e;`: a call made for its effect.
    Expr(Ex),
}

impl From<String> for Ex {
    fn from(s: String) -> Ex {
        Ex::Text(s.into())
    }
}

impl From<&str> for Ex {
    fn from(s: &str) -> Ex {
        Ex::Text(s.into())
    }
}

impl From<&str> for Stmt {
    fn from(s: &str) -> Stmt {
        Stmt::Text(s.into())
    }
}

impl From<String> for Stmt {
    fn from(s: String) -> Stmt {
        Stmt::Text(s.into())
    }
}

/// An atom.
pub fn atom(s: impl Into<Rc<str>>) -> Ex {
    Ex::Atom(s.into())
}

/// `f(args)`.
pub fn call(f: &str, args: Vec<Ex>) -> Ex {
    Ex::Call(f.into(), args)
}

/// `recv.f(args)`.
pub fn method(recv: Ex, f: &'static str, args: Vec<Ex>) -> Ex {
    Ex::Method(Box::new(recv), f, args)
}

/// `a op b`.
pub fn bin(a: Ex, op: &'static str, b: Ex) -> Ex {
    Ex::Bin(Box::new(a), op, Box::new(b))
}

/// `(a)`.
pub fn paren(a: Ex) -> Ex {
    Ex::Paren(Box::new(a))
}

/// `a as t`.
pub fn cast(a: Ex, t: &'static str) -> Ex {
    Ex::Cast(Box::new(a), t)
}

/// `!a`.
pub fn not(a: Ex) -> Ex {
    Ex::Not(Box::new(a))
}

/// `if c { a } else { b }`.
pub fn ite(c: Ex, a: Ex, b: Ex) -> Ex {
    Ex::If(Box::new(c), Box::new(a), Box::new(b))
}

/// The hexadecimal literal of a mask, as `{m:#x}` writes it.
pub fn hex(m: u128) -> Ex {
    atom(format!("{m:#x}"))
}

/// A decimal literal without a suffix.
pub fn num(n: impl fmt::Display) -> Ex {
    atom(n.to_string())
}

/// `b.<f>(args)`, a builder call.
pub fn b(f: &str, args: Vec<Ex>) -> Ex {
    Ex::Call(format!("b.{f}").into(), args)
}

/// `Width::new(w)`.
pub fn width(w: u32) -> Ex {
    call("Width::new", vec![num(w)])
}

/// Slot `n` of array `a`: `a[n]`.
pub fn slot(a: &str, n: u32) -> Ex {
    Ex::Index(a.into(), Box::new(num(n)))
}

/// The array and number of a plain slot `a[n]`.
pub fn plain_slot(e: &Ex) -> Option<(&str, u32)> {
    match e {
        Ex::Index(a, i) => match &**i {
            Ex::Atom(n) => Some((a, n.parse().ok()?)),
            _ => None,
        },
        _ => None,
    }
}

/// `t` as pieces: each identifier token `g` maps becomes its expression,
/// the text between stays text (string literals untouched); `t` itself
/// when `g` maps nothing.
pub fn subst_text(t: &Rc<str>, g: &dyn Fn(&str) -> Option<Ex>) -> Ex {
    let b = t.as_bytes();
    let ident = |x: u8| x.is_ascii_alphanumeric() || x == b'_';
    let mut parts: Vec<Ex> = Vec::new();
    let mut from = 0;
    let mut i = 0;
    let mut in_str = false;
    while i < b.len() {
        let c = b[i];
        if in_str {
            if c == b'\\' {
                i += 2;
                continue;
            }
            in_str = c != b'"';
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
            if let Some(e) = g(&t[i..j]) {
                if from < i {
                    parts.push(Ex::Text(t[from..i].into()));
                }
                parts.push(e);
                from = j;
            }
            i = j;
            continue;
        }
        i += 1;
    }
    if parts.is_empty() {
        return Ex::Text(t.clone());
    }
    if from < t.len() {
        parts.push(Ex::Text(t[from..].into()));
    }
    Ex::Seq(parts)
}

impl Ex {
    /// Calls `f` on every atom and text leaf, in order.
    pub fn leaves<'a>(&'a self, f: &mut dyn FnMut(&'a Ex)) {
        match self {
            Ex::Atom(_) | Ex::Text(_) => f(self),
            Ex::Call(_, args) => args.iter().for_each(|a| a.leaves(f)),
            Ex::Method(r, _, args) => {
                r.leaves(f);
                args.iter().for_each(|a| a.leaves(f));
            }
            Ex::Bin(a, _, b) => {
                a.leaves(f);
                b.leaves(f);
            }
            Ex::Not(a) | Ex::Paren(a) | Ex::Cast(a, _) => a.leaves(f),
            Ex::If(c, a, b) => {
                c.leaves(f);
                a.leaves(f);
                b.leaves(f);
            }
            Ex::Index(_, i) => i.leaves(f),
            Ex::Seq(v) => v.iter().for_each(|a| a.leaves(f)),
        }
    }

    /// The expression with each node `f` gives a replacement for replaced,
    /// visiting nodes top-down in the order they print; `f` is not called
    /// inside a node it replaced.
    pub fn map(&self, f: &mut dyn FnMut(&Ex) -> Option<Ex>) -> Ex {
        if let Some(e) = f(self) {
            return e;
        }
        let ms = |v: &[Ex], f: &mut dyn FnMut(&Ex) -> Option<Ex>| -> Vec<Ex> {
            v.iter().map(|a| a.map(f)).collect()
        };
        match self {
            Ex::Atom(_) | Ex::Text(_) => self.clone(),
            Ex::Call(n, args) => Ex::Call(n.clone(), ms(args, f)),
            Ex::Method(x, m, args) => {
                let x = x.map(f);
                Ex::Method(Box::new(x), m, ms(args, f))
            }
            Ex::Bin(a, o, b) => {
                let a = a.map(f);
                Ex::Bin(Box::new(a), o, Box::new(b.map(f)))
            }
            Ex::Not(a) => not(a.map(f)),
            Ex::Paren(a) => paren(a.map(f)),
            Ex::Cast(a, t) => cast(a.map(f), t),
            Ex::If(c, a, b) => {
                let c = c.map(f);
                let a = a.map(f);
                ite(c, a, b.map(f))
            }
            Ex::Index(n, i) => Ex::Index(n.clone(), Box::new(i.map(f))),
            Ex::Seq(v) => Ex::Seq(ms(v, f)),
        }
    }

    /// The expression with each atom, and each identifier token of a text
    /// leaf, that `g` maps replaced by its expression.
    pub fn subst(&self, g: &dyn Fn(&str) -> Option<Ex>) -> Ex {
        self.map(&mut |e| match e {
            Ex::Atom(a) => Some(g(a).unwrap_or_else(|| e.clone())),
            Ex::Text(t) => Some(subst_text(t, g)),
            _ => None,
        })
    }

    /// Calls `f` on every identifier the expression reads, in order: the
    /// atoms that are names, and the identifier tokens of text leaves.
    pub fn idents<'a>(&'a self, f: &mut dyn FnMut(&'a str)) {
        self.leaves(&mut |l| match l {
            Ex::Atom(a) if is_ident(a) => f(a),
            Ex::Text(t) => idents(t).for_each(&mut *f),
            _ => {}
        });
    }

    /// Whether a call this expression makes (with its opening parenthesis),
    /// or a text leaf, names `name` (a builder call `b.load`, a helper path
    /// `align::`).
    pub fn mentions(&self, name: &str) -> bool {
        match self {
            Ex::Atom(_) => false,
            Ex::Text(t) => t.contains(name),
            Ex::Call(f, args) => {
                format!("{f}(").contains(name) || args.iter().any(|a| a.mentions(name))
            }
            Ex::Method(r, m, args) => {
                r.mentions(name)
                    || format!(".{m}(").contains(name)
                    || args.iter().any(|a| a.mentions(name))
            }
            Ex::Bin(a, _, b) => a.mentions(name) || b.mentions(name),
            Ex::Not(a) | Ex::Paren(a) | Ex::Cast(a, _) => a.mentions(name),
            Ex::If(c, a, b) => c.mentions(name) || a.mentions(name) || b.mentions(name),
            Ex::Index(_, i) => i.mentions(name),
            Ex::Seq(v) => v.iter().any(|a| a.mentions(name)),
        }
    }

    /// The expression with every atom `f` maps replaced; text leaves have
    /// their identifier tokens mapped.
    pub fn rename(&self, f: &dyn Fn(&str) -> Option<String>) -> Ex {
        let r = |e: &Ex| e.rename(f);
        let rs = |v: &[Ex]| v.iter().map(r).collect();
        match self {
            Ex::Atom(a) => match f(a) {
                Some(n) => atom(n),
                None => self.clone(),
            },
            Ex::Text(t) => Ex::Text(rename_text(t, f).into()),
            Ex::Call(n, args) => Ex::Call(n.clone(), rs(args)),
            Ex::Method(x, m, args) => Ex::Method(Box::new(r(x)), m, rs(args)),
            Ex::Bin(a, o, b) => Ex::Bin(Box::new(r(a)), o, Box::new(r(b))),
            Ex::Not(a) => not(r(a)),
            Ex::Paren(a) => paren(r(a)),
            Ex::Cast(a, t) => cast(r(a), t),
            Ex::If(c, a, b) => ite(r(c), r(a), r(b)),
            Ex::Index(n, i) => Ex::Index(n.clone(), Box::new(r(i))),
            Ex::Seq(v) => Ex::Seq(rs(v)),
        }
    }
}

impl Ex {
    /// Calls `f` on every piece of text the expression prints apart from
    /// its punctuation: atoms, text, call paths, method names, array
    /// names, cast types and operators.
    pub fn pieces<'a>(&'a self, f: &mut dyn FnMut(&'a str)) {
        match self {
            Ex::Atom(a) | Ex::Text(a) => f(a),
            Ex::Call(n, args) => {
                f(n);
                args.iter().for_each(|a| a.pieces(f));
            }
            Ex::Method(r, m, args) => {
                r.pieces(f);
                f(m);
                args.iter().for_each(|a| a.pieces(f));
            }
            Ex::Bin(a, o, b) => {
                a.pieces(f);
                f(o);
                b.pieces(f);
            }
            Ex::Not(a) | Ex::Paren(a) => a.pieces(f),
            Ex::Cast(a, t) => {
                a.pieces(f);
                f(t);
            }
            Ex::If(c, a, b) => {
                c.pieces(f);
                a.pieces(f);
                b.pieces(f);
            }
            Ex::Index(n, i) => {
                f(n);
                i.pieces(f);
            }
            Ex::Seq(v) => v.iter().for_each(|a| a.pieces(f)),
        }
    }
}

impl Stmt {
    /// Calls `f` on every piece of text the statement prints apart from
    /// the punctuation its own form adds (see [`Ex::pieces`]); a throw
    /// gives its whole text.
    pub fn pieces<'a>(&'a self, f: &mut dyn FnMut(&'a str)) {
        match self {
            Stmt::Let { name, ty, rhs } => {
                f("let");
                f(name);
                if let Some(t) = ty {
                    f(t);
                }
                rhs.pieces(f);
            }
            Stmt::If(c, s) => {
                f("if");
                c.pieces(f);
                s.pieces(f);
            }
            Stmt::Throw(_) => f("return Err(LiftError(ENC))"),
            Stmt::Text(t) => f(t),
            Stmt::Set(l, r) => {
                l.pieces(f);
                r.pieces(f);
            }
            Stmt::Code(e) | Stmt::Expr(e) => e.pieces(f),
        }
    }

    /// The local a `let` defines.
    pub fn def(&self) -> Option<&str> {
        match self {
            Stmt::Let { name, .. } => Some(name),
            _ => None,
        }
    }

    /// Calls `f` on every identifier the statement reads.
    pub fn uses<'a>(&'a self, f: &mut dyn FnMut(&'a str)) {
        match self {
            Stmt::Let { rhs, .. } => rhs.idents(f),
            Stmt::If(c, s) => {
                c.idents(f);
                s.uses(f);
            }
            Stmt::Throw(_) => {}
            Stmt::Text(t) => idents(t).for_each(f),
            Stmt::Set(l, r) => {
                l.idents(f);
                r.idents(f);
            }
            Stmt::Code(e) | Stmt::Expr(e) => e.idents(f),
        }
    }

    /// The statement with its expressions mapped by `f` (see [`Ex::map`]),
    /// in print order; a text statement is given to `f` as an [`Ex::Text`]
    /// and becomes [`Stmt::Code`] when `f` replaces it.
    pub fn map(&self, f: &mut dyn FnMut(&Ex) -> Option<Ex>) -> Stmt {
        match self {
            Stmt::Let { name, ty, rhs } => Stmt::Let {
                name: name.clone(),
                ty: *ty,
                rhs: rhs.map(f),
            },
            Stmt::If(c, s) => {
                let c = c.map(f);
                Stmt::If(c, Box::new(s.map(f)))
            }
            Stmt::Throw(k) => Stmt::Throw(k),
            Stmt::Text(t) => match Ex::Text(t.clone()).map(f) {
                Ex::Text(u) => Stmt::Text(u),
                e => Stmt::Code(e),
            },
            Stmt::Set(l, r) => {
                let l = l.map(f);
                Stmt::Set(l, r.map(f))
            }
            Stmt::Code(e) => Stmt::Code(e.map(f)),
            Stmt::Expr(e) => Stmt::Expr(e.map(f)),
        }
    }

    /// The statement with atoms and text tokens `g` maps replaced (see
    /// [`Ex::subst`]); a `let`'s own name is not.
    pub fn subst(&self, g: &dyn Fn(&str) -> Option<Ex>) -> Stmt {
        self.map(&mut |e| match e {
            Ex::Atom(a) => Some(g(a).unwrap_or_else(|| e.clone())),
            Ex::Text(t) => Some(subst_text(t, g)),
            _ => None,
        })
    }

    /// Whether the statement names `name` in a call or text.
    pub fn mentions(&self, name: &str) -> bool {
        match self {
            Stmt::Let { rhs, .. } => rhs.mentions(name),
            Stmt::If(c, s) => c.mentions(name) || s.mentions(name),
            Stmt::Throw(_) => false,
            Stmt::Text(t) => t.contains(name),
            Stmt::Set(l, r) => l.mentions(name) || r.mentions(name),
            Stmt::Code(e) | Stmt::Expr(e) => e.mentions(name),
        }
    }

    /// The statement with its atoms renamed by `f` (see [`Ex::rename`]);
    /// a `let`'s own name is renamed too.
    pub fn rename(&self, f: &dyn Fn(&str) -> Option<String>) -> Stmt {
        match self {
            Stmt::Let { name, ty, rhs } => Stmt::Let {
                name: f(name).map_or_else(|| name.clone(), Into::into),
                ty: *ty,
                rhs: rhs.rename(f),
            },
            Stmt::If(c, s) => Stmt::If(c.rename(f), Box::new(s.rename(f))),
            Stmt::Throw(k) => Stmt::Throw(k),
            Stmt::Text(t) => Stmt::Text(rename_text(t, f).into()),
            Stmt::Set(l, r) => Stmt::Set(l.rename(f), r.rename(f)),
            Stmt::Code(e) => Stmt::Code(e.rename(f)),
            Stmt::Expr(e) => Stmt::Expr(e.rename(f)),
        }
    }
}

/// Whether `s` is an identifier (a local's name).
pub fn is_ident(s: &str) -> bool {
    s.chars()
        .next()
        .is_some_and(|c| c.is_ascii_alphabetic() || c == '_')
        && s.chars().all(|c| c.is_ascii_alphanumeric() || c == '_')
}

/// The identifier-like tokens of Rust text.
pub fn idents(t: &str) -> impl Iterator<Item = &str> {
    t.split(|c: char| !(c.is_ascii_alphanumeric() || c == '_'))
        .filter(|t| !t.is_empty())
}

/// `t` with each identifier token `f` maps replaced; string literals are
/// left alone.
pub fn rename_text(t: &str, f: &dyn Fn(&str) -> Option<String>) -> String {
    let b = t.as_bytes();
    let mut out = String::with_capacity(t.len() + 8);
    let mut i = 0;
    let mut in_str = false;
    let ident = |x: u8| x.is_ascii_alphanumeric() || x == b'_';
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
            let w = &t[i..j];
            match f(w) {
                Some(n) => out.push_str(&n),
                None => out.push_str(w),
            }
            i = j;
            continue;
        }
        out.push(c as char);
        i += 1;
    }
    out
}

fn list(f: &mut fmt::Formatter<'_>, args: &[Ex]) -> fmt::Result {
    for (i, a) in args.iter().enumerate() {
        if i > 0 {
            f.write_str(", ")?;
        }
        write!(f, "{a}")?;
    }
    Ok(())
}

impl fmt::Display for Ex {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Ex::Atom(a) | Ex::Text(a) => f.write_str(a),
            Ex::Call(n, args) => {
                write!(f, "{n}(")?;
                list(f, args)?;
                f.write_str(")")
            }
            Ex::Method(r, m, args) => {
                write!(f, "{r}.{m}(")?;
                list(f, args)?;
                f.write_str(")")
            }
            Ex::Bin(a, o, b) => write!(f, "{a} {o} {b}"),
            Ex::Not(a) => write!(f, "!{a}"),
            Ex::Paren(a) => write!(f, "({a})"),
            Ex::Cast(a, t) => write!(f, "{a} as {t}"),
            Ex::If(c, a, b) => write!(f, "if {c} {{ {a} }} else {{ {b} }}"),
            Ex::Index(a, i) => write!(f, "{a}[{i}]"),
            Ex::Seq(v) => v.iter().try_for_each(|e| write!(f, "{e}")),
        }
    }
}

impl fmt::Display for Stmt {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Stmt::Let {
                name,
                ty: Some(t),
                rhs,
            } => write!(f, "let {name}: {t} = {rhs};"),
            Stmt::Let {
                name,
                ty: None,
                rhs,
            } => write!(f, "let {name} = {rhs};"),
            Stmt::If(c, s) => write!(f, "if {c} {{ {s} }}"),
            Stmt::Throw(k) => write!(f, "return Err(LiftError::{k}(ENC));"),
            Stmt::Text(t) => f.write_str(t),
            Stmt::Set(l, r) => write!(f, "{l} = {r};"),
            Stmt::Code(e) => write!(f, "{e}"),
            Stmt::Expr(e) => write!(f, "{e};"),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn statements_print_as_the_evaluator_wrote_them() {
        let s = Stmt::Let {
            name: "s3".into(),
            ty: Some("u128"),
            rhs: bin(
                method(atom("s1"), "wrapping_add", vec![atom("s2")]),
                "&",
                hex(0xff),
            ),
        };
        assert_eq!(s.to_string(), "let s3: u128 = s1.wrapping_add(s2) & 0xff;");
        let d = Stmt::Let {
            name: "v4".into(),
            ty: None,
            rhs: b("bin", vec![atom("BinOp::Add"), atom("v1"), atom("v2")]),
        };
        assert_eq!(d.to_string(), "let v4 = b.bin(BinOp::Add, v1, v2);");
        let g = Stmt::If(atom("s3"), Box::new(Stmt::Throw("Undefined")));
        assert_eq!(
            g.to_string(),
            "if s3 { return Err(LiftError::Undefined(ENC)); }"
        );
    }

    #[test]
    fn uses_and_rename_read_atoms_and_text_tokens() {
        let s = Stmt::If(
            atom("s3"),
            Box::new(Stmt::Text("st.set(b, regs::A, v4, \"v9\");".into())),
        );
        let mut u = Vec::new();
        s.uses(&mut |n| u.push(n));
        assert_eq!(u, ["s3", "st", "set", "b", "regs", "A", "v4", "v9"]);
        let r = s.rename(&|n| (n == "v4" || n == "v9").then(|| format!("v[{}]", &n[1..])));
        assert_eq!(r.to_string(), "if s3 { st.set(b, regs::A, v[4], \"v9\"); }");
        let q =
            s.subst(&|n| (n == "v4" || n == "v9").then(|| slot("v", n[1..].parse().unwrap_or(0))));
        assert_eq!(q.to_string(), r.to_string());
        let mut found = Vec::new();
        q.map(&mut |e| {
            found.extend(plain_slot(e).map(|(a, n)| format!("{a}{n}")));
            None
        });
        assert_eq!(found, ["v4"]);
    }
}
