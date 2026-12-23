//! Reading relift's own source for the derived status: the files, the
//! `coverage:` marks and regions in them, and small C helpers (comments,
//! case labels, `#define`s, enums, integers) for the extractors.
//!
//! A mark is a comment line naming one table and the ids of its entries
//! that the code next to it handles:
//!
//! ```text
//! /* coverage: gb/modes ppu.mode0 ppu.mode1 */
//! // coverage: n64/registers 0x04400000
//! ```
//!
//! A `coverage-test:` mark, in a test, names the ids that test exercises; a
//! table with `# evidence: tests` reads code with no test as partial:
//!
//! ```text
//! // coverage-test: gc/modes gx.cmd.61
//! ```
//!
//! A region holds a dispatch table that an extractor parses, such as a C
//! `switch` whose case labels are syscall numbers:
//!
//! ```text
//! /* coverage:region linux/syscalls-x86_64 */
//! switch (nr) { case X64_read: ... }
//! /* coverage:end */
//! ```

use std::cell::RefCell;
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

/// The file kinds that marks and regions are read from.
const SOURCE_EXTENSIONS: [&str; 9] = ["c", "h", "cpp", "rs", "inc", "S", "sail", "py", "txt"];

/// Folders under the root that hold no relift code with marks: the docs,
/// build output and this crate itself (its docs and tests show marks as
/// examples).
const SKIP: [&str; 6] = [
    "docs",
    "target",
    "build",
    "artifacts",
    "node_modules",
    "core/coverage",
];

/// One `coverage:` mark: a table, the ids and where the mark is.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Mark {
    /// `<guest>/<table>`.
    pub table: String,
    pub ids: Vec<String>,
    /// The file, relative to the root, with `/` separators.
    pub file: String,
    /// The line, from 1.
    pub line: usize,
    /// A `coverage-test:` mark: a test that exercises the ids, not code
    /// that handles them.
    pub test: bool,
}

/// One `coverage:region` of a file: the lines between the region line and
/// the next `coverage:end`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Region {
    /// `<guest>/<table>`, then optional words after it (a sub-name).
    pub name: String,
    pub file: String,
    /// The line of the first body line, from 1.
    pub line: usize,
    pub body: String,
}

/// The repository's source, read once per run.
pub struct Sources {
    pub root: PathBuf,
    files: RefCell<BTreeMap<String, Option<String>>>,
    /// Every source file under the root, relative, sorted.
    pub list: Vec<String>,
    pub marks: Vec<Mark>,
    pub regions: Vec<Region>,
    /// Problems with marks and regions: an unclosed region, a mark with no
    /// ids.
    pub problems: Vec<String>,
}

fn walk(root: &Path, dir: &Path, out: &mut Vec<String>) {
    let Ok(rd) = std::fs::read_dir(dir) else {
        return;
    };
    let mut entries: Vec<PathBuf> = rd.filter_map(Result::ok).map(|e| e.path()).collect();
    entries.sort();
    for p in entries {
        let Ok(rel) = p.strip_prefix(root) else {
            continue;
        };
        let rel = rel.to_string_lossy().replace('\\', "/");
        let name = p
            .file_name()
            .map(|n| n.to_string_lossy().into_owned())
            .unwrap_or_default();
        let Ok(meta) = std::fs::symlink_metadata(&p) else {
            continue;
        };
        if meta.is_dir() {
            if name.starts_with('.')
                || SKIP.contains(&rel.as_str())
                || SKIP.contains(&name.as_str())
            {
                continue;
            }
            // A cargo target folder anywhere.
            if p.join("CACHEDIR.TAG").is_file() {
                continue;
            }
            walk(root, &p, out);
        } else if meta.is_file()
            && p.extension()
                .is_some_and(|x| SOURCE_EXTENSIONS.iter().any(|e| x == *e))
        {
            out.push(rel);
        }
    }
}

