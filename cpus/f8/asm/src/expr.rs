//! Operand expressions: numbers (`12`, `0x1F`, `$1F`, `1Fh`, `%1010`,
//! `0b1010`, `'c'`), symbols, `$` alone for the current address, unary
//! `-`, `~`, `<` (low byte) and `>` (high byte), and the binary operators
//! `* / %`, `+ -`, `<< >>`, `== !=`, `&`, `^`, `|` in C precedence, with
//! parentheses.

use std::collections::BTreeMap;

/// Why an expression has no value.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ExprError {
    /// The text is not an expression.
    Syntax(String),
    /// A symbol is not defined (yet).
    Undefined(String),
    /// A division by zero.
    DivideByZero,
}

/// Evaluates `text` with the symbols defined so far and `here` as `$`.
///
/// # Errors
///
/// The text does not parse, names an undefined symbol or divides by zero.
pub fn eval(text: &str, symbols: &BTreeMap<String, i64>, here: i64) -> Result<i64, ExprError> {
    let tokens = lex(text)?;
    let mut p = Parser {
        tokens: &tokens,
        at: 0,
        symbols,
        here,
    };
    let v = p.binary(0)?;
    if p.at != tokens.len() {
        return Err(ExprError::Syntax(format!("unexpected text in `{text}`")));
    }
    Ok(v)
}

#[derive(Clone, Debug, PartialEq, Eq)]
enum Tok {
    Num(i64),
    Sym(String),
    Here,
    Op(&'static str),
    Open,
    Close,
}

const OPS: [&str; 14] = [
    "==", "!=", "<<", ">>", "+", "-", "*", "/", "%", "&", "|", "^", "~", "<",
];

fn lex(text: &str) -> Result<Vec<Tok>, ExprError> {
    let b = text.as_bytes();
    let mut out = Vec::new();
    let mut i = 0;
    while i < b.len() {
        let c = b[i];
        if c.is_ascii_whitespace() {
            i += 1;
        } else if c == b'(' {
            out.push(Tok::Open);
            i += 1;
        } else if c == b')' {
            out.push(Tok::Close);
            i += 1;
        } else if c == b'\'' {
            if i + 2 >= b.len() || b[i + 2] != b'\'' {
                return Err(ExprError::Syntax(format!("bad character in `{text}`")));
            }
            out.push(Tok::Num(i64::from(b[i + 1])));
            i += 3;
        } else if c == b'$' {
            let end = scan(b, i + 1, |c| c.is_ascii_hexdigit());
            if end == i + 1 {
                out.push(Tok::Here);
            } else {
                out.push(Tok::Num(radix(&text[i + 1..end], 16, text)?));
            }
            i = end;
        } else if c == b'%'
            && i + 1 < b.len()
            && (b[i + 1] == b'0' || b[i + 1] == b'1')
            && prefix_ok(&out)
        {
            let end = scan(b, i + 1, |c| c == b'0' || c == b'1');
            out.push(Tok::Num(radix(&text[i + 1..end], 2, text)?));
            i = end;
        } else if c.is_ascii_digit() {
            let end = scan(b, i, |c| c.is_ascii_alphanumeric() || c == b'_');
            out.push(Tok::Num(number(&text[i..end], text)?));
            i = end;
        } else if c.is_ascii_alphabetic() || c == b'_' || c == b'.' {
            let end = scan(b, i, |c| {
                c.is_ascii_alphanumeric() || c == b'_' || c == b'.'
            });
            out.push(Tok::Sym(text[i..end].to_owned()));
            i = end;
        } else if c == b'>' && !b[i..].starts_with(b">>") {
            out.push(Tok::Op(">"));
            i += 1;
        } else if let Some(op) = OPS.iter().find(|op| b[i..].starts_with(op.as_bytes())) {
            out.push(Tok::Op(op));
            i += op.len();
        } else {
            return Err(ExprError::Syntax(format!(
                "unexpected `{}` in `{text}`",
                c as char
            )));
        }
    }
    Ok(out)
}

fn prefix_ok(out: &[Tok]) -> bool {
    matches!(out.last(), None | Some(Tok::Op(_) | Tok::Open))
}

fn scan(b: &[u8], mut i: usize, f: impl Fn(u8) -> bool) -> usize {
    while i < b.len() && f(b[i]) {
        i += 1;
    }
    i
}

fn radix(digits: &str, r: u32, text: &str) -> Result<i64, ExprError> {
    i64::from_str_radix(&digits.replace('_', ""), r)
        .map_err(|_| ExprError::Syntax(format!("bad number in `{text}`")))
}

fn number(s: &str, text: &str) -> Result<i64, ExprError> {
    let lower = s.to_ascii_lowercase();
    if let Some(h) = lower.strip_prefix("0x") {
        radix(h, 16, text)
    } else if let Some(d) = lower.strip_prefix("0b") {
        radix(d, 2, text)
    } else if let Some(h) = lower.strip_suffix('h') {
        radix(h, 16, text)
    } else {
        radix(&lower, 10, text)
    }
}

struct Parser<'a> {
    tokens: &'a [Tok],
    at: usize,
    symbols: &'a BTreeMap<String, i64>,
    here: i64,
}

