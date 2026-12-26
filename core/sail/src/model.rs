//! A Sail model as tables: top-level items are split cheaply from the
//! `.sail` files, and function bodies and `val` signatures are parsed lazily.

use std::cell::RefCell;
use std::collections::HashMap;
use std::path::Path;
use std::rc::Rc;

use crate::ast::{Clause, Expr, Typ};
use crate::parse::{Infix, Parser};

/// A `val` signature: parameter and return types, and the extern name.
#[derive(Clone, Debug, PartialEq)]
pub struct Sig {
    /// The parameter types and return type; `None` when the type did not parse.
    /// A value that is not a function has no parameters.
    pub fun: Option<(Vec<Typ>, Typ)>,
    /// The quoted string or braced block of `val f = pure "x" : ...`.
    pub extern_: Option<String>,
}

/// The fields of a bitfield: name to high and low bit.
pub type BitFields = HashMap<String, (u32, u32)>;

/// The parsed clauses of a function, or the parse error.
type Parsed = Result<Rc<Vec<Clause>>, String>;

/// The tables built from the Sail sources.
#[derive(Default)]
pub struct Model {
    /// Function name to the raw text of each clause.
    pub funcs: HashMap<String, Vec<String>>,
    /// Function name to the raw text of its `val`.
    pub vals: HashMap<String, String>,
    /// Register name to its type and initial value text.
    pub registers: HashMap<String, (String, Option<String>)>,
    /// Top-level `let` name to its value text.
    pub lets: HashMap<String, String>,
    /// Enum name to its members.
    pub enums: HashMap<String, Vec<String>>,
    /// Enum member to its enum and position.
    pub enum_of: HashMap<String, (String, usize)>,
    /// Struct name to its fields (name, type text).
    pub structs: HashMap<String, Vec<(String, String)>>,
    /// Bitfield name to its width and fields (name to high and low bit).
    pub bitfields: HashMap<String, (u32, BitFields)>,
    /// Overload name to its candidates; operators are named `op` plus the symbol.
    pub overloads: HashMap<String, Vec<String>>,
    /// Type synonym name to its right-hand side text.
    pub types: HashMap<String, String>,
    /// Union constructor to its union.
    pub unions: HashMap<String, String>,
    /// Functions defined in `stubs.sail`: placeholders for implementation
    /// choices, which the generator must not inline silently.
    pub stubs: std::collections::HashSet<String>,
    parsed: RefCell<HashMap<String, Parsed>>,
    infix: Infix,
    /// The `$relift patch` and `$relift relax` lines of the overlays
    /// loaded, with the number of function texts each changed.
    pub patched: Vec<(String, usize)>,
    sigs: RefCell<HashMap<String, Option<Rc<Sig>>>>,
    /// The names `$ifdef` treats as defined (none by default).
    pub defines: std::collections::HashSet<String>,
    /// Mapping name to the text of each row, in order: the rows of a
    /// braced `mapping` and every `mapping clause` (see [`crate::mapping`]).
    pub mappings: HashMap<String, Vec<String>>,
    /// Mapping name to the two sides of the type its header gives.
    pub mapping_types: HashMap<String, (String, String)>,
    /// Union constructor (or `newtype` constructor) to its argument type.
    pub ctor_types: HashMap<String, String>,
    /// Functions defined from clauses built in code ([`Model::define`]).
    pub(crate) built: HashMap<String, Rc<Vec<Clause>>>,
}

const START_KWS: &[&str] = &[
    "function",
    "val",
    "register",
    "let",
    "enum",
    "struct",
    "bitfield",
    "union",
    "type",
    "overload",
    "mapping",
    "scattered",
    "end",
    "default",
    "infix",
    "infixl",
    "infixr",
    "termination_measure",
    "outcome",
    "instantiation",
    "newtype",
];

const LIB_FILES: &[&str] = &[
    "flow.sail",
    "arith.sail",
    "vector.sail",
    "real.sail",
    "string.sail",
    "option.sail",
    "reverse_endianness.sail",
    "mono_rewrites.sail",
    "concurrency_interface.sail",
];

/// Whether `name` matches `glob`, where `*` matches any run of characters.
fn glob_match(glob: &str, name: &str) -> bool {
    let parts: Vec<&str> = glob.split('*').collect();
    if parts.len() == 1 {
        return glob == name;
    }
    let (first, last) = (parts[0], parts[parts.len() - 1]);
    if name.len() < first.len() + last.len() || !name.starts_with(first) || !name.ends_with(last) {
        return false;
    }
    let mut rest = &name[first.len()..name.len() - last.len()];
    for p in &parts[1..parts.len() - 1] {
        match rest.find(p) {
            Some(i) => rest = &rest[i + p.len()..],
            None => return false,
        }
    }
    true
}

/// Makes the bits set in `mask` match anything in the first bit-list
/// pattern (`[b, b, ...] as name`) of a clause text; bit 0 of `mask` is the
/// list's last element. Gives `None` when the text has no such pattern.
fn relax_pattern(c: &str, mask: u32) -> Option<String> {
    let e = c.find("] as ")?;
    let s = c[..e].rfind('[')? + 1;
    let toks: Vec<&str> = c[s..e].split(',').map(str::trim).collect();
    let n = toks.len();
    let new: Vec<&str> = toks
        .iter()
        .enumerate()
        .map(|(i, t)| {
            if n - 1 - i < 32 && mask >> (n - 1 - i) & 1 == 1 {
                "_"
            } else {
                t
            }
        })
        .collect();
    Some(format!("{}{}{}", &c[..s], new.join(", "), &c[e..]))
}