/// The text after `coverage:` (or `coverage:region`) on a comment line,
/// with comment syntax removed, or `None` when the line is no mark.
fn mark_text<'a>(line: &'a str, key: &str) -> Option<&'a str> {
    let t = line.trim();
    let t = t
        .strip_prefix("//!")
        .or_else(|| t.strip_prefix("///"))
        .or_else(|| t.strip_prefix("//"))
        .or_else(|| t.strip_prefix("/*"))
        .or_else(|| t.strip_prefix('*'))
        .or_else(|| t.strip_prefix('#'))?;
    let t = t.trim_start();
    let rest = t.strip_prefix(key)?;
    let rest = rest.trim_end();
    let rest = rest.strip_suffix("*/").unwrap_or(rest);
    Some(rest.trim())
}

/// Splits `<guest>/<table> ids...` and checks the first word's shape.
fn table_and_rest(text: &str) -> Option<(&str, &str)> {
    let (table, rest) = text.split_once(char::is_whitespace).unwrap_or((text, ""));
    let (g, t) = table.split_once('/')?;
    let ok = |s: &str| {
        !s.is_empty()
            && s.chars()
                .all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == '-' || c == '_')
    };
    (ok(g) && ok(t)).then_some((table, rest.trim()))
}

impl Sources {
    /// Lists and reads the source files under `root` for marks and regions.
    pub fn read(root: &Path) -> Sources {
        let mut list = Vec::new();
        walk(root, root, &mut list);
        let mut s = Sources {
            root: root.to_path_buf(),
            files: RefCell::new(BTreeMap::new()),
            list,
            marks: Vec::new(),
            regions: Vec::new(),
            problems: Vec::new(),
        };
        for rel in s.list.clone() {
            let Some(text) = s.text(&rel) else {
                continue;
            };
            if !text.contains("coverage:") && !text.contains("coverage-test:") {
                // Keep memory low: most files hold no mark.
                s.files.borrow_mut().remove(&rel);
                continue;
            }
            s.scan(&rel, &text);
        }
        s.read_sidecar();
        s
    }

    /// The marks kept in `docs/coverage/marks.tsv` (file, kind, table, ids)
    /// for code that carries no comments.
    fn read_sidecar(&mut self) {
        let path = "docs/coverage/marks.tsv";
        let Ok(text) = std::fs::read_to_string(self.root.join(path)) else {
            return;
        };
        for (i, row) in text.lines().enumerate() {
            if row.starts_with('#') || row.trim().is_empty() || row.starts_with("file\t") {
                continue;
            }
            let f: Vec<&str> = row.split('\t').collect();
            let [file, kind, table, ids] = f.as_slice() else {
                self.problems
                    .push(format!("{path}:{}: want file, kind, table, ids", i + 1));
                continue;
            };
            if !self.root.join(file).is_file() {
                self.problems
                    .push(format!("{path}:{}: {file} does not exist", i + 1));
                continue;
            }
            if *kind == "region" {
                self.sidecar_region(path, i + 1, file, table, ids);
                continue;
            }
            let ids: Vec<String> = ids.split_whitespace().map(str::to_string).collect();
            if ids.is_empty() || !matches!(*kind, "coverage" | "coverage-test") {
                self.problems
                    .push(format!("{path}:{}: bad kind or no ids", i + 1));
                continue;
            }
            self.marks.push(Mark {
                table: (*table).to_string(),
                ids,
                file: (*file).to_string(),
                line: i + 1,
                test: *kind == "coverage-test",
            });
        }
    }

    /// A region kept in `docs/coverage/marks.tsv`: the row's ids column is
    /// `anchor=<text>` and the region's options; the region is the text of
    /// the file after the first `<text>`.
    fn sidecar_region(&mut self, path: &str, row: usize, file: &str, table: &str, spec: &str) {
        let mut anchor = None;
        let mut options = Vec::new();
        for word in spec.split_whitespace() {
            match word.strip_prefix("anchor=") {
                Some(a) => anchor = Some(a),
                None => options.push(word),
            }
        }
        let Some(anchor) = anchor else {
            self.problems
                .push(format!("{path}:{row}: a region row wants anchor=<text>"));
            return;
        };
        let Some(text) = self.text(file) else {
            self.problems
                .push(format!("{path}:{row}: {file} cannot be read"));
            return;
        };
        let Some(at) = text.find(anchor) else {
            self.problems.push(format!(
                "{path}:{row}: {file} has no {anchor:?} to start the region"
            ));
            return;
        };
        let start = at + anchor.len();
        let name = std::iter::once(table)
            .chain(options.iter().copied())
            .collect::<Vec<_>>()
            .join(" ");
        self.regions.push(Region {
            name,
            file: file.to_string(),
            line: text[..start].matches('\n').count() + 1,
            body: text[start..].to_string(),
        });
    }

