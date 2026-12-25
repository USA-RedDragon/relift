//! An assembler for the Fairchild F8 (3850): our own, MIT, for relift's
//! test cartridges and firmware. Two passes over one source text.
//!
//! Syntax, one statement per line:
//! - `name:` defines a label at the current address; a statement may follow
//!   on the same line.
//! - `name = expr` (or `name .equ expr`) defines a constant.
//! - Mnemonics and operands as in the 3850 data sheet, case-insensitive:
//!   `LR A,KU`, `LR 3,A`, `LR A,I`, `LISU 4`, `LIS 0xF`, `BT 3,label`,
//!   `BF 0x4,label`, `INS 1`, `OUTS 5`, `IN 0x20`, `PI label`, `JMP label`,
//!   `DCI table`, `DS 2`, and the branch aliases `BR`, `BP`, `BC`, `BZ`,
//!   `BM`, `BNC`, `BNZ`, `BNO`, `BR7` and `CLR`. Register operands are 0
//!   to 11, `J`, `HU`, `HL`, `S`, `I`, `D` or an expression.
//! - Directives: `.org expr`, `.db expr|"text", ...` (bytes), `.dw expr, ...`
//!   (16-bit words, high byte first like the F8's own addresses),
//!   `.fill count[,value]`, `.align n[,value]` and `.assert expr[,"text"]`
//!   (fails the build when the value is 0).
//! - Comments are C style, `//` to the end of the line and `/* ... */`.
//! - Expressions: see [`expr`].
//!
//! `.org`, `.fill` and `.align` take only symbols defined above them.

pub mod expr;
pub mod ops;

use std::collections::BTreeMap;
use std::fmt;

use ops::{Row, Shape, TABLE};

/// An assembly error at a source line.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error {
    /// The 1-based source line.
    pub line: usize,
    /// What is wrong.
    pub message: String,
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "line {}: {}", self.line, self.message)
    }
}

impl core::error::Error for Error {}

/// One assembled statement for a listing.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Listed {
    /// The 1-based source line.
    pub line: usize,
    /// The address of its first byte.
    pub addr: u16,
    /// Its bytes.
    pub bytes: Vec<u8>,
    /// Whether it is an instruction (not data).
    pub instruction: bool,
}

/// The assembled program.
#[derive(Clone, Debug, Default)]
pub struct Image {
    /// Every byte placed, by address.
    pub bytes: BTreeMap<u16, u8>,
    /// Every label and constant.
    pub symbols: BTreeMap<String, i64>,
    /// The statements that placed bytes, in source order.
    pub listing: Vec<Listed>,
}

impl Image {
    /// The bytes from `base` for `size` bytes, `fill` where nothing was
    /// placed.
    ///
    /// # Errors
    ///
    /// A byte was placed outside the range.
    pub fn flat(&self, base: u16, size: usize, fill: u8) -> Result<Vec<u8>, String> {
        let mut out = vec![fill; size];
        for (&a, &b) in &self.bytes {
            let off = usize::from(a).wrapping_sub(usize::from(base));
            if usize::from(a) < usize::from(base) || off >= size {
                return Err(format!(
                    "a byte at {a:#06x} is outside {base:#06x}+{size:#x}"
                ));
            }
            out[off] = b;
        }
        Ok(out)
    }
}

/// Assembles `source`.
///
/// # Errors
///
/// The first error found, with its line.
pub fn assemble(source: &str) -> Result<Image, Error> {
    let lines = strip_comments(source).map_err(|(line, message)| Error { line, message })?;
    let mut symbols = BTreeMap::new();
    pass(&lines, &mut symbols, false)?;
    pass(&lines, &mut symbols, true)
}

fn strip_comments(source: &str) -> Result<Vec<String>, (usize, String)> {
    let mut out = vec![String::new()];
    let mut chars = source.chars().peekable();
    let mut block = None;
    let mut quote = None;
    while let Some(c) = chars.next() {
        let line = out.len();
        if c == '\n' {
            if quote.is_some() {
                return Err((line, "a quote is not closed".to_owned()));
            }
            out.push(String::new());
            continue;
        }
        if block.is_some() {
            if c == '*' && chars.peek() == Some(&'/') {
                chars.next();
                block = None;
            }
            continue;
        }
        let cur = out.last_mut().expect("there is a line");
        if let Some(q) = quote {
            cur.push(c);
            if c == q {
                quote = None;
            }
            continue;
        }
        match c {
            '"' | '\'' => {
                quote = Some(c);
                cur.push(c);
            }
            '/' if chars.peek() == Some(&'/') => {
                for d in chars.by_ref() {
                    if d == '\n' {
                        out.push(String::new());
                        break;
                    }
                }
            }
            '/' if chars.peek() == Some(&'*') => {
                chars.next();
                block = Some(line);
                cur.push(' ');
            }
            _ => cur.push(c),
        }
    }
    if let Some(line) = block {
        return Err((line, "a `/*` comment is not closed".to_owned()));
    }
    Ok(out)
}