/// Blanks block comments (Sail's nest), keeping line breaks, so text in a
/// comment at column 0 does not start an item.
/// `text` without its `//` comments.
fn strip_line_comments(text: &str) -> String {
    text.lines()
        .map(|l| l.split_once("//").map_or(l, |(a, _)| a))
        .collect::<Vec<_>>()
        .join("\n")
}

fn strip_block_comments(text: &str) -> String {
    let b: Vec<char> = text.chars().collect();
    let mut out = String::with_capacity(text.len());
    let (mut i, mut depth, mut in_str) = (0, 0usize, false);
    while i < b.len() {
        let c = b[i];
        if depth == 0 && c == '"' && (i == 0 || b[i - 1] != '\\') {
            in_str = !in_str;
        }
        if !in_str && c == '/' && b.get(i + 1) == Some(&'/') && depth == 0 {
            while i < b.len() && b[i] != '\n' {
                out.push(b[i]);
                i += 1;
            }
            continue;
        }
        if !in_str && c == '/' && b.get(i + 1) == Some(&'*') {
            depth += 1;
            out.push_str("  ");
            i += 2;
            continue;
        }
        if depth > 0 && c == '*' && b.get(i + 1) == Some(&'/') {
            depth -= 1;
            out.push_str("  ");
            i += 2;
            continue;
        }
        out.push(if depth > 0 && c != '\n' { ' ' } else { c });
        i += 1;
    }
    out
}

/// Drops `$` directives, and the lines of inactive `$ifdef` and `$ifndef`
/// branches (a name is defined when it is in `defines`), keeping line
/// numbering.
fn preprocess(text: &str, defines: &std::collections::HashSet<String>) -> String {
    let text = strip_block_comments(text);
    let text = text.as_str();
    let mut out: Vec<&str> = Vec::new();
    let mut stack: Vec<bool> = Vec::new();
    for line in text.split('\n') {
        let s = line.trim();
        if s.starts_with("$ifdef") || s.starts_with("$ifndef") {
            let name = s.split_whitespace().nth(1).unwrap_or("");
            let def = defines.contains(name);
            stack.push(if s.starts_with("$ifndef") { !def } else { def });
            out.push("");
        } else if s.starts_with("$else") {
            if let Some(top) = stack.last_mut() {
                *top = !*top;
            }
            out.push("");
        } else if s.starts_with("$endif") {
            stack.pop();
            out.push("");
        } else if s.starts_with('$') || !stack.iter().all(|a| *a) {
            out.push("");
        } else {
            out.push(line.strip_prefix("private ").unwrap_or(line));
        }
    }
    out.join("\n")
}

fn is_word(c: u8) -> bool {
    c.is_ascii_alphanumeric() || c == b'_'
}

/// Splits text into top-level items: each starts at column 0 with a keyword.
fn split_items(text: &str) -> Vec<String> {
    let starts = |line: &str| {
        START_KWS.iter().any(|kw| {
            line.strip_prefix(kw)
                .is_some_and(|r| r.as_bytes().first().is_none_or(|c| !is_word(*c)))
        })
    };
    let mut items: Vec<String> = Vec::new();
    let mut cur: Vec<&str> = Vec::new();
    let mut started = false;
    for line in text.split('\n') {
        if starts(line) {
            if started {
                items.push(cur.join("\n"));
            }
            cur = vec![line];
            started = true;
        } else {
            cur.push(line);
        }
    }
    if started {
        items.push(cur.join("\n"));
    }
    items
}

fn is_ws(c: u8) -> bool {
    matches!(c, b' ' | b'\t' | b'\n' | b'\r' | 0x0b | 0x0c)
}

fn skip_ws(b: &[u8], mut p: usize) -> usize {
    while p < b.len() && is_ws(b[p]) {
        p += 1;
    }
    p
}

fn ws1(b: &[u8], p: usize) -> Option<usize> {
    let q = skip_ws(b, p);
    (q > p).then_some(q)
}

/// The end of the identifier `[A-Za-z_][A-Za-z0-9_]*` at `p`.
fn ident(b: &[u8], p: usize) -> Option<usize> {
    if p >= b.len() || !(b[p].is_ascii_alphabetic() || b[p] == b'_') {
        return None;
    }
    let mut e = p + 1;
    while e < b.len() && is_word(b[e]) {
        e += 1;
    }
    Some(e)
}

fn int_of(s: &str) -> Option<u32> {
    s.trim().parse().ok()
}

fn first_word(it: &str) -> &str {
    it.split_whitespace().next().unwrap_or("")
}

impl Model {
    /// Loads the library files in `sail_lib` (missing ones are skipped) and the
    /// model sources `files` in `src`.
    pub fn load(sail_lib: &Path, src: &Path, files: &[&str]) -> std::io::Result<Model> {
        Model::load_defined(sail_lib, src, files, &[])
    }

    /// [`Model::load`] with the names `$ifdef` treats as defined.
    pub fn load_defined(
        sail_lib: &Path,
        src: &Path,
        files: &[&str],
        defines: &[&str],
    ) -> std::io::Result<Model> {
        let mut m = Model {
            defines: defines.iter().map(|d| d.to_string()).collect(),
            ..Model::default()
        };
        for f in LIB_FILES {
            let p = sail_lib.join(f);
            if p.exists() {
                m.load_file(&p)?;
            }
        }
        for f in files {
            let before: std::collections::HashSet<String> = m.funcs.keys().cloned().collect();
            m.load_file(&src.join(f))?;
            if *f == "stubs.sail" {
                m.stubs = m
                    .funcs
                    .keys()
                    .filter(|k| !before.contains(*k))
                    .cloned()
                    .collect();
            }
        }
        Ok(m)
    }