const LEVELS: [&[&str]; 7] = [
    &["|"],
    &["^"],
    &["&"],
    &["==", "!="],
    &["<<", ">>"],
    &["+", "-"],
    &["*", "/", "%"],
];

impl Parser<'_> {
    fn binary(&mut self, level: usize) -> Result<i64, ExprError> {
        if level == LEVELS.len() {
            return self.unary();
        }
        let mut v = self.binary(level + 1)?;
        while let Some(Tok::Op(op)) = self.tokens.get(self.at) {
            if !LEVELS[level].contains(op) {
                break;
            }
            let op = *op;
            self.at += 1;
            let r = self.binary(level + 1)?;
            v = match op {
                "|" => v | r,
                "^" => v ^ r,
                "&" => v & r,
                "==" => i64::from(v == r),
                "!=" => i64::from(v != r),
                "<<" => v.wrapping_shl(r as u32),
                ">>" => v.wrapping_shr(r as u32),
                "+" => v.wrapping_add(r),
                "-" => v.wrapping_sub(r),
                "*" => v.wrapping_mul(r),
                "/" => v.checked_div(r).ok_or(ExprError::DivideByZero)?,
                _ => v.checked_rem(r).ok_or(ExprError::DivideByZero)?,
            };
        }
        Ok(v)
    }

    fn unary(&mut self) -> Result<i64, ExprError> {
        let t = self
            .tokens
            .get(self.at)
            .cloned()
            .ok_or_else(|| ExprError::Syntax("the expression ends early".to_owned()))?;
        self.at += 1;
        match t {
            Tok::Num(n) => Ok(n),
            Tok::Here => Ok(self.here),
            Tok::Sym(s) => self.symbols.get(&s).copied().ok_or(ExprError::Undefined(s)),
            Tok::Open => {
                let v = self.binary(0)?;
                if self.tokens.get(self.at) != Some(&Tok::Close) {
                    return Err(ExprError::Syntax("a `(` is not closed".to_owned()));
                }
                self.at += 1;
                Ok(v)
            }
            Tok::Op("-") => Ok(self.unary()?.wrapping_neg()),
            Tok::Op("~") => Ok(!self.unary()?),
            Tok::Op("<") => Ok(self.unary()? & 0xFF),
            Tok::Op(">") => Ok((self.unary()? >> 8) & 0xFF),
            Tok::Op(op) => Err(ExprError::Syntax(format!("unexpected `{op}`"))),
            Tok::Close => Err(ExprError::Syntax("unexpected `)`".to_owned())),
        }
    }
}