fn split_operands(text: &str) -> Vec<String> {
    let mut out = Vec::new();
    let mut cur = String::new();
    let mut depth = 0i32;
    let mut quote = None;
    for c in text.chars() {
        if let Some(q) = quote {
            cur.push(c);
            if c == q {
                quote = None;
            }
            continue;
        }
        match c {
            '"' | '\'' => {
                quote = Some(c);
                cur.push(c);
            }
            '(' => {
                depth += 1;
                cur.push(c);
            }
            ')' => {
                depth -= 1;
                cur.push(c);
            }
            ',' if depth == 0 => out.push(core::mem::take(&mut cur).trim().to_owned()),
            _ => cur.push(c),
        }
    }
    let last = cur.trim();
    if !last.is_empty() || !out.is_empty() {
        out.push(last.to_owned());
    }
    out
}

fn is_ident(s: &str) -> bool {
    let mut cs = s.chars();
    matches!(cs.next(), Some(c) if c.is_ascii_alphabetic() || c == '_' || c == '.')
        && cs.all(|c| c.is_ascii_alphanumeric() || c == '_' || c == '.')
}

struct Pass<'a> {
    symbols: &'a mut BTreeMap<String, i64>,
    last: bool,
    line: usize,
    pc: i64,
    image: Image,
}

fn pass(lines: &[String], symbols: &mut BTreeMap<String, i64>, last: bool) -> Result<Image, Error> {
    let mut p = Pass {
        symbols,
        last,
        line: 0,
        pc: 0,
        image: Image::default(),
    };
    for (i, text) in lines.iter().enumerate() {
        p.line = i + 1;
        p.statement(text.trim()).map_err(|message| Error {
            line: i + 1,
            message,
        })?;
    }
    p.image.symbols = p.symbols.clone();
    Ok(p.image)
}