    /// Loads an overlay: a `.sail` file of a CPU layer whose items replace
    /// the model's. A `function` replaces every clause of that function; a
    /// `function clause` of a scattered function goes before the model's
    /// clauses of it, so it wins the clause choice; `val`, `register`,
    /// `let`, `enum`, `struct` and the rest replace or add by name. Lines
    /// starting with `$relift` edit the model before the items load:
    ///
    /// - `$relift patch GLOB FROM ==> TO`: replaces the text FROM with TO
    ///   (`\n` for a line break) in every function whose name matches GLOB
    ///   (`*` matches any run of characters).
    /// - `$relift relax F NEEDLE MASK`: in the clauses of scattered function
    ///   F whose text contains NEEDLE, the bits set in MASK (hex) of the
    ///   first bit-list pattern match anything.
    /// - `$relift drop_clause F NEEDLE`: removes the clauses of F whose text
    ///   contains NEEDLE.
    ///
    /// Every `patch` and `relax` line is listed in [`Model::patched`] with
    /// the number of texts it changed, so one that stops matching after a
    /// model update shows as 0. Other `$relift` lines are the CPU layer's.
    /// Gives the names of the replaced functions.
    pub fn load_overlay(&mut self, path: &Path) -> std::io::Result<Vec<String>> {
        let bytes = std::fs::read(path)?;
        let text = String::from_utf8_lossy(&bytes).replace("\r\n", "\n");
        Ok(self.overlay_text(&text))
    }

    /// [`Model::load_overlay`] on the overlay's text.
    pub fn overlay_text(&mut self, text: &str) -> Vec<String> {
        for line in text.lines() {
            let line = line.trim();
            if let Some(rest) = line.strip_prefix("$relift patch ") {
                let hit = self.patch_text(rest);
                self.patched.push((line.to_string(), hit));
            } else if let Some(rest) = line.strip_prefix("$relift relax ") {
                let hit = self.relax(rest);
                self.patched.push((line.to_string(), hit));
            } else if let Some(rest) = line.strip_prefix("$relift drop_clause ")
                && let Some((f, needle)) = rest.split_once(' ')
                && let Some(list) = self.funcs.get_mut(f)
            {
                list.retain(|c| !c.contains(needle.trim()));
                self.parsed.borrow_mut().remove(f);
            }
        }
        let mut replaced = Vec::new();
        let mut prepend: Vec<(String, Vec<String>)> = Vec::new();
        for it in split_items(&preprocess(text, &self.defines)) {
            let kw = first_word(&it).to_string();
            if kw == "function" {
                let b = it.as_bytes();
                let Some(p) = ws1(b, "function".len()) else {
                    continue;
                };
                if it[p..].starts_with("clause") {
                    if let Some(q) = ws1(b, p + "clause".len())
                        && let Some(e) = ident(b, q)
                    {
                        let name = &it[q..e];
                        match prepend.iter_mut().find(|(n, _)| n == name) {
                            Some((_, list)) => list.push(it.clone()),
                            None => prepend.push((name.to_string(), vec![it.clone()])),
                        }
                    }
                    continue;
                }
                if let Some(e) = ident(b, p) {
                    let name = op_name(&it, p, e);
                    self.funcs.insert(name.clone(), vec![it.clone()]);
                    self.parsed.borrow_mut().remove(&name);
                    replaced.push(name);
                }
                continue;
            }
            if kw == "val" {
                self.sigs.borrow_mut().clear();
            }
            let _ = self.add(&kw, &it);
        }
        for (name, mut cls) in prepend {
            let list = self.funcs.entry(name.clone()).or_default();
            cls.append(list);
            *list = cls;
            self.parsed.borrow_mut().remove(&name);
        }
        replaced
    }

    /// One `$relift patch` line; gives the number of texts changed.
    fn patch_text(&mut self, rest: &str) -> usize {
        let Some((glob, sub)) = rest.split_once(' ') else {
            return 0;
        };
        let Some((from, to)) = sub.split_once(" ==> ") else {
            return 0;
        };
        let from = from.trim().replace("\\n", "\n");
        let to = to.trim().replace("\\n", "\n");
        let mut hit = 0;
        for (name, list) in self.funcs.iter_mut() {
            if !glob_match(glob, name) {
                continue;
            }
            for c in list.iter_mut() {
                if c.contains(&from) {
                    *c = c.replace(&from, &to);
                    hit += 1;
                }
            }
            self.parsed.borrow_mut().remove(name);
        }
        hit
    }

    /// One `$relift relax` line; gives the number of clauses changed.
    fn relax(&mut self, rest: &str) -> usize {
        let f: Vec<&str> = rest.split_whitespace().collect();
        let [group, needle, m] = f[..] else {
            return 0;
        };
        let Ok(mask) = u32::from_str_radix(m.trim_start_matches("0x"), 16) else {
            return 0;
        };
        let Some(list) = self.funcs.get_mut(group) else {
            return 0;
        };
        let mut hit = 0;
        for c in list.iter_mut().filter(|c| c.contains(needle)) {
            if let Some(new) = relax_pattern(c, mask) {
                *c = new;
                hit += 1;
            }
        }
        self.parsed.borrow_mut().remove(group);
        hit
    }