    /// A source made of the given files only (for tests).
    pub fn from_texts(root: &Path, files: &[(&str, &str)]) -> Sources {
        let mut s = Sources {
            root: root.to_path_buf(),
            files: RefCell::new(BTreeMap::new()),
            list: files.iter().map(|(p, _)| (*p).to_string()).collect(),
            marks: Vec::new(),
            regions: Vec::new(),
            problems: Vec::new(),
        };
        for (p, t) in files {
            s.files
                .borrow_mut()
                .insert((*p).to_string(), Some((*t).to_string()));
            s.scan(p, t);
        }
        s
    }

    fn scan(&mut self, rel: &str, text: &str) {
        let mut open: Option<(String, usize, String)> = None;
        for (i, line) in text.lines().enumerate() {
            let n = i + 1;
            if let Some(rest) = mark_text(line, "coverage:region") {
                if let Some((name, _, _)) = &open {
                    self.problems.push(format!(
                        "{rel}:{n}: coverage:region inside region {name}, which has no coverage:end"
                    ));
                }
                if table_and_rest(rest).is_none() {
                    self.problems.push(format!(
                        "{rel}:{n}: coverage:region {rest:?} does not name <guest>/<table>"
                    ));
                }
                open = Some((rest.to_string(), n + 1, String::new()));
                continue;
            }
            if mark_text(line, "coverage:end").is_some_and(str::is_empty) {
                match open.take() {
                    Some((name, start, body)) => self.regions.push(Region {
                        name,
                        file: rel.to_string(),
                        line: start,
                        body,
                    }),
                    None => self
                        .problems
                        .push(format!("{rel}:{n}: coverage:end with no coverage:region")),
                }
                continue;
            }
            let kind = ["coverage:", "coverage-test:"]
                .into_iter()
                .find_map(|k| mark_text(line, k).map(|r| (k, r)));
            if let Some((key, rest)) = kind
                && let Some((table, ids)) = table_and_rest(rest)
            {
                let ids: Vec<String> = ids.split_whitespace().map(str::to_string).collect();
                if ids.is_empty() {
                    self.problems
                        .push(format!("{rel}:{n}: {key} mark for {table} names no id"));
                }
                self.marks.push(Mark {
                    table: table.to_string(),
                    ids,
                    file: rel.to_string(),
                    line: n,
                    test: key == "coverage-test:",
                });
            }
            if let Some((_, _, body)) = &mut open {
                body.push_str(line);
                body.push('\n');
            }
        }
        if let Some((name, start, _)) = open {
            self.problems.push(format!(
                "{rel}:{}: coverage:region {name} has no coverage:end",
                start - 1
            ));
        }
    }

    /// The text of a file relative to the root, read once.
    pub fn text(&self, rel: &str) -> Option<String> {
        if let Some(t) = self.files.borrow().get(rel) {
            return t.clone();
        }
        let t = std::fs::read_to_string(self.root.join(rel)).ok();
        self.files.borrow_mut().insert(rel.to_string(), t.clone());
        t
    }

    /// Like [`Sources::text`], an error naming the file when it is missing.
    pub fn need(&self, rel: &str) -> Result<String, String> {
        self.text(rel)
            .ok_or_else(|| format!("{rel}: not a readable file (the extractor reads it)"))
    }

    /// The source files under a folder (relative to the root), sorted.
    pub fn files_under(&self, dir: &str) -> Vec<&str> {
        let prefix = format!("{}/", dir.trim_end_matches('/'));
        self.list
            .iter()
            .filter(|f| f.starts_with(&prefix))
            .map(String::as_str)
            .collect()
    }

