//! The hooks of a bundled mod's C source (`source` in `[[mods.bundled]]`,
//! `relift/mod.h`): found by scanning the text for `RL_HOOK(<module>,
//! <offset>, <bindings>...)`, `RL_HOOK_ENTRY(...)` and `RL_HOOK_RETURN(...)`,
//! each followed by its body. The scan skips comments, string and character
//! literals and preprocessor lines, so a hook in a comment or a `#define`
//! is not one. The C the build compiles is the source with the bindings'
//! declarations added right after each body's `{`, on the same line, so the
//! compiler's lines are the file's.

use std::fmt::Write as _;

use super::cpus::HookCpu;

/// Where a hook runs.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Kind {
    /// Before the instruction at the offset (`RL_HOOK`).
    At,
    /// Before the first instruction of the function at the offset
    /// (`RL_HOOK_ENTRY`); the body may return from the function.
    Entry,
    /// Before each return of the function at the offset (`RL_HOOK_RETURN`).
    Return,
}

impl Kind {
    /// The macro.
    pub fn macro_name(self) -> &'static str {
        match self {
            Kind::At => "RL_HOOK",
            Kind::Entry => "RL_HOOK_ENTRY",
            Kind::Return => "RL_HOOK_RETURN",
        }
    }

    /// The word `relift/mod.h` puts in the C name.
    fn c(self) -> &'static str {
        match self {
            Kind::At => "at",
            Kind::Entry => "entry",
            Kind::Return => "return",
        }
    }
}

/// One hook of a source.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Hook {
    /// Where it runs.
    pub kind: Kind,
    /// The module name, as in `[[game.module]]`.
    pub module: String,
    /// The offset in the module.
    pub offset: u64,
    /// The offset as written, which the C name holds.
    pub offset_text: String,
    /// The 1-based line of the macro.
    pub line: usize,
}

impl Hook {
    /// The C function `relift/mod.h` makes of it in the source of mod
    /// `mod_index` (`RL_MOD_ID`).
    pub fn symbol(&self, mod_index: usize) -> String {
        format!(
            "rl_hook_{mod_index}_{}_{}_{}",
            self.kind.c(),
            self.module,
            self.offset_text
        )
    }
}

/// One `RL_ADDR(<module>, <offset>)` of a source: a guest address the
/// build resolves from the module's load address.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Addr {
    /// The module name, as in `[[game.module]]`.
    pub module: String,
    /// The offset in the module.
    pub offset: u64,
    /// The 1-based line of the macro.
    pub line: usize,
}

/// A scanned source: its hooks and the C to compile.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Scanned {
    /// The hooks, in the file's order.
    pub hooks: Vec<Hook>,
    /// The `RL_ADDR` uses, in the file's order.
    pub addrs: Vec<Addr>,
    /// The source with each body's bindings added.
    pub c: String,
}

/// The registers a binding may name: A64's.
pub fn a64_register(name: &str) -> bool {
    let num = |s: &str, max: u32| {
        !s.is_empty()
            && (s == "0" || !s.starts_with('0'))
            && s.parse::<u32>().is_ok_and(|n| n <= max)
    };
    match name.split_at_checked(1) {
        _ if name == "sp" => true,
        Some(("x" | "w", n)) => num(n, 30),
        Some(("s" | "d", n)) => num(n, 31),
        _ => false,
    }
}

fn ident(s: &str) -> bool {
    let mut c = s.chars();
    c.next()
        .is_some_and(|f| f == '_' || f.is_ascii_alphabetic())
        && c.all(|x| x == '_' || x.is_ascii_alphanumeric())
}

fn offset(s: &str) -> Option<u64> {
    match s.strip_prefix("0x").or_else(|| s.strip_prefix("0X")) {
        Some(h) if !h.is_empty() && h.bytes().all(|b| b.is_ascii_hexdigit()) => {
            u64::from_str_radix(h, 16).ok()
        }
        Some(_) => None,
        None if !s.is_empty() && s.bytes().all(|b| b.is_ascii_digit()) => s.parse().ok(),
        None => None,
    }
}

