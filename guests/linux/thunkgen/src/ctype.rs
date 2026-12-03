//! Parses the type spellings clang prints (`qualType`) for members and
//! parameters: declaration specifiers followed by an abstract declarator,
//! such as `const char *`, `unsigned char[16]` or `void (*)(void *, int)`.
//! An anonymous record (`struct (unnamed at f.h:3:5)`) is given by the
//! caller, since its spelling names no tag.

use crate::Error;
use crate::model::{FnTy, Prim, Ty};

#[derive(Clone, Debug, PartialEq, Eq)]
enum Tok {
    Word(String),
    Num(u64),
    Star,
    LParen,
    RParen,
    LBrack,
    RBrack,
    Comma,
    Ellipsis,
    Anon,
}

/// Resolves the names in a spelling.
pub trait Names {
    /// The type of `struct tag` (`union` true for `union tag`).
    fn tag(&self, union: bool, tag: &str) -> Ty;
    /// The type of `enum tag`.
    fn enum_tag(&self, tag: &str) -> Ty;
    /// The anonymous record or enum the spelling refers to.
    fn anon(&self) -> Option<Ty>;
}

/// Replaces `struct x::(unnamed at ...)` and `(anonymous ...)` with a marker.
fn mark_anon(s: &str) -> String {
    let mut out = s.to_string();
    for key in ["(unnamed", "(anonymous"] {
        while let Some(p) = out.find(key) {
            let mut depth = 0;
            let mut end = out.len();
            for (i, c) in out[p..].char_indices() {
                match c {
                    '(' => depth += 1,
                    ')' => {
                        depth -= 1;
                        if depth == 0 {
                            end = p + i + 1;
                            break;
                        }
                    }
                    _ => {}
                }
            }
            let head = &out[..p];
            let start = ["struct ", "union ", "enum "]
                .iter()
                .filter_map(|k| head.rfind(k))
                .max()
                .unwrap_or(p);
            out = format!("{} @anon {}", &out[..start], &out[end..]);
        }
    }
    out
}

fn lex(s: &str) -> Result<Vec<Tok>, Error> {
    let s = mark_anon(s);
    let b = s.as_bytes();
    let mut i = 0;
    let mut out = Vec::new();
    while i < b.len() {
        let c = b[i];
        match c {
            b' ' | b'\t' => i += 1,
            b'*' => {
                out.push(Tok::Star);
                i += 1;
            }
            b'(' => {
                out.push(Tok::LParen);
                i += 1;
            }
            b')' => {
                out.push(Tok::RParen);
                i += 1;
            }
            b'[' => {
                out.push(Tok::LBrack);
                i += 1;
            }
            b']' => {
                out.push(Tok::RBrack);
                i += 1;
            }
            b',' => {
                out.push(Tok::Comma);
                i += 1;
            }
            b'.' if s[i..].starts_with("...") => {
                out.push(Tok::Ellipsis);
                i += 3;
            }
            b'@' if s[i..].starts_with("@anon") => {
                out.push(Tok::Anon);
                i += 5;
            }
            b'0'..=b'9' => {
                let st = i;
                while i < b.len() && b[i].is_ascii_alphanumeric() {
                    i += 1;
                }
                let t = s[st..i].trim_end_matches(['u', 'U', 'l', 'L']);
                let n = if let Some(h) = t.strip_prefix("0x") {
                    u64::from_str_radix(h, 16)
                } else {
                    t.parse()
                }
                .map_err(|_| Error(format!("bad number in type `{s}`")))?;
                out.push(Tok::Num(n));
            }
            c if c.is_ascii_alphabetic() || c == b'_' => {
                let st = i;
                while i < b.len() && (b[i].is_ascii_alphanumeric() || b[i] == b'_' || b[i] == b':')
                {
                    i += 1;
                }
                out.push(Tok::Word(s[st..i].to_string()));
            }
            _ => return Err(Error(format!("unexpected `{}` in type `{s}`", c as char))),
        }
    }
    Ok(out)
}

struct P<'a> {
    t: Vec<Tok>,
    i: usize,
    names: &'a dyn Names,
    src: &'a str,
}

const QUALS: [&str; 6] = [
    "const",
    "volatile",
    "restrict",
    "__restrict",
    "_Atomic",
    "__unaligned",
];