    /// The regions whose name is `table` or starts with `table` and a space.
    pub fn regions_of(&self, table: &str) -> Vec<&Region> {
        self.regions
            .iter()
            .filter(|r| {
                r.name == table
                    || r.name
                        .strip_prefix(table)
                        .is_some_and(|rest| rest.starts_with(char::is_whitespace))
            })
            .collect()
    }

    /// The one region with this exact name, or an error.
    pub fn region(&self, name: &str) -> Result<&Region, String> {
        let found: Vec<&Region> = self.regions.iter().filter(|r| r.name == name).collect();
        match found.as_slice() {
            [r] => Ok(r),
            [] => Err(format!("no coverage:region {name} in the source")),
            more => Err(format!(
                "coverage:region {name} appears {} times ({})",
                more.len(),
                more.iter()
                    .map(|r| format!("{}:{}", r.file, r.line))
                    .collect::<Vec<_>>()
                    .join(", ")
            )),
        }
    }
}

/// C text with `/* */` and `//` comments replaced by spaces (newlines kept,
/// so line numbers hold). String and character literals are kept as is.
pub fn strip_c_comments(text: &str) -> String {
    let b = text.as_bytes();
    let mut out = Vec::with_capacity(b.len());
    let mut i = 0;
    while i < b.len() {
        match b[i] {
            b'/' if b.get(i + 1) == Some(&b'*') => {
                i += 2;
                out.extend_from_slice(b"  ");
                while i < b.len() && !(b[i] == b'*' && b.get(i + 1) == Some(&b'/')) {
                    out.push(if b[i] == b'\n' { b'\n' } else { b' ' });
                    i += 1;
                }
                if i < b.len() {
                    out.extend_from_slice(b"  ");
                    i += 2;
                }
            }
            b'/' if b.get(i + 1) == Some(&b'/') => {
                while i < b.len() && b[i] != b'\n' {
                    out.push(b' ');
                    i += 1;
                }
            }
            q @ (b'"' | b'\'') => {
                out.push(q);
                i += 1;
                while i < b.len() && b[i] != q && b[i] != b'\n' {
                    if b[i] == b'\\' && i + 1 < b.len() {
                        out.push(b[i]);
                        i += 1;
                    }
                    out.push(b[i]);
                    i += 1;
                }
                if i < b.len() && b[i] == q {
                    out.push(q);
                    i += 1;
                }
            }
            c => {
                out.push(c);
                i += 1;
            }
        }
    }
    String::from_utf8_lossy(&out).into_owned()
}

/// The label of every `case <label>:` in C text (comments stripped first),
/// with its line (from 1, counted in `text`). A GNU range `case A ... B:`
/// is one label `A ... B`.
pub fn case_labels(text: &str) -> Vec<(String, usize)> {
    case_spans(text)
        .into_iter()
        .map(|(l, line, _, _)| (l, line))
        .collect()
}

/// Like [`case_labels`], with the byte offset of each `case` and of the end
/// of its `:` in the comment-stripped text.
pub fn case_spans(text: &str) -> Vec<(String, usize, usize, usize)> {
    let code = strip_c_comments(text);
    let b = code.as_bytes();
    let mut out = Vec::new();
    let mut i = 0;
    while let Some(off) = code[i..].find("case") {
        let at = i + off;
        i = at + 4;
        let before_ok = at == 0 || !(b[at - 1].is_ascii_alphanumeric() || b[at - 1] == b'_');
        let after_ok = b
            .get(at + 4)
            .is_some_and(|c| !(c.is_ascii_alphanumeric() || *c == b'_'));
        if !before_ok || !after_ok {
            continue;
        }
        // The label runs to the first ':' that is not part of '::' and is not
        // inside a character literal.
        let mut j = at + 4;
        let mut in_char = false;
        while j < b.len() {
            match b[j] {
                b'\'' => in_char = !in_char,
                b':' if !in_char => {
                    if b.get(j + 1) == Some(&b':') {
                        j += 2;
                        continue;
                    }
                    break;
                }
                b';' | b'{' | b'}' if !in_char => break,
                _ => {}
            }
            j += 1;
        }
        if j >= b.len() || b[j] != b':' {
            continue;
        }
        let label = code[at + 4..j]
            .split_whitespace()
            .collect::<Vec<_>>()
            .join(" ");
        let line = code[..at].matches('\n').count() + 1;
        out.push((label, line, at, j + 1));
        i = j + 1;
    }
    out
}

