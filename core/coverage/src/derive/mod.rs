//! The extractors: per guest table, the ids of the spec entries that
//! relift's code handles, read from the code's own dispatch tables.
//!
//! The dispatch tables are found by `coverage:region` marks (see
//! [`crate::scan`]). The region line names the table and how to read it:
//!
//! ```text
//! /* coverage:region linux/syscalls-x86_64 */                     a switch: its case labels
//! /* coverage:region switch/ipc kind=entries prefix=fsp-srv: */    an initializer: the first field of each element
//! /* coverage:region switch/ipc kind=entries args=1,2 prefix=set:sys: */
//! ```
//!
//! - `kind=cases` (the default): every `case` label of the first `switch`
//!   in the region, not those of switches nested in it. A label is an
//!   integer, a name from an `enum` or `#define` of the region's file, of
//!   the C headers in its folder or of the files given by `names=`, or a
//!   small expression of those (`+ - * | << >>` and parentheses). A GNU
//!   range `case A ... B:` handles every spec id from A to B.
//! - `kind=entries`: every element of the first initializer (`{ ... }`) in
//!   the region, or of the whole region when it has none (an X-macro list):
//!   an element is a `{ ... }` or a macro call `NAME(...)`, and its id is
//!   its field number `args=` (from 1, default 1; several separated by
//!   commas).
//! - `args.<NAME>=` gives the fields for elements that call macro `NAME`
//!   (an X-macro list of two macros, `X(get, set, ...)` and `G(get, ...)`).
//!   An element `LIST(X)` inside an array is a macro list with its own
//!   region and is skipped.
//! - `prefix=` is put before the number to make the spec id (`arm9:`,
//!   `fsp-srv:`); the number then matches a spec id with that prefix and
//!   the same value, in any base (`0x01` and `1` are the same). Several
//!   prefixes separated by commas: an interface that serves several
//!   services (`appletOE:ISelfController:,appletAE:ISelfController:`).
//! - A `.rs` region is read with syn: the arms of its first `match`.
//!
//! Entries that no dispatch table lists are counted from `coverage:` marks
//! next to their code instead. A mark id `*` means every entry of the
//! table (a guest that forwards every call to the host's own).

use std::collections::{BTreeMap, BTreeSet};

use crate::scan::{self, Region, Sources};

mod rust;

/// What the extractors found for one table.
#[derive(Clone, Debug, Default)]
pub struct Found {
    /// The spec id of each handled entry, with the file that handles it
    /// (relative to the root).
    pub ids: BTreeMap<String, String>,
    /// How the status is read, for the page.
    pub how: String,
    /// Handlers for ids no spec row has: (file and line, the id the
    /// handler would have, one per prefix).
    pub unknown: Vec<(String, Vec<String>)>,
}

/// The options of a region line.
struct Options<'a> {
    kind: &'a str,
    prefixes: Vec<&'a str>,
    args: Vec<usize>,
    /// `args.<macro>=`: the fields of elements that call that macro.
    macro_args: BTreeMap<&'a str, Vec<usize>>,
    /// `via=<guest>/<table>@<var>`: a case that sets `var` to a number is
    /// handled when that table's dispatch handles the number.
    via: Option<(&'a str, &'a str)>,
    /// `internal=`: labels that are relift's own numbers, not spec ids.
    internal: Vec<&'a str>,
    names: Vec<&'a str>,
}

fn options(region: &Region) -> Result<Options<'_>, String> {
    let mut o = Options {
        kind: "cases",
        prefixes: vec![""],
        args: vec![1],
        macro_args: BTreeMap::new(),
        via: None,
        internal: Vec::new(),
        names: Vec::new(),
    };
    for word in region.name.split_whitespace().skip(1) {
        let Some((k, v)) = word.split_once('=') else {
            return Err(format!(
                "{}:{}: region option {word:?} is not key=value",
                region.file,
                region.line - 1
            ));
        };
        match k {
            "kind" if v == "cases" || v == "entries" => o.kind = v,
            "prefix" => o.prefixes = v.split(',').collect(),
            _ if k == "args" || k.starts_with("args.") => {
                let list: Vec<usize> = v
                    .split(',')
                    .map(|n| n.parse::<usize>().ok().filter(|n| *n > 0))
                    .collect::<Option<Vec<_>>>()
                    .ok_or_else(|| {
                        format!(
                            "{}:{}: args={v} is not a list of field numbers",
                            region.file,
                            region.line - 1
                        )
                    })?;
                match k.strip_prefix("args.") {
                    Some(m) => {
                        o.macro_args.insert(m, list);
                    }
                    None => o.args = list,
                }
            }
            "names" => o.names.extend(v.split(',')),
            "internal" => o.internal.extend(v.split(',')),
            "via" => {
                o.via = Some(v.split_once('@').ok_or_else(|| {
                    format!(
                        "{}:{}: via={v} is not <guest>/<table>@<variable>",
                        region.file,
                        region.line - 1
                    )
                })?);
            }
            _ => {
                return Err(format!(
                    "{}:{}: unknown region option {word:?} (kind=cases|entries, prefix=, args=, names=)",
                    region.file,
                    region.line - 1
                ));
            }
        }
    }
    Ok(o)
}