    /// Adds the items of one `.sail` file.
    pub fn load_file(&mut self, path: &Path) -> std::io::Result<()> {
        let bytes = std::fs::read(path)?;
        let text = String::from_utf8_lossy(&bytes)
            .replace("\r\n", "\n")
            .replace('\r', "\n");
        self.load_text(&text);
        Ok(())
    }

    /// Adds the items of one `.sail` text.
    pub fn load_text(&mut self, text: &str) {
        for it in split_items(&preprocess(text, &self.defines)) {
            let kw = first_word(&it).to_string();
            let _ = self.add(&kw, &it);
        }
    }

    /// Records one top-level item; `None` when it does not have the expected
    /// shape, in which case nothing is recorded.
    fn add(&mut self, kw: &str, it: &str) -> Option<()> {
        match kw {
            "function" => self.add_function(it),
            "val" => self.add_val(it),
            "register" => self.add_register(it),
            "let" => self.add_let(it),
            "enum" => self.add_enum(it),
            "struct" => self.add_struct(it),
            "bitfield" => self.add_bitfield(it),
            "overload" => self.add_overload(it),
            "type" => self.add_type(it),
            "union" => self.add_union(it),
            "newtype" => self.add_newtype(it),
            "mapping" => self.add_mapping(it),
            "infix" | "infixl" | "infixr" => {
                let f: Vec<&str> = it.split_whitespace().collect();
                let assoc = match kw {
                    "infixl" => 'l',
                    "infixr" => 'r',
                    _ => 'n',
                };
                if let [_, n, op, ..] = f[..] {
                    self.infix.insert(op.into(), (n.parse().ok()?, assoc));
                    self.parsed.get_mut().clear();
                    self.sigs.get_mut().clear();
                }
                Some(())
            }
            _ => Some(()),
        }
    }

    fn add_function(&mut self, it: &str) -> Option<()> {
        let b = it.as_bytes();
        let p = ws1(b, "function".len())?;
        let mut name = None;
        if it[p..].starts_with("clause")
            && let Some(q) = ws1(b, p + 6)
            && let Some(e) = ident(b, q)
        {
            name = Some(&it[q..e]);
        }
        let name = match name {
            Some(n) => n.to_string(),
            None => op_name(it, p, ident(b, p)?),
        };
        self.funcs.entry(name).or_default().push(it.to_string());
        Some(())
    }

    fn add_val(&mut self, it: &str) -> Option<()> {
        let b = it.as_bytes();
        let mut p = ws1(b, 3)?;
        if b.get(p) == Some(&b'"') {
            p += 1;
        }
        let mut e = ident(b, p)?;
        // `val cast f : ...`: an implicit coercion (the evaluator's own
        // rules cover bool, bit and bits(1)); the name is the next word.
        if &it[p..e] == "cast"
            && let Some(q) = ws1(b, e)
            && let Some(e2) = ident(b, q)
        {
            p = q;
            e = e2;
        }
        self.vals.insert(op_name(it, p, e), it.to_string());
        Some(())
    }

    fn add_register(&mut self, it: &str) -> Option<()> {
        let it = strip_line_comments(it);
        let s = it.trim();
        let b = s.as_bytes();
        let p = ws1(b, "register".len())?;
        let e = ident(b, p)?;
        let name = &s[p..e];
        let p = skip_ws(b, e);
        if b.get(p) != Some(&b':') {
            return None;
        }
        let start = skip_ws(b, p + 1);
        let mut end = start + 1;
        loop {
            let c = *b.get(end - 1)?;
            if c == b'=' || c == b'\n' {
                return None;
            }
            let q = skip_ws(b, end);
            if q == b.len() {
                self.registers
                    .insert(name.to_string(), (s[start..end].trim().to_string(), None));
                return Some(());
            }
            if b[q] == b'=' {
                let v = skip_ws(b, q + 1);
                self.registers.insert(
                    name.to_string(),
                    (s[start..end].trim().to_string(), Some(s[v..].to_string())),
                );
                return Some(());
            }
            end += 1;
        }
    }

    fn add_let(&mut self, it: &str) -> Option<()> {
        let s = it.trim();
        let b = s.as_bytes();
        let p = ws1(b, 3)?;
        let e = ident(b, p)?;
        let name = &s[p..e];
        let mut p = skip_ws(b, e);
        if b.get(p) == Some(&b':') {
            let eq = s[p + 1..].find('=')? + p + 1;
            if eq <= p + 1 {
                return None;
            }
            p = eq;
        }
        if b.get(p) != Some(&b'=') {
            return None;
        }
        let v = skip_ws(b, p + 1);
        self.lets
            .insert(name.to_string(), s[v..].trim().to_string());
        Some(())
    }

    fn add_enum(&mut self, it: &str) -> Option<()> {
        let s = it.trim();
        let b = s.as_bytes();
        let p = ws1(b, 4)?;
        if s[p..].starts_with("clause")
            && let Some(q) = ws1(b, p + "clause".len())
            && let Some(e) = ident(b, q)
        {
            let (_, member) = s[e..].split_once('=')?;
            let member = strip_line_comments(member).trim().to_string();
            ident(member.as_bytes(), 0).filter(|end| *end == member.len())?;
            let list = self.enums.entry(s[q..e].to_string()).or_default();
            self.enum_of
                .insert(member.clone(), (s[q..e].to_string(), list.len()));
            list.push(member);
            return Some(());
        }
        let e = ident(b, p)?;
        let name = &s[p..e];
        let p = skip_ws(b, e);
        if b.get(p) != Some(&b'=') {
            return None;
        }
        let body = &s[skip_ws(b, p + 1)..];
        let inner = match body.find('{') {
            Some(ob) => {
                let cb = body.find('}')?;
                if cb > ob + 1 { &body[ob + 1..cb] } else { "" }
            }
            None => body.split('\n').next().unwrap_or(""),
        };
        let members: Vec<String> = inner
            .split(['|', ','])
            .map(str::trim)
            .filter(|x| !x.is_empty())
            .map(str::to_string)
            .collect();
        for (i, x) in members.iter().enumerate() {
            self.enum_of.insert(x.clone(), (name.to_string(), i));
        }
        self.enums.insert(name.to_string(), members);
        Some(())
    }