impl P<'_> {
    fn err(&self, what: &str) -> Error {
        Error(format!("{what} in type `{}`", self.src))
    }

    fn peek(&self) -> Option<&Tok> {
        self.t.get(self.i)
    }

    /// Declaration specifiers: qualifiers, a builtin, a tag or a typedef name.
    fn specs(&mut self) -> Result<Ty, Error> {
        let (mut konst, mut unsigned, mut signed) = (false, false, false);
        let (mut longs, mut short) = (0, false);
        let mut base: Option<Ty> = None;
        let mut kw: Option<&'static str> = None;
        while let Some(Tok::Word(w)) = self.peek().cloned() {
            let w = w.as_str();
            if QUALS.contains(&w) {
                konst |= w == "const";
                self.i += 1;
                continue;
            }
            match w {
                "unsigned" => unsigned = true,
                "signed" => signed = true,
                "long" => longs += 1,
                "short" => short = true,
                "int" => kw = kw.or(Some("int")),
                "char" => kw = Some("char"),
                "_Bool" | "bool" => kw = Some("bool"),
                "float" => kw = Some("float"),
                "double" => kw = Some("double"),
                "void" => kw = Some("void"),
                "__int128" => kw = Some("int128"),
                "struct" | "union" | "enum" => {
                    self.i += 1;
                    let t = match self.peek().cloned() {
                        Some(Tok::Anon) => self
                            .names
                            .anon()
                            .ok_or_else(|| self.err("unknown anonymous record"))?,
                        Some(Tok::Word(tag)) => {
                            if w == "enum" {
                                self.names.enum_tag(&tag)
                            } else {
                                self.names.tag(w == "union", &tag)
                            }
                        }
                        _ => return Err(self.err("tag without a name")),
                    };
                    base = Some(t);
                }
                "__builtin_va_list" | "__va_list_tag" => base = Some(Ty::VaList),
                _ => {
                    if base.is_some() || kw.is_some() || unsigned || signed || longs > 0 || short {
                        break;
                    }
                    base = Some(Ty::Named(w.to_string()));
                }
            }
            self.i += 1;
        }
        if let Some(Tok::Anon) = self.peek() {
            self.i += 1;
            base = Some(
                self.names
                    .anon()
                    .ok_or_else(|| self.err("unknown anonymous record"))?,
            );
        }
        let ty = match base {
            Some(t) => t,
            None => {
                let p = match (kw, unsigned, longs, short) {
                    (Some("void"), ..) => Prim::Void,
                    (Some("bool"), ..) => Prim::Bool,
                    (Some("float"), ..) => Prim::Float,
                    (Some("double"), _, 0, _) => Prim::Double,
                    (Some("double"), ..) => Prim::LongDouble,
                    (Some("char"), true, ..) => Prim::UChar,
                    (Some("char"), false, ..) if signed => Prim::SChar,
                    (Some("char"), ..) => Prim::Char,
                    (Some("int128"), true, ..) => Prim::UInt128,
                    (Some("int128"), ..) => Prim::Int128,
                    (_, u, _, true) => {
                        if u {
                            Prim::UShort
                        } else {
                            Prim::Short
                        }
                    }
                    (_, u, 0, _) if kw.is_some() || unsigned || signed => {
                        if u {
                            Prim::UInt
                        } else {
                            Prim::Int
                        }
                    }
                    (_, u, 1, _) => {
                        if u {
                            Prim::ULong
                        } else {
                            Prim::Long
                        }
                    }
                    (_, u, 2, _) => {
                        if u {
                            Prim::ULongLong
                        } else {
                            Prim::LongLong
                        }
                    }
                    _ => return Err(self.err("no type specifier")),
                };
                Ty::Prim(p)
            }
        };
        while let Some(Tok::Word(w)) = self.peek() {
            if QUALS.contains(&w.as_str()) {
                konst |= w == "const";
                self.i += 1;
            } else {
                break;
            }
        }
        Ok(if konst { Ty::Const(Box::new(ty)) } else { ty })
    }

    /// Index of the token after the parenthesis that closes the one at `i`.
    fn close(&self, i: usize) -> Result<usize, Error> {
        let mut depth = 0;
        for (j, tok) in self.t.iter().enumerate().skip(i) {
            match tok {
                Tok::LParen => depth += 1,
                Tok::RParen => {
                    depth -= 1;
                    if depth == 0 {
                        return Ok(j + 1);
                    }
                }
                _ => {}
            }
        }
        Err(self.err("unbalanced parentheses"))
    }

    /// Array and function suffixes, applied right to left on `base`.
    fn suffixes(&mut self, base: Ty) -> Result<Ty, Error> {
        match self.peek() {
            Some(Tok::LBrack) => {
                self.i += 1;
                let n = match self.peek() {
                    Some(Tok::Num(n)) => {
                        let n = *n;
                        self.i += 1;
                        Some(n)
                    }
                    _ => None,
                };
                if self.peek() != Some(&Tok::RBrack) {
                    return Err(self.err("array size is not a number"));
                }
                self.i += 1;
                let inner = self.suffixes(base)?;
                Ok(Ty::Array(Box::new(inner), n))
            }
            Some(Tok::LParen) => {
                self.i += 1;
                let mut params = Vec::new();
                let mut variadic = false;
                loop {
                    match self.peek() {
                        Some(Tok::RParen) => {
                            self.i += 1;
                            break;
                        }
                        Some(Tok::Ellipsis) => {
                            variadic = true;
                            self.i += 1;
                        }
                        Some(Tok::Comma) => self.i += 1,
                        _ => params.push(self.type_name()?),
                    }
                }
                if params.len() == 1 && params[0] == Ty::Prim(Prim::Void) {
                    params.clear();
                }
                let ret = self.suffixes(base)?;
                Ok(Ty::Func(Box::new(FnTy {
                    ret,
                    params,
                    variadic,
                })))
            }
            _ => Ok(base),
        }
    }

    /// An abstract declarator over `base`.
    fn declarator(&mut self, mut base: Ty) -> Result<Ty, Error> {
        while let Some(Tok::Star) = self.peek() {
            self.i += 1;
            base = Ty::Ptr(Box::new(base));
            while let Some(Tok::Word(w)) = self.peek() {
                if !QUALS.contains(&w.as_str()) {
                    break;
                }
                if w == "const" {
                    base = Ty::Const(Box::new(base));
                }
                self.i += 1;
            }
        }
        let nested = self.peek() == Some(&Tok::LParen)
            && matches!(
                self.t.get(self.i + 1),
                Some(Tok::Star | Tok::LParen | Tok::LBrack)
            );
        if nested {
            let open = self.i;
            let after = self.close(open)?;
            self.i = after;
            let outer = self.suffixes(base)?;
            let end = self.i;
            self.i = open + 1;
            let t = self.declarator(outer)?;
            if self.peek() != Some(&Tok::RParen) {
                return Err(self.err("bad nested declarator"));
            }
            self.i = end;
            return Ok(t);
        }
        self.suffixes(base)
    }

    fn type_name(&mut self) -> Result<Ty, Error> {
        let base = self.specs()?;
        self.declarator(base)
    }
}