/// The names a region's labels may use: enums and `#define`s of its file,
/// the C headers in its folder and the `names=` files.
fn names(sources: &Sources, region: &Region, extra: &[&str]) -> Result<Names, String> {
    let mut files = vec![region.file.clone()];
    let dir = region.file.rsplit_once('/').map_or("", |(d, _)| d);
    for f in &sources.list {
        if f.rsplit_once('/').map_or("", |(d, _)| d) == dir && f.ends_with(".h") {
            files.push(f.clone());
        }
    }
    files.extend(extra.iter().map(|s| (*s).to_string()));
    let mut n = Names::default();
    for f in files {
        let text = sources.need(&f)?;
        n.enums.extend(scan::c_enum_values(&text));
        n.defines.extend(scan::c_defines(&text));
    }
    Ok(n)
}

#[derive(Default)]
struct Names {
    enums: BTreeMap<String, i128>,
    defines: BTreeMap<String, String>,
}

impl Names {
    fn value(&self, expr: &str, depth: u32) -> Option<i128> {
        if depth > 16 {
            return None;
        }
        let mut p = Expr {
            toks: tokens(expr)?,
            at: 0,
            names: self,
            depth,
        };
        let v = p.or()?;
        (p.at == p.toks.len()).then_some(v)
    }
}

fn tokens(s: &str) -> Option<Vec<String>> {
    let mut out = Vec::new();
    let b: Vec<char> = s.chars().collect();
    let mut i = 0;
    while i < b.len() {
        let c = b[i];
        if c.is_whitespace() {
            i += 1;
        } else if c.is_ascii_alphanumeric() || c == '_' {
            let st = i;
            while i < b.len() && (b[i].is_ascii_alphanumeric() || b[i] == '_') {
                i += 1;
            }
            out.push(b[st..i].iter().collect());
        } else if (c == '<' || c == '>') && b.get(i + 1) == Some(&c) {
            out.push(format!("{c}{c}"));
            i += 2;
        } else if "+-*|()".contains(c) {
            out.push(c.to_string());
            i += 1;
        } else {
            return None;
        }
    }
    Some(out)
}

struct Expr<'a> {
    toks: Vec<String>,
    at: usize,
    names: &'a Names,
    depth: u32,
}

impl Expr<'_> {
    fn peek(&self) -> Option<&str> {
        self.toks.get(self.at).map(String::as_str)
    }
    fn or(&mut self) -> Option<i128> {
        let mut v = self.shift()?;
        while self.peek() == Some("|") {
            self.at += 1;
            v |= self.shift()?;
        }
        Some(v)
    }
    fn shift(&mut self) -> Option<i128> {
        let mut v = self.sum()?;
        loop {
            match self.peek() {
                Some("<<") => {
                    self.at += 1;
                    v = v.checked_shl(u32::try_from(self.sum()?).ok()?)?;
                }
                Some(">>") => {
                    self.at += 1;
                    v = v.checked_shr(u32::try_from(self.sum()?).ok()?)?;
                }
                _ => return Some(v),
            }
        }
    }
    fn sum(&mut self) -> Option<i128> {
        let mut v = self.product()?;
        loop {
            match self.peek() {
                Some("+") => {
                    self.at += 1;
                    v = v.checked_add(self.product()?)?;
                }
                Some("-") => {
                    self.at += 1;
                    v = v.checked_sub(self.product()?)?;
                }
                _ => return Some(v),
            }
        }
    }
    fn product(&mut self) -> Option<i128> {
        let mut v = self.atom()?;
        while self.peek() == Some("*") {
            self.at += 1;
            v = v.checked_mul(self.atom()?)?;
        }
        Some(v)
    }
    fn atom(&mut self) -> Option<i128> {
        let t = self.toks.get(self.at)?.clone();
        self.at += 1;
        match t.as_str() {
            "(" => {
                let v = self.or()?;
                (self.peek() == Some(")")).then(|| self.at += 1)?;
                Some(v)
            }
            "-" => self.atom().map(|v| -v),
            _ => scan::parse_int(&t)
                .or_else(|| self.names.enums.get(&t).copied())
                .or_else(|| {
                    let d = self.names.defines.get(&t)?;
                    self.names.value(d, self.depth + 1)
                }),
        }
    }
}