    fn add_struct(&mut self, it: &str) -> Option<()> {
        let b = it.as_bytes();
        let p = ws1(b, 6)?;
        let e = ident(b, p)?;
        let body = strip_line_comments(braced(it)?);
        let fields = body
            .split(',')
            .filter_map(|f| f.split_once(':'))
            .map(|(a, t)| (a.trim().to_string(), t.trim().to_string()))
            .collect();
        self.structs.insert(it[p..e].to_string(), fields);
        Some(())
    }

    fn add_bitfield(&mut self, it: &str) -> Option<()> {
        let b = it.as_bytes();
        let p = ws1(b, "bitfield".len())?;
        let e = ident(b, p)?;
        let name = &it[p..e];
        let p = skip_ws(b, e);
        if b.get(p) != Some(&b':') {
            return None;
        }
        let p = skip_ws(b, p + 1);
        if !it[p..].starts_with("bits(") {
            return None;
        }
        let ds = p + 5;
        let mut de = ds;
        while de < b.len() && b[de].is_ascii_digit() {
            de += 1;
        }
        if de == ds || b.get(de) != Some(&b')') {
            return None;
        }
        let width: u32 = it[ds..de].parse().ok()?;
        let mut fields = HashMap::new();
        for f in braced(it)?.split(',') {
            if let Some((a, t)) = f.split_once(':') {
                let t = t.trim();
                let range = match t.split_once("..") {
                    Some((hi, lo)) => {
                        if lo.contains("..") {
                            return None;
                        }
                        (int_of(hi)?, int_of(lo)?)
                    }
                    None => (int_of(t)?, int_of(t)?),
                };
                fields.insert(a.trim().to_string(), range);
            }
        }
        self.bitfields.insert(name.to_string(), (width, fields));
        Some(())
    }

    fn add_overload(&mut self, it: &str) -> Option<()> {
        let b = it.as_bytes();
        let p = ws1(b, "overload".len())?;
        let after_name = |e: usize| -> Option<usize> {
            let q = skip_ws(b, e);
            if b.get(q) != Some(&b'=') {
                return None;
            }
            let q = skip_ws(b, q + 1);
            (b.get(q) == Some(&b'{')).then_some(q)
        };
        let mut found: Option<(&str, usize)> = None;
        if it[p..].starts_with("operator")
            && let Some(q) = ws1(b, p + 8)
        {
            let mut e = q;
            while e < b.len() && !is_ws(b[e]) {
                e += 1;
            }
            while e > q {
                if let Some(ob) = after_name(e) {
                    found = Some((&it[p..e], ob));
                    break;
                }
                e -= 1;
            }
        }
        if found.is_none() {
            let e = ident(b, p)?;
            found = Some((&it[p..e], after_name(e)?));
        }
        let (raw, ob) = found?;
        let cb = it[ob + 1..].find('}')? + ob + 1;
        let mut name = raw.replace("operator", "").trim().to_string();
        if raw.starts_with("operator") {
            name = format!("op{name}");
        }
        let list = self.overloads.entry(name).or_default();
        list.extend(
            it[ob + 1..cb]
                .split(',')
                .map(str::trim)
                .filter(|x| !x.is_empty())
                .map(str::to_string),
        );
        Some(())
    }

    fn add_type(&mut self, it: &str) -> Option<()> {
        let s = it.trim();
        let b = s.as_bytes();
        let p = ws1(b, 4)?;
        let e = ident(b, p)?;
        let name = &s[p..e];
        let mut p = skip_ws(b, e);
        if b.get(p) == Some(&b'(') {
            p = s[p..].find(')')? + p + 1;
            p = skip_ws(b, p);
        }
        if b.get(p) == Some(&b':') {
            p = skip_ws(b, p + 1);
            let st = p;
            while p < b.len() && is_word(b[p]) {
                p += 1;
            }
            if p == st {
                return None;
            }
            p = skip_ws(b, p);
        }
        if b.get(p) != Some(&b'=') {
            return None;
        }
        let v = skip_ws(b, p + 1);
        self.types
            .insert(name.to_string(), s[v..].trim().to_string());
        Some(())
    }

    fn add_union(&mut self, it: &str) -> Option<()> {
        let b = it.as_bytes();
        let p = ws1(b, 5)?;
        if it[p..].starts_with("clause")
            && let Some(q) = ws1(b, p + 6)
            && let Some(e) = ident(b, q)
        {
            let rest = &it[e..];
            let eq = rest.find('=')?;
            let after = rest[eq + 1..].trim_start();
            let c_end = after.find(|c: char| !(c.is_ascii_alphanumeric() || c == '_'))?;
            if let Some((_, ty)) = after[c_end..].split_once(':') {
                let ty = strip_line_comments(ty);
                self.ctor_types
                    .insert(after[..c_end].to_string(), ty.trim().to_string());
            }
            self.unions
                .insert(after[..c_end].to_string(), it[q..e].to_string());
            return Some(());
        }
        let e = ident(b, p)?;
        let name = &it[p..e];
        for f in strip_line_comments(braced(it)?).split(',') {
            if let Some((c, _)) = f.split_once(':') {
                self.unions.insert(c.trim().to_string(), name.to_string());
            }
        }
        Some(())
    }