/// Every `#define NAME value` of C text (object-like only; the value as
/// written, comments stripped, whitespace collapsed).
pub fn c_defines(text: &str) -> BTreeMap<String, String> {
    let code = strip_c_comments(text);
    let mut out = BTreeMap::new();
    let mut lines = code.lines();
    while let Some(line) = lines.next() {
        let t = line.trim_start();
        let Some(rest) = t.strip_prefix('#') else {
            continue;
        };
        let Some(rest) = rest.trim_start().strip_prefix("define") else {
            continue;
        };
        let mut full = rest.to_string();
        while full.ends_with('\\') {
            full.pop();
            match lines.next() {
                Some(l) => full.push_str(l),
                None => break,
            }
        }
        let full = full.trim();
        let name_end = full
            .find(|c: char| !(c.is_ascii_alphanumeric() || c == '_'))
            .unwrap_or(full.len());
        if name_end == 0 || full[name_end..].starts_with('(') {
            continue;
        }
        let value = full[name_end..]
            .split_whitespace()
            .collect::<Vec<_>>()
            .join(" ");
        out.insert(full[..name_end].to_string(), value);
    }
    out
}

/// The members of every C `enum { ... }` in the text with their values:
/// an explicit integer value or one more than the member before.
/// Members whose value is not an integer literal or a member before are
/// left out, and so are the ones after them up to the next explicit value.
pub fn c_enum_values(text: &str) -> BTreeMap<String, i128> {
    let code = strip_c_comments(text);
    let mut out = BTreeMap::new();
    let mut i = 0;
    while let Some(off) = code[i..].find("enum") {
        let at = i + off;
        i = at + 4;
        let b = code.as_bytes();
        if at > 0 && (b[at - 1].is_ascii_alphanumeric() || b[at - 1] == b'_') {
            continue;
        }
        let Some(open) = code[at..].find(['{', ';']) else {
            break;
        };
        if b[at + open] != b'{' {
            continue;
        }
        let start = at + open + 1;
        let Some(close) = code[start..].find('}') else {
            break;
        };
        let body = &code[start..start + close];
        let mut next: Option<i128> = Some(0);
        for item in body.split(',') {
            let item = item.trim();
            if item.is_empty() {
                continue;
            }
            let (name, value) = match item.split_once('=') {
                Some((n, v)) => {
                    let v = v.trim();
                    (n.trim(), parse_int(v).or_else(|| out.get(v).copied()))
                }
                None => (item, next),
            };
            if !name.chars().all(|c| c.is_ascii_alphanumeric() || c == '_') {
                next = None;
                continue;
            }
            if let Some(v) = value {
                out.insert(name.to_string(), v);
                next = Some(v + 1);
            } else {
                next = None;
            }
        }
        i = start + close;
    }
    out
}

/// A C or Rust integer literal: decimal, `0x`, `0b` or `0o` (C octal with
/// a leading 0 too), with `_` separators, an integer suffix (`u`, `UL`,
/// `u32`) and an optional sign and parentheses. `None` for anything else.
pub fn parse_int(text: &str) -> Option<i128> {
    let mut t = text.trim();
    while let Some(inner) = t.strip_prefix('(').and_then(|x| x.strip_suffix(')')) {
        t = inner.trim();
    }
    let (neg, t) = match t.strip_prefix('-') {
        Some(r) => (true, r.trim()),
        None => (false, t),
    };
    let t = t.replace('_', "");
    let lower = t.to_ascii_lowercase();
    let (radix, digits) = if let Some(h) = lower.strip_prefix("0x") {
        (16, h.to_string())
    } else if let Some(b) = lower.strip_prefix("0b") {
        (2, b.to_string())
    } else if let Some(o) = lower.strip_prefix("0o") {
        (8, o.to_string())
    } else if lower.len() > 1 && lower.starts_with('0') && lower.chars().all(|c| c.is_ascii_digit())
    {
        (8, lower[1..].to_string())
    } else {
        (10, lower.clone())
    };
    let end = digits
        .find(|c: char| !c.is_digit(radix))
        .unwrap_or(digits.len());
    let (num, suffix) = digits.split_at(end);
    let suffix_ok = suffix.is_empty()
        || suffix.chars().all(|c| matches!(c, 'u' | 'l'))
        || matches!(
            suffix,
            "u8" | "u16"
                | "u32"
                | "u64"
                | "u128"
                | "usize"
                | "i8"
                | "i16"
                | "i32"
                | "i64"
                | "i128"
                | "isize"
        );
    if num.is_empty() || !suffix_ok {
        return None;
    }
    let v = i128::from_str_radix(num, radix).ok()?;
    Some(if neg { -v } else { v })
}