impl Pass<'_> {
    fn define(&mut self, name: &str, value: i64) -> Result<(), String> {
        if !is_ident(name) {
            return Err(format!("`{name}` is not a name"));
        }
        if ops::register(&name.to_ascii_uppercase()).is_some() {
            return Err(format!("`{name}` is a register name"));
        }
        match self.symbols.get(name) {
            Some(&old) if !self.last => Err(format!("`{name}` is defined twice (first {old:#x})")),
            Some(&old) if old != value => Err(format!(
                "`{name}` moved between passes ({old:#x} to {value:#x})"
            )),
            _ => {
                self.symbols.insert(name.to_owned(), value);
                Ok(())
            }
        }
    }

    fn value(&self, text: &str) -> Result<i64, String> {
        match expr::eval(text, self.symbols, self.pc) {
            Ok(v) => Ok(v),
            Err(expr::ExprError::Undefined(_)) if !self.last => Ok(0),
            Err(e) => Err(describe(&e)),
        }
    }

    fn known(&self, text: &str) -> Result<i64, String> {
        expr::eval(text, self.symbols, self.pc).map_err(|e| describe(&e))
    }

    fn statement(&mut self, text: &str) -> Result<(), String> {
        if text.is_empty() {
            return Ok(());
        }
        if let Some(colon) = text.find(':') {
            let name = text[..colon].trim();
            if is_ident(name) && !text[..colon].contains(['"', '\'']) {
                self.define(name, self.pc)?;
                return self.statement(text[colon + 1..].trim());
            }
        }
        let (head, rest) = match text.find(char::is_whitespace) {
            Some(i) => (&text[..i], text[i..].trim()),
            None => (text, ""),
        };
        if let Some(value) = rest.strip_prefix('=').or_else(|| {
            rest.get(..4)
                .filter(|d| d.eq_ignore_ascii_case(".equ"))
                .map(|_| &rest[4..])
        }) {
            if !self.symbols.contains_key(head) || self.last {
                let v = if self.last {
                    self.known(value.trim())?
                } else {
                    match expr::eval(value.trim(), self.symbols, self.pc) {
                        Ok(v) => v,
                        Err(expr::ExprError::Undefined(_)) => return Ok(()),
                        Err(e) => return Err(describe(&e)),
                    }
                };
                if self.last {
                    self.symbols.insert(head.to_owned(), v);
                } else {
                    self.define(head, v)?;
                }
            }
            return Ok(());
        }
        if head.starts_with('.') {
            return self.directive(&head.to_ascii_lowercase(), rest);
        }
        self.instruction(&head.to_ascii_uppercase(), rest)
    }

    fn place(&mut self, bytes: Vec<u8>, instruction: bool) -> Result<(), String> {
        let addr = self.pc;
        for (i, b) in bytes.iter().enumerate() {
            let a = addr + i as i64;
            let a = u16::try_from(a).map_err(|_| format!("address {a:#x} is outside 64 KiB"))?;
            if self.image.bytes.insert(a, *b).is_some() {
                return Err(format!("{a:#06x} is assembled twice"));
            }
        }
        self.pc += bytes.len() as i64;
        if self.last {
            self.image.listing.push(Listed {
                line: self.line,
                addr: addr as u16,
                bytes,
                instruction,
            });
        }
        Ok(())
    }

    fn directive(&mut self, name: &str, rest: &str) -> Result<(), String> {
        let args = split_operands(rest);
        match name {
            ".org" => {
                let [a] = args.as_slice() else {
                    return Err(".org takes one address".to_owned());
                };
                self.pc = self.known(a)?;
                if !(0..=0xFFFF).contains(&self.pc) {
                    return Err(format!(".org {:#x} is outside 64 KiB", self.pc));
                }
                Ok(())
            }
            ".db" => {
                let mut bytes = Vec::new();
                for a in &args {
                    if let Some(s) = a.strip_prefix('"').and_then(|s| s.strip_suffix('"')) {
                        bytes.extend(s.bytes());
                    } else {
                        bytes.push(byte(self.value(a)?)?);
                    }
                }
                self.place(bytes, false)
            }
            ".dw" => {
                let mut bytes = Vec::new();
                for a in &args {
                    let v = word(self.value(a)?)?;
                    bytes.extend(v.to_be_bytes());
                }
                self.place(bytes, false)
            }
            ".fill" | ".align" => {
                let (n, v) = match args.as_slice() {
                    [n] => (self.known(n)?, 0xFF),
                    [n, v] => (self.known(n)?, self.known(v)?),
                    _ => return Err(format!("{name} takes a count and an optional value")),
                };
                let count = if name == ".fill" {
                    n
                } else if n <= 0 {
                    return Err(".align needs a positive size".to_owned());
                } else {
                    (n - self.pc.rem_euclid(n)) % n
                };
                if count < 0 {
                    return Err(format!("{name} count {count} is negative"));
                }
                let v = byte(v)?;
                self.place(vec![v; count as usize], false)
            }
            ".assert" => {
                let (e, what) = match args.as_slice() {
                    [e] => (e, e.clone()),
                    [e, m] => (e, m.trim_matches('"').to_owned()),
                    _ => return Err(".assert takes an expression and an optional text".to_owned()),
                };
                if self.last && self.known(e)? == 0 {
                    return Err(format!("assertion failed: {what}"));
                }
                Ok(())
            }
            _ => Err(format!("unknown directive `{name}`")),
        }
    }

    fn instruction(&mut self, mnemonic: &str, rest: &str) -> Result<(), String> {
        let operands = split_operands(rest);
        let upper: Vec<String> = operands.iter().map(|o| o.to_ascii_uppercase()).collect();
        let rows: Vec<&Row> = TABLE.iter().filter(|r| r.mnemonic == mnemonic).collect();
        if rows.is_empty() {
            return Err(format!("unknown instruction `{mnemonic}`"));
        }
        for r in rows {
            if let Some(bytes) = self.try_row(r, &operands, &upper)? {
                return self.place(bytes, true);
            }
        }
        Err(format!("`{mnemonic} {rest}` has no encoding"))
    }

    fn register(&self, text: &str, upper: &str) -> Result<Option<u8>, String> {
        if let Some(r) = ops::register(upper) {
            return Ok(Some(r));
        }
        if matches!(
            upper,
            "A" | "W" | "K" | "KU" | "KL" | "Q" | "QU" | "QL" | "H" | "P" | "P0" | "IS" | "DC"
        ) {
            return Ok(None);
        }
        match expr::eval(text, self.symbols, self.pc) {
            Ok(v) if (0..=14).contains(&v) => Ok(Some(v as u8)),
            Ok(v) => Err(format!("register {v} is not 0 to 14")),
            Err(expr::ExprError::Undefined(_)) if !self.last => Ok(Some(0)),
            Err(e) => Err(describe(&e)),
        }
    }

    fn try_row(
        &self,
        r: &Row,
        ops: &[String],
        upper: &[String],
    ) -> Result<Option<Vec<u8>>, String> {
        let n = r.fixed.len();
        let rest: &[String] = match r.shape {
            Shape::RegFirst => {
                if ops.len() != 2 || upper[1] != "A" {
                    return Ok(None);
                }
                return Ok(self
                    .register(&ops[0], &upper[0])?
                    .map(|x| vec![r.opcode + x]));
            }
            _ => {
                if upper.len() < n || upper[..n].iter().zip(r.fixed).any(|(a, b)| a != b) {
                    return Ok(None);
                }
                &ops[n..]
            }
        };
        let want = match r.shape {
            Shape::None => 0,
            Shape::MaskRel(_) => 2,
            _ => 1,
        };
        if rest.len() != want {
            return Ok(None);
        }
        let ranged = |v: i64, lo: i64, hi: i64, what: &str| -> Result<u8, String> {
            if (lo..=hi).contains(&v) {
                Ok(v as u8)
            } else {
                Err(format!("{what} {v} is not {lo} to {hi}"))
            }
        };
        let bytes = match r.shape {
            Shape::None => vec![r.opcode],
            Shape::Reg | Shape::RegSecond | Shape::RegFirst => {
                let up = rest[0].to_ascii_uppercase();
                match self.register(&rest[0], &up)? {
                    Some(x) => vec![r.opcode + x],
                    None => return Ok(None),
                }
            }
            Shape::Imm3 => vec![r.opcode + ranged(self.value(&rest[0])?, 0, 7, "value")?],
            Shape::Imm4 => vec![r.opcode + ranged(self.value(&rest[0])?, 0, 15, "value")?],
            Shape::ShortPort => {
                let p = ranged(self.value(&rest[0])?, 0, 15, "port")?;
                if p == 2 || p == 3 {
                    return Err(format!("port {p} has no short form; use IN or OUT"));
                }
                vec![r.opcode + p]
            }
            Shape::Imm8 => vec![r.opcode, byte(self.value(&rest[0])?)?],
            Shape::Port8 => vec![r.opcode, ranged(self.value(&rest[0])?, 0, 255, "port")?],
            Shape::Addr16 => {
                let [h, l] = word(self.value(&rest[0])?)?.to_be_bytes();
                vec![r.opcode, h, l]
            }
            Shape::Rel => vec![r.opcode, self.displacement(&rest[0])?],
            Shape::MaskRel(bits) => {
                let m = ranged(self.value(&rest[0])?, 0, (1 << bits) - 1, "test mask")?;
                vec![r.opcode + m, self.displacement(&rest[1])?]
            }
        };
        Ok(Some(bytes))
    }

    fn displacement(&self, target: &str) -> Result<u8, String> {
        let t = self.value(target)?;
        if !self.last {
            return Ok(0);
        }
        let d = t - (self.pc + 1);
        if (-128..=127).contains(&d) {
            Ok(d as u8)
        } else {
            Err(format!(
                "branch to {t:#x} is {d} bytes away, outside -128 to 127"
            ))
        }
    }
}

fn byte(v: i64) -> Result<u8, String> {
    if (-128..=255).contains(&v) {
        Ok(v as u8)
    } else {
        Err(format!("{v} does not fit a byte"))
    }
}

fn word(v: i64) -> Result<u16, String> {
    if (-0x8000..=0xFFFF).contains(&v) {
        Ok(v as u16)
    } else {
        Err(format!("{v} does not fit 16 bits"))
    }
}

fn describe(e: &expr::ExprError) -> String {
    match e {
        expr::ExprError::Syntax(s) => s.clone(),
        expr::ExprError::Undefined(s) => format!("`{s}` is not defined"),
        expr::ExprError::DivideByZero => "division by zero".to_owned(),
    }
}