    /// `newtype N = C : T`: a union `N` with the one constructor `C`.
    fn add_newtype(&mut self, it: &str) -> Option<()> {
        let it = strip_line_comments(it);
        let b = it.as_bytes();
        let p = ws1(b, "newtype".len())?;
        let e = ident(b, p)?;
        let (_, rest) = it[e..].split_once('=')?;
        let (c, ty) = rest.split_once(':')?;
        let c = c.trim();
        ident(c.as_bytes(), 0).filter(|end| *end == c.len())?;
        self.unions.insert(c.to_string(), it[p..e].to_string());
        self.ctor_types.insert(c.to_string(), ty.trim().to_string());
        Some(())
    }

    /// `mapping f : A <-> B = { rows }` or `mapping clause f = row`.
    fn add_mapping(&mut self, it: &str) -> Option<()> {
        let it = strip_line_comments(it);
        let b = it.as_bytes();
        let p = ws1(b, "mapping".len())?;
        if it[p..].starts_with("clause")
            && let Some(q) = ws1(b, p + "clause".len())
            && let Some(e) = ident(b, q)
        {
            let (_, row) = it[e..].split_once('=')?;
            self.mappings
                .entry(it[q..e].to_string())
                .or_default()
                .push(row.trim().to_string());
            return Some(());
        }
        let e = ident(b, p)?;
        let name = it[p..e].to_string();
        let ob = it.find('{')?;
        let head = &it[e..ob];
        let head = head.trim().strip_suffix('=')?.trim();
        if let Some(t) = head.strip_prefix(':')
            && let Some(sides) = crate::mapping::type_sides(t)
        {
            self.mapping_types.insert(name.clone(), sides);
        }
        let rows = crate::mapping::body_rows(braced(&it)?);
        self.mappings.entry(name).or_default().extend(rows);
        Some(())
    }

    /// The clauses of function `name`, parsed on first use: parameter pattern,
    /// guard and body. `None` when there is no such function.
    pub fn func(&self, name: &str) -> Option<Result<Rc<Vec<Clause>>, String>> {
        if let Some(c) = self.built.get(name) {
            return Some(Ok(c.clone()));
        }
        if let Some(r) = self.parsed.borrow().get(name) {
            return Some(r.clone());
        }
        let res = match self.funcs.get(name) {
            Some(raws) => raws
                .iter()
                .map(|raw| parse_clause_with(raw, Some(&self.infix)))
                .collect::<Result<Vec<_>, _>>()
                .map(Rc::new),
            None => self.mapping_clauses(name)?.map(Rc::new),
        };
        self.parsed
            .borrow_mut()
            .insert(name.to_string(), res.clone());
        Some(res)
    }

    /// Whether `name` is a function: a `function` of the model or a mapping
    /// called as one ([`Model::func`]).
    #[must_use]
    pub fn has_func(&self, name: &str) -> bool {
        self.funcs.contains_key(name)
            || self.built.contains_key(name)
            || self.mapping_of(name).is_some()
    }

    /// The backwards function of mapping `name` when a call with one
    /// argument runs it right to left: the argument is a bit vector
    /// (`bits`) and only the mapping's right side is one, as Sail picks a
    /// mapping's direction by the argument's type.
    #[must_use]
    pub fn mapping_backwards(&self, name: &str, arg_bits: bool) -> Option<String> {
        if !arg_bits || self.funcs.contains_key(name) || !self.mappings.contains_key(name) {
            return None;
        }
        let (l, r) = self.mapping_type(name)?;
        let bits = |t: &str| {
            let t = t.trim();
            let t = self.types.get(t).map_or(t, |s| s.trim());
            t.starts_with("bits(") || t.starts_with("bitvector(")
        };
        (!bits(&l) && bits(&r)).then(|| format!("{name}_backwards"))
    }