/// Parses one type spelling.
pub fn parse(s: &str, names: &dyn Names) -> Result<Ty, Error> {
    let mut p = P {
        t: lex(s)?,
        i: 0,
        names,
        src: s,
    };
    let t = p.type_name()?;
    if p.i != p.t.len() {
        return Err(p.err("trailing tokens"));
    }
    Ok(t)
}

#[cfg(test)]
mod tests {
    use super::*;

    struct N;
    impl Names for N {
        fn tag(&self, union: bool, tag: &str) -> Ty {
            Ty::Other(format!("{}{tag}", if union { "u:" } else { "s:" }))
        }
        fn enum_tag(&self, tag: &str) -> Ty {
            Ty::Other(format!("e:{tag}"))
        }
        fn anon(&self) -> Option<Ty> {
            Some(Ty::Other("anon".into()))
        }
    }

    fn p(s: &str) -> Ty {
        parse(s, &N).unwrap()
    }

    fn ptr(t: Ty) -> Ty {
        Ty::Ptr(Box::new(t))
    }

    #[test]
    fn spellings() {
        use Prim::*;
        assert_eq!(p("unsigned long"), Ty::Prim(ULong));
        assert_eq!(p("long long"), Ty::Prim(LongLong));
        assert_eq!(p("unsigned"), Ty::Prim(UInt));
        assert_eq!(p("long double"), Ty::Prim(LongDouble));
        assert_eq!(p("const char *"), ptr(Ty::Const(Box::new(Ty::Prim(Char)))));
        assert_eq!(p("char *const"), Ty::Const(Box::new(ptr(Ty::Prim(Char)))));
        assert_eq!(
            p("unsigned char[16]"),
            Ty::Array(Box::new(Ty::Prim(UChar)), Some(16))
        );
        assert_eq!(
            p("int[2][3]"),
            Ty::Array(
                Box::new(Ty::Array(Box::new(Ty::Prim(Int)), Some(3))),
                Some(2)
            )
        );
        assert_eq!(
            p("struct z_stream_s *"),
            ptr(Ty::Other("s:z_stream_s".into()))
        );
        assert_eq!(
            p("union anon_t::(anonymous at z.c:2:47)"),
            Ty::Other("anon".into())
        );
        assert_eq!(
            p("struct (unnamed at /a b/z.h:2:17)[2]"),
            Ty::Array(Box::new(Ty::Other("anon".into())), Some(2))
        );
        assert_eq!(
            p("voidpf (*)(voidpf, uInt, uInt)"),
            ptr(Ty::Func(Box::new(FnTy {
                ret: Ty::Named("voidpf".into()),
                params: vec![
                    Ty::Named("voidpf".into()),
                    Ty::Named("uInt".into()),
                    Ty::Named("uInt".into())
                ],
                variadic: false
            })))
        );
        assert_eq!(
            p("int (gzFile, const char *, ...)"),
            Ty::Func(Box::new(FnTy {
                ret: Ty::Prim(Int),
                params: vec![
                    Ty::Named("gzFile".into()),
                    ptr(Ty::Const(Box::new(Ty::Prim(Char))))
                ],
                variadic: true
            }))
        );
        assert_eq!(
            p("void (*[4])(void)"),
            Ty::Array(
                Box::new(ptr(Ty::Func(Box::new(FnTy {
                    ret: Ty::Prim(Void),
                    params: vec![],
                    variadic: false
                })))),
                Some(4)
            )
        );
        assert_eq!(
            p("int (*(*)(int))(char)"),
            ptr(Ty::Func(Box::new(FnTy {
                ret: ptr(Ty::Func(Box::new(FnTy {
                    ret: Ty::Prim(Int),
                    params: vec![Ty::Prim(Char)],
                    variadic: false
                }))),
                params: vec![Ty::Prim(Int)],
                variadic: false
            })))
        );
    }
}