/// Spec ids by (prefix, value): every id of the table that is a prefix
/// and an integer.
pub struct SpecIds<'a> {
    by_value: BTreeMap<(&'a str, i128), &'a str>,
    all: BTreeSet<&'a str>,
}

impl<'a> SpecIds<'a> {
    pub fn new(ids: impl IntoIterator<Item = &'a str>) -> SpecIds<'a> {
        let mut by_value = BTreeMap::new();
        let mut all = BTreeSet::new();
        for id in ids {
            all.insert(id);
            // Try every split point after a ':' or '.' (and the whole id).
            let mut cuts = vec![0];
            cuts.extend(
                id.char_indices()
                    .filter(|(_, c)| *c == ':' || *c == '.')
                    .map(|(i, _)| i + 1),
            );
            for cut in cuts {
                if let Some(v) = scan::parse_int(&id[cut..]) {
                    by_value.entry((&id[..cut], v)).or_insert(id);
                }
            }
        }
        SpecIds { by_value, all }
    }

    /// The spec id with this prefix and value.
    pub fn get(&self, prefix: &str, value: i128) -> Option<&'a str> {
        self.by_value.get(&(prefix, value)).copied()
    }

    /// The spec ids with this prefix and a value in the range.
    pub fn range(&self, prefix: &str, lo: i128, hi: i128) -> Vec<&'a str> {
        self.by_value
            .iter()
            .filter(|((p, v), _)| *p == prefix && *v >= lo && *v <= hi)
            .map(|(_, id)| *id)
            .collect()
    }

    /// The spec id with exactly this text.
    pub fn named(&self, id: &str) -> Option<&'a str> {
        self.all.get(id).copied()
    }

    /// The spec ids with any of the prefixes and this value.
    pub fn get_any(&self, prefixes: &[&str], value: i128) -> Vec<&'a str> {
        prefixes.iter().filter_map(|p| self.get(p, value)).collect()
    }

    /// The spec ids with any of the prefixes and a value in the range.
    pub fn range_any(&self, prefixes: &[&str], lo: i128, hi: i128) -> Vec<&'a str> {
        prefixes
            .iter()
            .flat_map(|p| self.range(p, lo, hi))
            .collect()
    }

    pub fn contains(&self, id: &str) -> bool {
        self.all.contains(id)
    }
}