    /// The mapping a call of `name` runs and whether backwards: `m` and
    /// `m_forwards` run mapping `m` left to right, `m_backwards` right to left.
    fn mapping_of<'a>(&self, name: &'a str) -> Option<(&'a str, bool)> {
        if self.mappings.contains_key(name) {
            return Some((name, false));
        }
        if let Some(m) = name.strip_suffix("_forwards")
            && self.mappings.contains_key(m)
        {
            return Some((m, false));
        }
        name.strip_suffix("_backwards")
            .filter(|m| self.mappings.contains_key(*m))
            .map(|m| (m, true))
    }

    /// The clauses of the function a mapping is in one direction: one per
    /// row of that direction, its source side the pattern and its other
    /// side the body, with the row's guard. `None` when `name` names no
    /// mapping.
    fn mapping_clauses(&self, name: &str) -> Option<Result<Vec<Clause>, String>> {
        use crate::mapping::Row;
        let (m, back) = self.mapping_of(name)?;
        let mut out = Vec::new();
        for row in self.mapping_rows(m) {
            let (from, to, g) = match (row, back) {
                (Row::Both(l, r, g), false) => (l, r, g),
                (Row::Both(l, r, g), true) | (Row::Backwards(l, r, g), true) => (r, l, g),
                (Row::Forwards(l, r), false) => (l, r, None),
                _ => continue,
            };
            let clause = (|| {
                let params = Parser::new(&from, Some(&self.infix))?.pat()?;
                let body = self.parse_expr(&to)?;
                let guard = g.map(|g| self.parse_expr(&g)).transpose()?;
                Ok::<_, String>(Clause {
                    params,
                    guard,
                    body,
                })
            })();
            match clause {
                Ok(c) => out.push(c),
                Err(e) => return Some(Err(format!("mapping {m}: {e}"))),
            }
        }
        Some(Ok(out))
    }

    /// The signature of the `val` declaration of `name`.
    pub fn sig(&self, name: &str) -> Option<Rc<Sig>> {
        if let Some(r) = self.sigs.borrow().get(name) {
            return r.clone();
        }
        let raw = self.vals.get(name)?;
        let out = Some(Rc::new(Sig {
            fun: parse_sig_type(raw, name, &self.infix),
            extern_: extern_of(raw),
        }));
        self.sigs.borrow_mut().insert(name.to_string(), out.clone());
        out
    }

    pub fn parse_expr(&self, text: &str) -> Result<Expr, String> {
        Parser::new(text, Some(&self.infix))?.expr(0)
    }

    pub(crate) fn parse_typ(&self, text: &str) -> Result<Typ, String> {
        Parser::new(text, Some(&self.infix))?.typ()
    }

    /// Parses every function, in name order: the number that parsed, and the
    /// name and error of each that did not.
    pub fn parse_all(&self) -> (usize, Vec<(String, String)>) {
        let mut names: Vec<&String> = self.funcs.keys().collect();
        names.sort();
        let mut ok = 0;
        let mut bad = Vec::new();
        for name in names {
            match self.func(name) {
                Some(Ok(_)) => ok += 1,
                Some(Err(e)) => bad.push((name.clone(), e)),
                None => {}
            }
        }
        (ok, bad)
    }
}

/// The name of a function or `val` whose name word ends at `e`: for
/// `operator <_s` it is `op<_s`, as the evaluator calls binary operators.
fn op_name(it: &str, p: usize, e: usize) -> String {
    let w = &it[p..e];
    if w != "operator" {
        return w.to_string();
    }
    let rest = it[e..].trim_start();
    let sym: String = rest
        .chars()
        .take_while(|c| !c.is_whitespace() && *c != '(')
        .collect();
    format!("op{sym}")
}

/// The text between the first `{` and the last `}` of `it`.
fn braced(it: &str) -> Option<&str> {
    let ob = it.find('{')?;
    let cb = it.rfind('}')?;
    Some(if cb > ob + 1 { &it[ob + 1..cb] } else { "" })
}

pub fn parse_clause(raw: &str) -> Result<Clause, String> {
    parse_clause_with(raw, None)
}

fn parse_clause_with(raw: &str, infix: Option<&Infix>) -> Result<Clause, String> {
    let mut p = Parser::new(raw, infix)?;
    p.expect("function")?;
    if p.peek_text() == "clause" {
        p.skip()?;
    }
    if p.ident()? == "operator" {
        p.skip()?;
    }
    let mut guard = None;
    let params;
    if p.at("(") && !p.at_k(")", 1) {
        let save = p.i;
        p.skip()?;
        let first = p.pat()?;
        if p.at("if") {
            p.skip()?;
            guard = Some(p.expr(0)?);
            p.expect(")")?;
            params = first;
        } else {
            p.i = save;
            params = p.pat()?;
        }
    } else {
        params = p.pat()?;
    }
    if p.at("if") {
        p.skip()?;
        guard = Some(p.expr(0)?);
    }
    if p.at("->") || p.at(":") {
        while !p.at("=") {
            p.skip()?;
        }
    }
    p.expect("=")?;
    let body = p.expr_or_assign()?;
    Ok(Clause {
        params,
        guard,
        body,
    })
}

/// Removes every `effect { ... }` from `s`.
fn strip_effects(s: &str) -> String {
    let b = s.as_bytes();
    let mut out = String::new();
    let mut i = 0;
    while i < s.len() {
        if s[i..].starts_with("effect") {
            let q = skip_ws(b, i + 6);
            if b.get(q) == Some(&b'{')
                && let Some(c) = s[q..].find('}')
            {
                i = q + c + 1;
                continue;
            }
        }
        let ch = s[i..].chars().next().unwrap_or(' ');
        out.push(ch);
        i += ch.len_utf8();
    }
    out
}

fn parse_sig_type(raw: &str, name: &str, infix: &Infix) -> Option<(Vec<Typ>, Typ)> {
    let i = match name.strip_prefix("op") {
        Some(sym) if raw.contains("operator") && !sym.is_empty() => {
            let o = raw.find("operator")? + "operator".len();
            raw[o..].find(sym)? + o + sym.len()
        }
        _ => raw.find(name)? + name.len(),
    };
    let rest = &raw[i..];
    let mut depth = 0i32;
    let mut colon = None;
    for (j, ch) in rest.char_indices() {
        match ch {
            '{' | '(' => depth += 1,
            '}' | ')' => depth -= 1,
            ':' if depth == 0 => {
                colon = Some(j);
                break;
            }
            _ => {}
        }
    }
    let mut body = colon.map_or(String::new(), |c| rest[c + 1..].to_string());
    body = strip_effects(&body);
    let t = body.trim_start();
    if t.starts_with("forall") && t.as_bytes().get(6).is_none_or(|c| !is_word(*c)) {
        let mut depth = 0i32;
        let cs: Vec<(usize, char)> = body.char_indices().collect();
        for (k, &(j, ch)) in cs.iter().enumerate() {
            match ch {
                '(' | '{' => depth += 1,
                ')' | '}' => depth -= 1,
                '.' if depth == 0 && matches!(cs.get(k + 1), Some((_, ' ' | '\n' | '('))) => {
                    body = body[j + 1..].to_string();
                    break;
                }
                _ => {}
            }
        }
    }
    let mut p = Parser::new(&body, Some(infix)).ok()?;
    match p.typ().ok()? {
        Typ::Fun(ps, r) => Some((ps, *r)),
        t => Some((Vec::new(), t)),
    }
}