/// The end of the comment, literal or preprocessor line that starts at
/// `i`, or `None` when none does. `line_start` says whether only blanks
/// come before `i` on its line.
fn skip(b: &[u8], i: usize, line_start: bool) -> Option<usize> {
    match b[i] {
        b'/' if b.get(i + 1) == Some(&b'/') => {
            let mut j = i;
            while j < b.len() && b[j] != b'\n' {
                j += 1;
            }
            Some(j)
        }
        b'/' if b.get(i + 1) == Some(&b'*') => {
            let mut j = i + 2;
            while j + 1 < b.len() && !(b[j] == b'*' && b[j + 1] == b'/') {
                j += 1;
            }
            Some((j + 2).min(b.len()))
        }
        q @ (b'"' | b'\'') => {
            let mut j = i + 1;
            while j < b.len() && b[j] != q && b[j] != b'\n' {
                j += if b[j] == b'\\' { 2 } else { 1 };
            }
            Some((j + 1).min(b.len()))
        }
        b'#' if line_start => {
            let mut j = i;
            while j < b.len() && b[j] != b'\n' {
                j += if b[j] == b'\\' { 2 } else { 1 };
            }
            Some(j.min(b.len()))
        }
        _ => None,
    }
}

/// The code of `b[from..]` up to its matching close of `open` at depth 0:
/// the index of the close, the code with comments as blanks, and the
/// identifiers seen.
fn balanced(b: &[u8], from: usize, open: u8, close: u8) -> Option<(usize, String, Vec<String>)> {
    let (mut depth, mut i) = (1usize, from);
    let mut text = String::new();
    let mut words = Vec::new();
    let mut line_start = false;
    while i < b.len() {
        if let Some(e) = skip(b, i, line_start) {
            if b[i] == b'"' || b[i] == b'\'' {
                text.push_str(&String::from_utf8_lossy(&b[i..e]));
            } else {
                text.push(' ');
            }
            i = e;
            continue;
        }
        let c = b[i];
        if c == b'\n' {
            line_start = true;
            text.push(' ');
            i += 1;
            continue;
        }
        if !c.is_ascii_whitespace() {
            line_start = false;
        }
        if c == b'_' || c.is_ascii_alphabetic() {
            let s = i;
            while i < b.len() && (b[i] == b'_' || b[i].is_ascii_alphanumeric()) {
                i += 1;
            }
            let w = String::from_utf8_lossy(&b[s..i]).into_owned();
            text.push_str(&w);
            words.push(w);
            continue;
        }
        if c == open {
            depth += 1;
        } else if c == close {
            depth -= 1;
            if depth == 0 {
                return Some((i, text, words));
            }
        }
        text.push(c as char);
        i += 1;
    }
    None
}

/// `s` split at its commas outside parentheses, trimmed.
fn split(s: &str) -> Vec<String> {
    let mut out = Vec::new();
    let (mut depth, mut cur) = (0i32, String::new());
    for c in s.chars() {
        match c {
            '(' | '[' | '{' => depth += 1,
            ')' | ']' | '}' => depth -= 1,
            ',' if depth == 0 => {
                out.push(cur.trim().to_string());
                cur.clear();
                continue;
            }
            _ => {}
        }
        cur.push(c);
    }
    out.push(cur.trim().to_string());
    out
}