/// Parses a Rust file with syn, an error naming the file when it does not
/// parse.
pub fn rust_file(sources: &Sources, rel: &str) -> Result<syn::File, String> {
    let text = sources.need(rel)?;
    syn::parse_file(&text).map_err(|e| format!("{rel}: does not parse as Rust: {e}"))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn marks_and_regions_are_found() {
        let src = "int a;\n/* coverage: gb/modes ppu.mode0 ppu.mode1 */\n// coverage:region linux/syscalls-x86_64\nswitch (n) {\ncase 1: case X64_read:\n}\n// coverage:end\n# coverage: sms/modes vdp.mode4\n";
        let s = Sources::from_texts(Path::new("/r"), &[("a.c", src)]);
        assert!(s.problems.is_empty(), "{:?}", s.problems);
        assert_eq!(s.marks.len(), 2);
        assert_eq!(s.marks[0].table, "gb/modes");
        assert_eq!(s.marks[0].ids, ["ppu.mode0", "ppu.mode1"]);
        assert_eq!(s.marks[0].line, 2);
        assert_eq!(s.marks[1].ids, ["vdp.mode4"]);
        let r = s.region("linux/syscalls-x86_64").unwrap();
        assert_eq!(r.line, 4);
        let labels: Vec<String> = case_labels(&r.body).into_iter().map(|(l, _)| l).collect();
        assert_eq!(labels, ["1", "X64_read"]);
    }

    #[test]
    fn an_unclosed_region_is_a_problem() {
        let s = Sources::from_texts(Path::new("/r"), &[("a.c", "// coverage:region a/b\n")]);
        assert_eq!(s.problems.len(), 1);
    }

    #[test]
    fn prose_that_says_coverage_is_no_mark() {
        let s = Sources::from_texts(
            Path::new("/r"),
            &[("a.rs", "// coverage: see the docs\n// code coverage: 80%\n")],
        );
        assert!(s.marks.is_empty());
    }

    #[test]
    fn case_labels_skip_comments_and_char_colons() {
        let t = "case 'a': x; /* case 9: */ case Foo::Bar: y; case 3 ... 5: z;\n// case 7:\n";
        let l: Vec<String> = case_labels(t).into_iter().map(|(l, _)| l).collect();
        assert_eq!(l, ["'a'", "Foo::Bar", "3 ... 5"]);
    }

    #[test]
    fn defines_enums_and_integers() {
        let d = c_defines("#define A 0x10u /* x */\n#define F(x) x\n#define B \\\n 2\n");
        assert_eq!(d.get("A").map(String::as_str), Some("0x10u"));
        assert_eq!(d.get("B").map(String::as_str), Some("2"));
        assert!(!d.contains_key("F"));
        let e = c_enum_values("enum { X = 3, Y, Z = 0x10, W };");
        assert_eq!(e.get("Y"), Some(&4));
        assert_eq!(e.get("W"), Some(&17));
        assert_eq!(parse_int("0x1Fu"), Some(31));
        assert_eq!(parse_int("(-12)"), Some(-12));
        assert_eq!(parse_int("0x8000_0000u32"), Some(0x8000_0000));
        assert_eq!(parse_int("010"), Some(8));
        assert_eq!(parse_int("abc"), None);
    }
}