/// The case labels of the first switch in the text, not of nested ones,
/// with their lines.
fn top_switch_labels(text: &str) -> Vec<(String, usize, String)> {
    let code = scan::strip_c_comments(text);
    let b = code.as_bytes();
    let is_word = |i: usize, w: &str| {
        code[i..].starts_with(w)
            && (i == 0 || !(b[i - 1].is_ascii_alphanumeric() || b[i - 1] == b'_'))
            && b.get(i + w.len())
                .is_none_or(|c| !(c.is_ascii_alphanumeric() || *c == b'_'))
    };
    // The body of the first switch.
    let Some(sw) = (0..b.len()).find(|&i| is_word(i, "switch")) else {
        return Vec::new();
    };
    let Some(open) = code[sw..].find('{').map(|o| sw + o) else {
        return Vec::new();
    };
    let mut depth = 0i32;
    let mut i = open;
    // Ranges [start, end) of nested switch bodies to blank out.
    let mut keep = vec![true; b.len()];
    let mut end = b.len();
    while i < b.len() {
        match b[i] {
            b'{' => depth += 1,
            b'}' => {
                depth -= 1;
                if depth == 0 {
                    end = i;
                    break;
                }
            }
            _ if i > open && is_word(i, "switch") => {
                if let Some(o) = code[i..].find('{').map(|o| i + o) {
                    let mut d = 0i32;
                    let mut j = o;
                    while j < b.len() {
                        match b[j] {
                            b'{' => d += 1,
                            b'}' => {
                                d -= 1;
                                if d == 0 {
                                    break;
                                }
                            }
                            _ => {}
                        }
                        j += 1;
                    }
                    for k in keep.iter_mut().take(j.min(b.len() - 1) + 1).skip(i) {
                        *k = false;
                    }
                    i = j + 1;
                    continue;
                }
            }
            _ => {}
        }
        i += 1;
    }
    let body: String = code
        .char_indices()
        .map(|(k, c)| {
            if k <= open || k >= end || !keep[k] {
                if c == '\n' { '\n' } else { ' ' }
            } else {
                c
            }
        })
        .collect();
    // A label whose code only answers ENOSYS (or falls through to such
    // code) is a refusal, not a handler.
    let spans = scan::case_spans(&body);
    let stops: Vec<usize> = spans
        .iter()
        .map(|s| s.2)
        .chain(body.match_indices("default").map(|(i, _)| i))
        .collect();
    let mut out = Vec::new();
    let mut verdicts = vec![true; spans.len()];
    let mut bodies = vec![String::new(); spans.len()];
    for k in (0..spans.len()).rev() {
        let from = spans[k].3;
        let to = stops
            .iter()
            .copied()
            .filter(|&s| s >= from)
            .min()
            .unwrap_or(body.len());
        let code: String = body[from..to].split_whitespace().collect();
        bodies[k] = if code.is_empty() {
            bodies.get(k + 1).cloned().unwrap_or_default()
        } else {
            body[from..to].to_string()
        };
        verdicts[k] = if code.is_empty() {
            verdicts.get(k + 1).copied().unwrap_or(true)
        } else {
            !(code.starts_with("return-")
                && code.ends_with("ENOSYS;")
                && !code[7..code.len() - 7].contains(';'))
        };
    }
    for (k, (label, line, _, _)) in spans.into_iter().enumerate() {
        if verdicts[k] {
            out.push((label, line, std::mem::take(&mut bodies[k])));
        }
    }
    out
}

/// The top-level elements of an initializer or X-macro list: each `{...}`
/// or `NAME(...)`, as its fields split at top-level commas, with the line.
fn elements(text: &str) -> Vec<(Option<String>, Vec<String>, usize)> {
    let code = scan::strip_c_comments(text);
    let b = code.as_bytes();
    // Inside the first `{`, when there is one before any `NAME(` element.
    let first_brace = code.find('{');
    let first_call = (0..b.len()).find(|&i| {
        (b[i].is_ascii_alphabetic() || b[i] == b'_')
            && (i == 0 || !(b[i - 1].is_ascii_alphanumeric() || b[i - 1] == b'_'))
            && {
                let mut j = i;
                while j < b.len() && (b[j].is_ascii_alphanumeric() || b[j] == b'_') {
                    j += 1;
                }
                b.get(j) == Some(&b'(')
            }
    });
    let is_define = code.trim_start().starts_with('#');
    let (start, stop) = match (first_brace, first_call) {
        (Some(o), c) if !is_define && c.is_none_or(|c| o < c) => {
            let mut d = 0i32;
            let mut j = o;
            while j < b.len() {
                match b[j] {
                    b'{' => d += 1,
                    b'}' => {
                        d -= 1;
                        if d == 0 {
                            break;
                        }
                    }
                    _ => {}
                }
                j += 1;
            }
            (o + 1, j)
        }
        _ => (0, b.len()),
    };
    let mut out = Vec::new();
    let mut i = start;
    while i < stop {
        let c = b[i];
        let (name, close, from) = if c == b'{' {
            (None, b'}', i + 1)
        } else if (c.is_ascii_alphabetic() || c == b'_')
            && (i == 0 || !(b[i - 1].is_ascii_alphanumeric() || b[i - 1] == b'_'))
        {
            let mut j = i;
            while j < stop && (b[j].is_ascii_alphanumeric() || b[j] == b'_') {
                j += 1;
            }
            // Not a call, or the name of a function-like #define.
            if b.get(j) != Some(&b'(') || code[..i].trim_end().ends_with("define") {
                i = j;
                continue;
            }
            (Some(code[i..j].to_string()), b')', j + 1)
        } else {
            i += 1;
            continue;
        };
        let line = code[..i].matches('\n').count() + 1;
        let mut d = 1i32;
        let mut j = from;
        let mut fields = Vec::new();
        let mut field_start = from;
        while j < stop && d > 0 {
            match b[j] {
                b'{' | b'(' | b'[' => d += 1,
                b'}' | b')' | b']' => {
                    d -= 1;
                    if d == 0 && b[j] == close {
                        break;
                    }
                }
                b',' if d == 1 => {
                    fields.push(code[field_start..j].trim().to_string());
                    field_start = j + 1;
                }
                b'"' => {
                    j += 1;
                    while j < stop && b[j] != b'"' {
                        if b[j] == b'\\' {
                            j += 1;
                        }
                        j += 1;
                    }
                }
                _ => {}
            }
            j += 1;
        }
        fields.push(code[field_start..j.min(stop)].trim().to_string());
        out.push((name, fields, line));
        i = j + 1;
    }
    out
}