/// Checks one binding of a hook of kind `kind`; returns its name.
fn binding(b: &str, kind: Kind, cpu: &HookCpu) -> Result<String, String> {
    let open = b
        .find('(')
        .filter(|_| b.ends_with(')'))
        .ok_or_else(|| format!("{b:?} is not a binding (RL_REG, RL_ARG, RL_FARG or RL_RET)"))?;
    let (mac, inner) = (b[..open].trim(), &b[open + 1..b.len() - 1]);
    let parts = split(inner);
    let want = if mac == "RL_RET" { 2 } else { 3 };
    if !matches!(mac, "RL_REG" | "RL_ARG" | "RL_FARG" | "RL_RET") {
        return Err(format!(
            "{b:?} is not a binding (RL_REG, RL_ARG, RL_FARG or RL_RET)"
        ));
    }
    if parts.len() != want || parts.iter().any(String::is_empty) {
        return Err(format!(
            "{mac} takes {}",
            if want == 2 {
                "(type, name)"
            } else if mac == "RL_REG" {
                "(register, type, name)"
            } else {
                "(index, type, name)"
            }
        ));
    }
    let name = parts[want - 1].clone();
    if !ident(&name) {
        return Err(format!("{mac}: {name:?} is not a C identifier"));
    }
    match mac {
        "RL_REG" if !(cpu.is_reg)(&parts[0]) => Err(format!(
            "RL_REG: {:?} is not a register of {}",
            parts[0], cpu.label
        )),
        "RL_ARG" | "RL_FARG" if kind != Kind::Entry => Err(format!(
            "{mac} binds an argument, which only RL_HOOK_ENTRY has"
        )),
        "RL_ARG" | "RL_FARG" | "RL_RET" if !cpu.ret => Err(format!(
            "{mac}: {} code has no calling convention; bind registers by name with RL_REG",
            cpu.label
        )),
        "RL_ARG" | "RL_FARG" => {
            let n = if mac == "RL_ARG" { cpu.args } else { cpu.fargs };
            match parts[0].parse::<u32>() {
                Ok(i) if i < n => Ok(name),
                _ if n == 0 => Err(format!(
                    "{mac}: {} passes no floating-point arguments in registers",
                    cpu.label
                )),
                _ => Err(format!(
                    "{mac}: the index is 0 to {} (arguments in registers)",
                    n - 1
                )),
            }
        }
        "RL_RET" if kind != Kind::Return => {
            Err("RL_RET binds the result, which only RL_HOOK_RETURN has".to_string())
        }
        _ => Ok(name),
    }
}

/// The `RL_ADDR(<module>, <offset>)` uses of `src`, outside comments,
/// literals and preprocessor lines, or one `file:line:` message per
/// malformed one.
fn addrs(file: &str, src: &str) -> Result<Vec<Addr>, Vec<String>> {
    let b = src.as_bytes();
    let (mut out, mut errors) = (Vec::new(), Vec::new());
    let (mut i, mut line_start) = (0, true);
    while i < b.len() {
        if let Some(e) = skip(b, i, line_start) {
            i = e;
            continue;
        }
        let c = b[i];
        if c == b'\n' {
            line_start = true;
            i += 1;
            continue;
        }
        if !c.is_ascii_whitespace() {
            line_start = false;
        }
        if !(c == b'_' || c.is_ascii_alphabetic()) {
            i += 1;
            continue;
        }
        let s = i;
        while i < b.len() && (b[i] == b'_' || b[i].is_ascii_alphanumeric()) {
            i += 1;
        }
        if &src[s..i] != "RL_ADDR" {
            continue;
        }
        let line = 1 + b[..s].iter().filter(|&&c| c == b'\n').count();
        let mut j = i;
        while j < b.len() && b[j].is_ascii_whitespace() {
            j += 1;
        }
        let args = (b.get(j) == Some(&b'('))
            .then(|| balanced(b, j + 1, b'(', b')'))
            .flatten();
        let Some((close, args, _)) = args else {
            errors.push(format!("{file}:{line}: RL_ADDR needs (module, offset)"));
            continue;
        };
        i = close + 1;
        let args = split(&args);
        match (args.first(), args.get(1).and_then(|o| offset(o))) {
            (Some(m), Some(off)) if args.len() == 2 && ident(m) => out.push(Addr {
                module: m.clone(),
                offset: off,
                line,
            }),
            _ => errors.push(format!(
                "{file}:{line}: RL_ADDR takes (module, offset): a module name like main and a hex (0x...) or decimal number"
            )),
        }
    }
    if errors.is_empty() {
        Ok(out)
    } else {
        Err(errors)
    }
}