/// The quoted string or braced block of `val f = [pure|impure|monadic] ...`.
fn extern_of(raw: &str) -> Option<String> {
    let b = raw.as_bytes();
    if !raw.starts_with("val") {
        return None;
    }
    let p = ws1(b, 3)?;
    let mut e = p;
    while e < b.len() && is_word(b[e]) {
        e += 1;
    }
    if e == p {
        return None;
    }
    if &raw[p..e] == "operator" {
        e = skip_ws(b, e);
        while e < b.len() && !is_ws(b[e]) {
            e += 1;
        }
    }
    let p = skip_ws(b, e);
    if b.get(p) != Some(&b'=') {
        return None;
    }
    let p = skip_ws(b, p + 1);
    let block_at = |q: usize| -> Option<String> {
        let q = skip_ws(b, q);
        match b.get(q)? {
            b'"' => {
                let c = raw[q + 1..].find('"')?;
                Some(raw[q..q + c + 2].to_string())
            }
            b'{' => {
                let c = raw[q + 1..].find('}')?;
                Some(raw[q..q + c + 2].to_string())
            }
            _ => None,
        }
    };
    for w in ["pure", "impure", "monadic"] {
        if raw[p..].starts_with(w)
            && let Some(r) = block_at(p + w.len())
        {
            return Some(r);
        }
    }
    block_at(p)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn globs() {
        assert!(glob_match("exec_*", "exec_add"));
        assert!(glob_match("*_txt", "a_txt"));
        assert!(glob_match("a*b*c", "a_b_c"));
        assert!(!glob_match("a*b*c", "a_c"));
        assert!(!glob_match("ab*ba", "aba"));
        assert!(glob_match("same", "same"));
        assert!(!glob_match("same", "other"));
    }

    #[test]
    fn relaxes_the_bit_list() {
        let c = "function clause dec ([bitone, bitzero, bitzero, _] as op) = x";
        let r = relax_pattern(c, 0b0110).expect("has a pattern");
        assert_eq!(r, "function clause dec ([bitone, _, _, _] as op) = x");
        assert_eq!(relax_pattern("function f x = x", 1), None);
    }

    #[test]
    fn overlay_replaces_prepends_and_patches() {
        let mut m = Model::default();
        m.load_text(
            "function f x = x + 1\n\
             function g x = f(x) + 2\n\
             function clause dec ([bitone, bitzero] as op) = f(0)\n\
             function clause dec ([bitzero, bitzero] as op) = g(0)\n",
        );
        let replaced = m.overlay_text(
            "$relift patch g f(x) + 2 ==> f(x) + 3\n\
             $relift patch nothing* a ==> b\n\
             $relift relax dec g(0) 0x2\n\
             $relift drop_clause dec f(0)\n\
             function f x = x + 7\n\
             function clause dec ([bitone, bitone] as op) = f(1)\n",
        );
        assert_eq!(replaced, vec!["f".to_string()]);
        assert_eq!(m.funcs["f"], vec!["function f x = x + 7".to_string()]);
        assert!(m.funcs["g"][0].contains("f(x) + 3"));
        let dec = &m.funcs["dec"];
        assert_eq!(dec.len(), 2);
        assert!(dec[0].contains("f(1)"));
        assert!(dec[1].contains("[_, bitzero] as op"));
        let hits: Vec<usize> = m.patched.iter().map(|p| p.1).collect();
        assert_eq!(hits, vec![1, 0, 1]);
    }

    #[test]
    fn nested_block_comments_hide_items() {
        let mut m = Model::default();
        m.load_text(
            "/* outer /* inner */\nfunction clause hidden x = x\n*/\n\
             function seen x = x\n",
        );
        assert!(m.funcs.contains_key("seen"));
        assert!(!m.funcs.contains_key("hidden"));
    }

    #[test]
    fn ifdef_follows_the_defines() {
        let text = "$ifdef FEATURE\nfunction a x = x\n$else\nfunction b x = x\n$endif\n";
        let mut on = Model {
            defines: ["FEATURE".to_string()].into_iter().collect(),
            ..Model::default()
        };
        on.load_text(text);
        assert!(on.funcs.contains_key("a") && !on.funcs.contains_key("b"));
        let mut off = Model::default();
        off.load_text(text);
        assert!(off.funcs.contains_key("b") && !off.funcs.contains_key("a"));
    }

    #[test]
    fn operators_casts_and_union_clauses() {
        let mut m = Model::default();
        m.load_text(
            "val operator <_s : (bits(8), bits(8)) -> bool\n\
             function operator <_s (x, y) = lt(x, y)\n\
             val cast bool_to_bits : bool -> bits(1)\n\
             union clause ast = ADD : (bits(5), bits(5))\n",
        );
        assert!(m.funcs.contains_key("op<_s"));
        assert!(m.vals.contains_key("op<_s"));
        assert!(m.vals.contains_key("bool_to_bits"));
        assert_eq!(m.unions.get("ADD").map(String::as_str), Some("ast"));
    }
}