/// The names in the values assigned to `var` in C code (`var = NAME`).
fn assigned(code: &str, var: &str) -> Vec<String> {
    let code = scan::strip_c_comments(code);
    let b = code.as_bytes();
    let mut out = Vec::new();
    for (i, _) in code.match_indices(var) {
        if i > 0 && (b[i - 1].is_ascii_alphanumeric() || b[i - 1] == b'_') {
            continue;
        }
        let rest = code[i + var.len()..].trim_start();
        let Some(rest) = rest.strip_prefix('=') else {
            continue;
        };
        if rest.starts_with('=') {
            continue;
        }
        // Every name in the expression up to the `;` (a conditional
        // `nr == A ? NR_a : NR_b` names both targets).
        let expr = rest.split(';').next().unwrap_or("");
        out.extend(
            expr.split(|c: char| !(c.is_ascii_alphanumeric() || c == '_'))
                .filter(|w| w.starts_with(|c: char| c.is_ascii_alphabetic() || c == '_'))
                .map(str::to_string),
        );
    }
    out
}

/// Every number the case labels of a table's regions handle, spec id or
/// not.
fn via_values(sources: &Sources, table: &str) -> Result<BTreeSet<i128>, String> {
    let mut out = BTreeSet::new();
    let regions = sources.regions_of(table);
    if regions.is_empty() {
        return Err(format!("via={table}: no coverage:region of that table"));
    }
    for r in regions {
        let o = options(r)?;
        let names = names(sources, r, &o.names)?;
        for (label, line, _) in top_switch_labels(&r.body) {
            let v = names.value(&label, 0).ok_or_else(|| {
                format!(
                    "{}:{}: cannot read the value of {label:?}",
                    r.file,
                    r.line + line - 1
                )
            })?;
            out.insert(v);
        }
    }
    Ok(out)
}