/// Scans the source `src` (named `file` in messages) for its hooks and
/// their `RL_ADDR` uses, and adds each body's bindings, checked against
/// the registers and calling convention of `cpu`.
///
/// # Errors
///
/// One message per problem, each `file:line: ...`: a malformed hook (a
/// module that is not an identifier, an offset that is not a hex or decimal
/// number, a bad binding, no body), two hooks of one kind at one offset,
/// `rl_return` outside `RL_HOOK_ENTRY`, or a malformed `RL_ADDR`.
pub fn scan(file: &str, src: &str, cpu: &HookCpu) -> Result<Scanned, String> {
    let b = src.as_bytes();
    let mut hooks: Vec<Hook> = Vec::new();
    let (addrs, mut errors) = match addrs(file, src) {
        Ok(a) => (a, Vec::new()),
        Err(e) => (Vec::new(), e),
    };
    let mut inserts: Vec<(usize, String)> = Vec::new();
    let (mut i, mut line_start) = (0, true);
    let line_of = |at: usize| 1 + b[..at].iter().filter(|&&c| c == b'\n').count();
    while i < b.len() {
        if let Some(e) = skip(b, i, line_start) {
            i = e;
            continue;
        }
        let c = b[i];
        if c == b'\n' {
            line_start = true;
            i += 1;
            continue;
        }
        if !c.is_ascii_whitespace() {
            line_start = false;
        }
        if !(c == b'_' || c.is_ascii_alphabetic()) {
            i += 1;
            continue;
        }
        let s = i;
        while i < b.len() && (b[i] == b'_' || b[i].is_ascii_alphanumeric()) {
            i += 1;
        }
        let kind = match &src[s..i] {
            "RL_HOOK" => Kind::At,
            "RL_HOOK_ENTRY" => Kind::Entry,
            "RL_HOOK_RETURN" => Kind::Return,
            _ => continue,
        };
        let line = line_of(s);
        let mac = kind.macro_name();
        let mut fail = |m: String| errors.push(format!("{file}:{line}: {m}"));
        let next = |mut j: usize| {
            while j < b.len() {
                match skip(b, j, false) {
                    Some(e) if b[j] == b'/' => j = e,
                    _ if b[j].is_ascii_whitespace() => j += 1,
                    _ => break,
                }
            }
            j
        };
        let j = next(i);
        if b.get(j) != Some(&b'(') {
            fail(format!("{mac} needs (module, offset, ...) and a body"));
            continue;
        }
        let Some((close, args, _)) = balanced(b, j + 1, b'(', b')') else {
            fail(format!("{mac}( has no closing )"));
            break;
        };
        i = close + 1;
        let args = split(&args);
        let k = next(i);
        if b.get(k) != Some(&b'{') {
            fail(format!("{mac}(...) is followed by its body, {{ ... }}"));
            continue;
        }
        let Some((end, _, words)) = balanced(b, k + 1, b'{', b'}') else {
            fail(format!("the body of {mac} has no closing }}"));
            break;
        };
        i = end + 1;
        if args.len() < 2 {
            fail(format!("{mac} needs (module, offset, ...)"));
            continue;
        }
        if !ident(&args[0]) {
            fail(format!(
                "{mac}: the module {:?} is not a name like main",
                args[0]
            ));
            continue;
        }
        let Some(off) = offset(&args[1]) else {
            fail(format!(
                "{mac}: the offset {:?} is not a hex (0x...) or decimal number",
                args[1]
            ));
            continue;
        };
        let mut names: Vec<String> = Vec::new();
        let mut bad = false;
        for a in &args[2..] {
            match binding(a, kind, cpu) {
                Ok(n) if names.contains(&n) => {
                    fail(format!("{mac}: two bindings are named {n}"));
                    bad = true;
                }
                Ok(n) => names.push(n),
                Err(e) => {
                    fail(format!("{mac}: {e}"));
                    bad = true;
                }
            }
        }
        if kind != Kind::Entry
            && let Some(w) = words.iter().find(|w| w.starts_with("rl_return"))
        {
            fail(format!(
                "{w} returns from the function, which only RL_HOOK_ENTRY may do"
            ));
            bad = true;
        }
        if let Some(h) = hooks
            .iter()
            .find(|h| h.kind == kind && h.module == args[0] && h.offset == off)
        {
            fail(format!(
                "a second {mac} at {}+{off:#x} (the first is on line {}); put both in one body",
                args[0], h.line
            ));
            bad = true;
        }
        if bad {
            continue;
        }
        let mut ins = format!(" RL_MOD_BIND_({}", kind.c());
        for a in &args {
            let _ = write!(ins, ", {a}");
        }
        ins.push(')');
        inserts.push((k + 1, ins));
        hooks.push(Hook {
            kind,
            module: args[0].clone(),
            offset: off,
            offset_text: args[1].clone(),
            line,
        });
    }
    if !errors.is_empty() {
        return Err(errors.join("\n"));
    }
    let mut c = String::with_capacity(src.len() + inserts.len() * 64);
    let mut at = 0;
    for (pos, ins) in inserts {
        c.push_str(&src[at..pos]);
        c.push_str(&ins);
        at = pos;
    }
    c.push_str(&src[at..]);
    Ok(Scanned { hooks, addrs, c })
}