/// Reads one region into `found`.
fn read_region(
    sources: &Sources,
    region: &Region,
    spec: &SpecIds<'_>,
    found: &mut Found,
) -> Result<(), String> {
    let o = options(region)?;
    if region.file.ends_with(".rs") {
        let text = sources.need(&region.file)?;
        for key in rust::match_keys(&text, region)? {
            let ids = match key {
                rust::Key::One(v, line) => {
                    let ids = spec.get_any(&o.prefixes, v);
                    if ids.is_empty() {
                        found.unknown.push((
                            format!("{}:{line}", region.file),
                            o.prefixes.iter().map(|p| format!("{p}{v}")).collect(),
                        ));
                    }
                    ids
                }
                rust::Key::Range(lo, hi, _) => spec.range_any(&o.prefixes, lo, hi),
                rust::Key::Unread(what, line) => {
                    return Err(format!(
                        "{}:{line}: cannot read the value of {what}",
                        region.file
                    ));
                }
            };
            for id in ids {
                found
                    .ids
                    .entry(id.to_string())
                    .or_insert_with(|| region.file.clone());
            }
        }
        return Ok(());
    }
    let names = names(sources, region, &o.names)?;
    let mut keys: Vec<(String, usize)> = Vec::new();
    match o.kind {
        "cases" => {
            let via = match o.via {
                Some((table, var)) => Some((var, via_values(sources, table)?)),
                None => None,
            };
            for (label, line, body) in top_switch_labels(&region.body) {
                if let Some((var, handled)) = &via {
                    // `var = NAME` in the body: handled when the table it
                    // is passed to handles NAME.
                    let targets = assigned(&body, var);
                    if !targets.is_empty()
                        && !targets
                            .iter()
                            .any(|t| names.value(t, 0).is_some_and(|v| handled.contains(&v)))
                    {
                        continue;
                    }
                }
                keys.push((label, line));
            }
        }
        _ => {
            for (name, fields, line) in elements(&region.body) {
                // `LIST(X, Y)` inside an array: a macro list with its own
                // region.
                let one_name = fields.iter().all(|f| {
                    !f.is_empty()
                        && f.chars().all(|c| c.is_ascii_alphanumeric() || c == '_')
                        && names.value(f, 0).is_none()
                });
                if one_name && name.is_some() {
                    continue;
                }
                let args = name
                    .as_deref()
                    .and_then(|n| o.macro_args.get(n))
                    .unwrap_or(&o.args);
                for a in args {
                    if let Some(f) = fields.get(a - 1) {
                        keys.push((f.clone(), line));
                    }
                }
            }
        }
    }
    if keys.is_empty() {
        return Err(format!(
            "{}:{}: coverage:region {} holds no {}",
            region.file,
            region.line - 1,
            region.name,
            if o.kind == "cases" {
                "case label"
            } else {
                "element"
            }
        ));
    }
    for (key, line) in keys {
        let at = format!("{}:{}", region.file, region.line + line - 1);
        let ids = if let Some(name) = key.strip_prefix('"').and_then(|k| k.strip_suffix('"')) {
            let ids: Vec<&str> = if o.prefixes.is_empty() {
                spec.named(name).into_iter().collect()
            } else {
                o.prefixes
                    .iter()
                    .filter_map(|p| spec.named(&format!("{p}{name}")))
                    .collect()
            };
            if ids.is_empty() && !o.internal.contains(&name) {
                found.unknown.push((
                    format!("{at} ({name})"),
                    o.prefixes.iter().map(|p| format!("{p}{name}")).collect(),
                ));
            }
            ids
        } else if let Some((lo, hi)) = key.split_once("...") {
            match (names.value(lo, 0), names.value(hi, 0)) {
                (Some(lo), Some(hi)) => spec.range_any(&o.prefixes, lo, hi),
                _ => return Err(format!("{at}: cannot read the range {key:?}")),
            }
        } else {
            let Some(v) = names.value(&key, 0) else {
                return Err(format!("{at}: cannot read the value of {key:?}"));
            };
            let ids = spec.get_any(&o.prefixes, v);
            if ids.is_empty() && !o.internal.contains(&key.as_str()) {
                found.unknown.push((
                    format!("{at} ({key})"),
                    o.prefixes.iter().map(|p| format!("{p}{v}")).collect(),
                ));
            }
            ids
        };
        for id in ids {
            found
                .ids
                .entry(id.to_string())
                .or_insert_with(|| region.file.clone());
        }
    }
    Ok(())
}

/// The handled ids of one guest table from its regions and its
/// table-specific extractor, or `None` when it has neither.
pub fn handlers(
    sources: &Sources,
    guest: &str,
    table: &str,
    spec: &SpecIds<'_>,
) -> Option<Result<Found, String>> {
    let key = format!("{guest}/{table}");
    let regions = sources.regions_of(&key);
    let extra = special(sources, &key, spec);
    if regions.is_empty() && extra.is_none() {
        return None;
    }
    let mut found = Found::default();
    let mut how: BTreeMap<String, usize> = BTreeMap::new();
    for r in regions {
        if let Err(e) = read_region(sources, r, spec, &mut found) {
            return Some(Err(e));
        }
        *how.entry(r.file.clone()).or_default() += 1;
    }
    let mut parts: Vec<String> = how
        .into_iter()
        .map(|(f, n)| {
            if n == 1 {
                format!("the dispatch table in `{f}`")
            } else {
                format!("{n} dispatch tables in `{f}`")
            }
        })
        .collect();
    if let Some(extra) = extra {
        match extra {
            Ok(x) => {
                parts.push(x.how);
                for (id, f) in x.ids {
                    found.ids.entry(id).or_insert(f);
                }
                found.unknown.extend(x.unknown);
            }
            Err(e) => return Some(Err(e)),
        }
    }
    found.how = parts.join(", ");
    Some(Ok(found))
}

/// Extractors for one table beyond its regions.
fn special(sources: &Sources, key: &str, spec: &SpecIds<'_>) -> Option<Result<Found, String>> {
    match key {
        "switch/ipc" => Some(switch_services(sources, spec)),
        _ => None,
    }
}

/// Every service the Switch runtime registers with sm (`service:*`): the
/// string of each `rl_ipc_register_service("name", ...)` call under
/// `runtime/guests/switch`.
fn switch_services(sources: &Sources, spec: &SpecIds<'_>) -> Result<Found, String> {
    let mut found = Found::default();
    let dir = "runtime/guests/switch";
    let mut n = 0;
    for f in sources.files_under(dir) {
        // Test programs register their own fake services.
        if !f.ends_with(".c") || f.contains("/tests/") {
            continue;
        }
        let code = scan::strip_c_comments(&sources.need(f)?);
        for (k, _) in code.match_indices("rl_ipc_register_service(\"") {
            let rest = &code[k + "rl_ipc_register_service(\"".len()..];
            let Some(end) = rest.find('"') else {
                continue;
            };
            let id = format!("{}:*", &rest[..end]);
            n += 1;
            if spec.contains(&id) {
                found.ids.entry(id).or_insert_with(|| f.to_string());
            } else {
                let line = code[..k].matches('\n').count() + 1;
                found.unknown.push((format!("{f}:{line}"), vec![id]));
            }
        }
    }
    if n == 0 {
        return Err(format!("{dir}: no rl_ipc_register_service call"));
    }
    found.how = format!("the services registered in `{dir}`");
    Ok(found)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::Path;

    #[test]
    fn labels_resolve_through_enums_defines_and_ranges() {
        let h = "enum { X64_read = 0, X64_write, X64_open };\n#define BASE 0x100\n";
        let c = "// coverage:region a/b\nswitch (nr) {\ncase X64_read: case X64_open: { switch (y) { case 77: break; } }\ncase BASE + 1: break;\ncase 5 ... 7: break;\ncase 9: break;\n}\n// coverage:end\n";
        let s = Sources::from_texts(Path::new("/r"), &[("g/x.h", h), ("g/x.c", c)]);
        let ids = ["0", "1", "2", "257", "5", "6", "8"];
        let spec = SpecIds::new(ids);
        let mut f = Found::default();
        read_region(&s, &s.regions[0], &spec, &mut f).unwrap();
        let got: Vec<&str> = f.ids.keys().map(String::as_str).collect();
        assert_eq!(got, ["0", "2", "257", "5", "6"]);
        assert_eq!(f.unknown.len(), 1, "{:?}", f.unknown);
        assert_eq!(f.unknown[0].1, ["9"]);
    }

    #[test]
    fn entries_read_initializers_and_x_lists() {
        let c = "/* coverage:region s/ipc kind=entries prefix=fsp-srv: */\nstatic const rl_ipc_cmd cmds[] = {\n    { 1, \"A\", a },\n    STUB(18, \"B\"),\n};\n/* coverage:end */\n/* coverage:region s/ipc kind=entries args=1,2 prefix=set:sys: */\n#define ITEMS(X) X(3, 4, 1, \"F\") \\\n    X(7, 8, 1, \"G\")\n/* coverage:end */\n";
        let s = Sources::from_texts(Path::new("/r"), &[("g/x.c", c)]);
        let spec = SpecIds::new([
            "fsp-srv:1",
            "fsp-srv:18",
            "set:sys:3",
            "set:sys:4",
            "set:sys:7",
            "set:sys:8",
        ]);
        let mut f = Found::default();
        for r in &s.regions {
            read_region(&s, r, &spec, &mut f).unwrap();
        }
        assert_eq!(f.ids.len(), 6, "{:?} {:?}", f.ids, f.unknown);
    }

    #[test]
    fn hex_and_decimal_ids_match() {
        let spec = SpecIds::new(["0x01", "arm9:0x04000000", "sm::0"]);
        assert_eq!(spec.get("", 1), Some("0x01"));
        assert_eq!(spec.get("arm9:", 0x0400_0000), Some("arm9:0x04000000"));
        assert_eq!(spec.get("sm::", 0), Some("sm::0"));
    }
}