/// The C file the build compiles for the source at `path` of mod
/// `mod_index`: the load address of each module of `bases` (name, address)
/// for `RL_ADDR`, the CPU's mod header, then the scanned source with its
/// lines and file name kept for the compiler's messages.
pub fn unit_c(
    mod_index: usize,
    cpu_header: &str,
    write_marks: bool,
    bases: &[(String, u64)],
    path: &str,
    c: &str,
) -> String {
    let mut t = format!(
        "#define RL_MOD_ID {mod_index}\n#define RL_MOD_WRITE_MARKS {}\n",
        u8::from(write_marks)
    );
    for (name, base) in bases.iter().filter(|(n, _)| ident(n)) {
        let _ = writeln!(t, "#define RL_MOD_BASE_{name} UINT64_C({base:#x})");
    }
    // The CPU header pulls in libc. Let a leading feature-test definition
    // (possibly guarded by e.g. #ifndef _WIN32) precede it. Never split a
    // conditional, a continued directive, or a comment across the include.
    let mut depth = 0usize;
    let mut at = 0;
    let mut prefix = 0;
    let mut feature = false;
    for line in c.split_inclusive('\n') {
        let s = line.trim();
        if !line.ends_with('\n') || s.ends_with('\\') || s.contains("/*") {
            break;
        }
        if !s.is_empty() && !s.starts_with("//") {
            let Some(directive) = s.strip_prefix('#') else {
                break;
            };
            let mut words = directive.split_whitespace();
            match words.next() {
                Some("ifdef" | "ifndef" | "if") => depth += 1,
                Some("endif") if depth > 0 => depth -= 1,
                Some("else" | "elif") if depth > 0 => {}
                Some("define") => {
                    feature |= matches!(
                        words.next(),
                        Some(
                            "_POSIX_C_SOURCE"
                                | "_GNU_SOURCE"
                                | "_DARWIN_C_SOURCE"
                                | "_XOPEN_SOURCE"
                        )
                    );
                }
                _ => break,
            }
        }
        at += line.len();
        if depth == 0 && feature {
            prefix = at;
            feature = false;
        }
    }
    let path = relift_guest::c_string(path);
    let (before, rest) = c.split_at(prefix);
    if !before.is_empty() {
        let _ = write!(t, "#line 1 {path}\n{before}");
    }
    let line = before.lines().count() + 1;
    let _ = write!(t, "#include <{cpu_header}>\n#line {line} {path}\n{rest}");
    t
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn feature_prefix_keeps_guards_and_line_numbers() {
        let unit = |src: &str| unit_c(0, "cpu.h", false, &[], "mod.c", src);
        let guard = "#ifndef _WIN32\n#define _POSIX_C_SOURCE 200809L\n#endif\n";
        let out = unit(&format!("{guard}#include <fcntl.h>\n"));
        assert!(out.contains(&format!("{guard}#include <cpu.h>\n#line 4 \"mod.c\"\n")));
        for src in [
            "#ifndef _WIN32\n#define _POSIX_C_SOURCE 200809L\n#include <fcntl.h>\n#endif\n",
            "#define _POSIX_C_SOURCE \\\n200809L\n",
            "/*\n#define _POSIX_C_SOURCE 200809L\n*/\n",
        ] {
            assert!(unit(src).ends_with(&format!("#include <cpu.h>\n#line 1 \"mod.c\"\n{src}")));
        }
    }

    fn scan_a64(src: &str) -> Result<Scanned, String> {
        scan("m.c", src, &super::super::cpus::A64)
    }

    #[test]
    fn hooks_are_found_with_their_bindings_added_on_the_same_line() {
        let src = "#include <relift/mod.h>\n// RL_HOOK(main, 0x10) { }\n#define X RL_HOOK(main, 1)\nconst char *s = \"RL_HOOK(main, 2) {\";\nRL_HOOK(main, 0x31d3efc,\n        RL_REG(x20, struct res *, res), /* the flags */ RL_REG(w8, uint32_t, flags)) {\n    flags |= 8;\n}\nRL_HOOK_RETURN(sub, 64, RL_RET(float, speed)) { speed *= 2; }\nRL_HOOK_ENTRY(main, 0x30) { if (X[0]) rl_return(); }\n";
        let s = scan_a64(src).expect("scans");
        assert_eq!(s.hooks.len(), 3, "{s:?}");
        assert_eq!(s.hooks[0].offset, 0x31d3efc);
        assert_eq!(s.hooks[0].line, 5);
        assert_eq!(s.hooks[1].kind, Kind::Return);
        assert_eq!(s.hooks[1].module, "sub");
        assert_eq!(s.hooks[1].offset, 64);
        assert_eq!(s.hooks[1].symbol(2), "rl_hook_2_return_sub_64");
        assert_eq!(s.hooks[2].symbol(0), "rl_hook_0_entry_main_0x30");
        assert!(
            s.c.contains("flags)) { RL_MOD_BIND_(at, main, 0x31d3efc, RL_REG(x20, struct res *, res), RL_REG(w8, uint32_t, flags))\n"),
            "{}",
            s.c
        );
        assert!(
            s.c.contains("{ RL_MOD_BIND_(entry, main, 0x30) if"),
            "{}",
            s.c
        );
        assert_eq!(s.c.lines().count(), src.lines().count());
    }

    #[test]
    fn malformed_hooks_name_the_file_and_line() {
        let e = scan_a64("\nRL_HOOK(1main, 0x10) {}").expect_err("bad module");
        assert!(e.starts_with("m.c:2: RL_HOOK: the module"), "{e}");
        let e = scan_a64("RL_HOOK(main, 0x1g) {}").expect_err("bad offset");
        assert!(e.contains("is not a hex (0x...) or decimal number"), "{e}");
        let e = scan_a64("RL_HOOK(main, 16);").expect_err("no body");
        assert!(e.contains("is followed by its body"), "{e}");
        let e = scan_a64("RL_HOOK(main, 16, RL_REG(x31, int, a)) {}").expect_err("bad reg");
        assert!(e.contains("\"x31\" is not a register of A64"), "{e}");
        let e = scan_a64("RL_HOOK(main, 16, RL_ARG(0, int, a)) {}").expect_err("arg");
        assert!(e.contains("only RL_HOOK_ENTRY has"), "{e}");
        let e = scan_a64("RL_HOOK_ENTRY(main, 16, RL_ARG(8, int, a)) {}").expect_err("arg 8");
        assert!(e.contains("the index is 0 to 7"), "{e}");
        let e = scan_a64("RL_HOOK_ENTRY(main, 16, RL_RET(int, a)) {}").expect_err("ret");
        assert!(e.contains("only RL_HOOK_RETURN has"), "{e}");
        let e = scan_a64("RL_HOOK(main, 16) { rl_return_u64(1); }").expect_err("return");
        assert!(e.contains("rl_return_u64 returns from the function"), "{e}");
        let e = scan_a64("RL_HOOK(main, 16, RL_REG(x1, int, a), RL_REG(x2, int, a)) {}")
            .expect_err("names");
        assert!(e.contains("two bindings are named a"), "{e}");
    }

    #[test]
    fn addresses_are_found_anywhere_outside_comments() {
        let src = "// RL_ADDR(sub, 1)\nstatic const uint64_t v = RL_ADDR(main, 0x4c86bc0);\nRL_HOOK(main, 0x10) {\n    if (X[0] != RL_ADDR( sub , 16 )) return;\n}\n";
        let s = scan_a64(src).expect("scans");
        assert_eq!(
            s.addrs,
            [
                Addr {
                    module: "main".into(),
                    offset: 0x4c86bc0,
                    line: 2
                },
                Addr {
                    module: "sub".into(),
                    offset: 16,
                    line: 4
                }
            ]
        );
        let e = scan_a64("RL_HOOK(main, 0x10) {\n    X[0] = RL_ADDR(main, base + 4);\n}\n")
            .expect_err("not a literal");
        assert!(
            e.starts_with("m.c:2: RL_ADDR takes (module, offset)"),
            "{e}"
        );
        let e = scan_a64("uint64_t a = RL_ADDR;").expect_err("no args");
        assert!(e.contains("RL_ADDR needs (module, offset)"), "{e}");
    }

    #[test]
    fn the_unit_gives_each_module_base_before_the_header() {
        let t = unit_c(
            1,
            "relift/arm64/mod.h",
            false,
            &[("main".into(), 0x8000_4000), ("sdk".into(), 0x9000_0000)],
            "/m.c",
            "x",
        );
        assert_eq!(
            t,
            "#define RL_MOD_ID 1\n#define RL_MOD_WRITE_MARKS 0\n#define RL_MOD_BASE_main UINT64_C(0x80004000)\n#define RL_MOD_BASE_sdk UINT64_C(0x90000000)\n#include <relift/arm64/mod.h>\n#line 1 \"/m.c\"\nx"
        );
    }

    #[test]
    fn two_hooks_of_one_kind_at_one_offset_are_refused() {
        let e = scan_a64("RL_HOOK(main, 0x10) {}\nRL_HOOK(main, 16) {}").expect_err("dup");
        assert!(
            e.starts_with("m.c:2: a second RL_HOOK at main+0x10 (the first is on line 1)"),
            "{e}"
        );
        assert!(scan_a64("RL_HOOK(main, 0x10) {}\nRL_HOOK_ENTRY(main, 16) {}").is_ok());
    }

    #[test]
    fn cpu_hook_profiles_do_not_share_registers_or_argument_conventions() {
        let red_cpu = HookCpu {
            label: "red",
            is_reg: |name| name == "red",
            args: 1,
            fargs: 0,
            ..super::super::cpus::A64
        };
        let blue_cpu = HookCpu {
            label: "blue",
            is_reg: |name| name == "blue",
            ..super::super::cpus::Z80
        };
        let red = "RL_HOOK(main, 16, RL_REG(red, int, value)) {}";
        let blue = "RL_HOOK(main, 16, RL_REG(blue, int, value)) {}";
        assert!(scan("m.c", red, &red_cpu).is_ok());
        assert!(scan("m.c", blue, &blue_cpu).is_ok());
        assert!(scan("m.c", blue, &red_cpu).is_err());
        assert!(scan("m.c", red, &blue_cpu).is_err());
        let arg = "RL_HOOK_ENTRY(main, 16, RL_ARG(0, int, value)) {}";
        assert!(scan("m.c", arg, &red_cpu).is_ok());
        let err = scan("m.c", arg, &blue_cpu).unwrap_err();
        assert!(err.contains("blue code has no calling convention"), "{err}");
    }

    #[test]
    fn a64_registers_are_x_w_s_d_and_sp() {
        for r in ["x0", "x30", "w7", "s31", "d0", "sp"] {
            assert!(a64_register(r), "{r}");
        }
        for r in ["x31", "w31", "s32", "x01", "v0", "x", "lr"] {
            assert!(!a64_register(r), "{r}");
        }
    }
}
