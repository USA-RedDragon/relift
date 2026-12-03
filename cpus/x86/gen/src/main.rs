//! Generates the IA-32 lifting templates from the Sail x86 model
//! (`shina-lab/sail-x86`, MIT) through relift's overlay
//! `cpus/x86/gen/relift.sail`: one template per opcode of every map. Run it
//! only to regenerate; normal builds use the committed output.
//!
//! ```text
//! relift-cpu-x86-gen parse SAIL_LIB MODEL_DIR
//! relift-cpu-x86-gen try SAIL_LIB MODEL_DIR OPCODE...
//! relift-cpu-x86-gen gen SAIL_LIB MODEL_DIR
//! relift-cpu-x86-gen gen64 SAIL_LIB MODEL_DIR
//! relift-cpu-x86-gen gen-all SAIL_LIB MODEL_DIR OUT_DIR MISSING_TXT
//! relift-cpu-x86-gen kat|kat-fp SAIL_LIB MODEL_DIR RUNNER OUT_DIR
//! relift-cpu-x86-gen split FILE...
//! ```
//!
//! A command with the suffix `64` (`gen64`, `try64`, `missing64`,
//! `survey64`) works on the 64-bit mode templates (`lift/generated64`).
//!
//! `SAIL_LIB` is the `lib` directory of the Sail compiler sources, as
//! `cpus/arm64/gen/fetch-sail.sh` downloads it; `MODEL_DIR` is the model's
//! `model` directory, read in the order of its `x86.sail_project`.
//! `OPCODE` is a hex opcode with its map's escape bytes: `01`, `0faf`,
//! `0f38f0`, `0f3a0f`.

mod cut;
mod kat;
mod kat64;
mod kat_fp;

use std::fmt::Write as _;
use std::path::Path;
use std::process::ExitCode;

use relift_cpu_x86::decode::{Map, Mode, word};
use relift_sail::model::Model;
use relift_sail::stage::{self, Form};

use cut::{MAP, MODE, X86};

/// The overlay with relift's decode entry.
const OVERLAY: &str = include_str!("../relift.sail");

/// The legacy prefix bytes, which are no opcode of the base map.
const PREFIX_BYTES: [u8; 11] = [
    0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65, 0x66, 0x67, 0xF0, 0xF2, 0xF3,
];

/// One template: an opcode of a map.
#[derive(Clone, Copy, Debug)]
struct Op {
    map: Map,
    code: u8,
}

impl Op {
    fn all() -> Vec<Op> {
        let long = MODE.with(std::cell::Cell::get) == Mode::Long;
        let mut out = Vec::new();
        for map in [Map::Base, Map::M0f, Map::M0f38, Map::M0f3a] {
            for code in 0..=255u8 {
                let skip = match map {
                    Map::Base if long && (0x40..=0x4F).contains(&code) => true,
                    Map::Base => code == 0x0F || PREFIX_BYTES.contains(&code),
                    Map::M0f => code == 0x38 || code == 0x3A,
                    _ => false,
                };
                if !skip {
                    out.push(Op { map, code });
                }
            }
        }
        out
    }

    fn parse(s: &str) -> Option<Op> {
        let s = s.replace(' ', "").to_ascii_lowercase();
        let (map, rest) = if let Some(r) = s.strip_prefix("0f38") {
            (Map::M0f38, r)
        } else if let Some(r) = s.strip_prefix("0f3a") {
            (Map::M0f3a, r)
        } else if s.len() == 4
            && let Some(r) = s.strip_prefix("0f")
        {
            (Map::M0f, r)
        } else {
            (Map::Base, s.as_str())
        };
        let code = u8::from_str_radix(rest, 16).ok()?;
        Some(Op { map, code })
    }
}

impl Form for Op {
    fn name(&self) -> String {
        let m = match self.map {
            Map::Base => "Op",
            Map::M0f => "Op0f",
            Map::M0f38 => "Op0f38",
            Map::M0f3a => "Op0f3a",
        };
        format!("{m}{:02X}", self.code)
    }

    fn mask(&self) -> u64 {
        word::MAP | word::OPCODE
    }

    fn value(&self) -> u64 {
        ((self.map as u64) << word::MAP_SHIFT) | u64::from(self.code)
    }

    fn group(&self) -> Option<&'static str> {
        Some("__X86Decode")
    }

    fn reachable(&self, _known: u64, _value: u64) -> bool {
        true
    }
}

/// The model's files in the order of `x86.sail_project`.
fn files(dir: &Path) -> Result<Vec<String>, String> {
    let p = dir.join("x86.sail_project");
    let text = std::fs::read_to_string(&p).map_err(|e| format!("{}: {e}", p.display()))?;
    Ok(text
        .lines()
        .map(|l| l.trim().trim_end_matches(','))
        .filter(|l| l.ends_with(".sail"))
        .map(str::to_string)
        .collect())
}

fn load(lib: &str, dir: &str) -> Result<Model, String> {
    let dir = Path::new(dir);
    let files = files(dir)?;
    let refs: Vec<&str> = files.iter().map(String::as_str).collect();
    let mut m =
        Model::load(Path::new(lib), dir, &refs).map_err(|e| format!("{}: {e}", dir.display()))?;
    m.overlay_text(OVERLAY);
    if let Some((line, _)) = m.patched.iter().find(|(_, hit)| *hit == 0) {
        return Err(format!("the overlay line matches nothing: {line}"));
    }
    Ok(m)
}

/// Opcodes the generator does not try, and why.
const SKIPPED: &[(Map, u8, &str)] = &[
    (
        Map::M0f3a,
        0xCF,
        "GF2P8AFFINEINVQB: the field inverse unrolls past any useful template size",
    ),
    (
        Map::M0f38,
        0xDB,
        "AESIMC: the unrolled InvMixColumns overflows rustc's stack (a runtime intrinsic's work)",
    ),
    (Map::M0f38, 0xDC, AES),
    (Map::M0f38, 0xDD, AES),
    (Map::M0f38, 0xDE, AES),
    (Map::M0f38, 0xDF, AES),
    (Map::M0f3a, 0xDF, AES),
];

/// Why the AES rounds are skipped.
const AES: &str = "AES rounds: the model's bit-by-bit S-box and MixColumns unroll to some 60,000 lines (a runtime intrinsic's work)";

fn one(m: &Model, o: &Op) -> Result<stage::Template, String> {
    if let Some((_, _, why)) = SKIPPED
        .iter()
        .find(|(mp, c, _)| *mp == o.map && *c == o.code)
    {
        return Err((*why).to_string());
    }
    MAP.with(|c| c.set(o.map));
    cut::OPNAME.with(|n| *n.borrow_mut() = o.name());
    let t = stage::template::<X86>(m, o)?;
    Ok(t)
}

/// The output files: the module with the dispatch, and one per map.
const CLASSES: &[&str] = &["mod", "base", "m0f", "m0f38", "m0f3a"];

fn class_of(map: Map) -> &'static str {
    match map {
        Map::Base => "base",
        Map::M0f => "m0f",
        Map::M0f38 => "m0f38",
        Map::M0f3a => "m0f3a",
    }
}

const HEADER: &str = "//! Generated by relift-cpu-x86-gen from the Sail x86 model (sail-x86,\n//! MIT) and `cpus/x86/gen/relift.sail`. Do not edit; see\n//! `cpus/x86/gen/README.md` to regenerate.\n";

/// Every template that generates, and the failures as `name: reason`.
fn all(m: &Model) -> (Vec<(Op, String)>, Vec<String>) {
    let mut ok = Vec::new();
    let mut bad = Vec::new();
    for o in Op::all() {
        match one(m, &o) {
            Ok(t) => ok.push((o, t.code)),
            Err(e) => bad.push(format!("{}: {}", o.name(), e.lines().next().unwrap_or(""))),
        }
    }
    (ok, bad)
}

fn generate(m: &Model, class: &str) -> Result<String, String> {
    if !CLASSES.contains(&class) {
        return Err(format!("no class {class}"));
    }
    let (ok, bad) = all(m);
    eprintln!(
        "{} of {} templates generated",
        ok.len(),
        ok.len() + bad.len()
    );
    Ok(render(&ok, class))
}

/// The `missing.txt` text of the failures.
fn missing(ok: usize, bad: &[String]) -> String {
    let mut out = format!(
        "# Opcodes without a template: {ok} of {} generate.\n",
        ok + bad.len()
    );
    for l in bad {
        out.push_str(l);
        out.push('\n');
    }
    out
}

/// `code`, one template, with its `let vN` and `let sN: T` bindings turned
/// into assignments to one array per type (`v`, `s_bool`, `s_u128`,
/// `s_i128`), declared once at the top. Every `let` is a nested lexical
/// scope to the debug information, and rustc's DWARF pass recurses once per
/// scope, so the long chains of a large template overflow its stack; the
/// arrays leave the template one scope deep.
fn flatten(code: &str) -> String {
    let mut types: std::collections::HashMap<u32, String> = Default::default();
    let mut vmax: Option<u32> = None;
    let mut smax: std::collections::BTreeMap<String, u32> = Default::default();
    let mut body = String::new();
    let all: Vec<&str> = code.lines().collect();
    let sig = all
        .iter()
        .position(|l| l.contains("fn ") && l.trim_end().ends_with('{'))
        .unwrap_or(0);
    let head = all[..=sig.min(all.len().saturating_sub(1))].join("\n");
    for line in all.iter().skip(sig + 1) {
        let ind = line.len() - line.trim_start().len();
        let t = line.trim_start();
        let mut def: Option<(String, String)> = None;
        if let Some(r) = t.strip_prefix("let v")
            && let Some((n, rest)) = r.split_once(" = ")
            && let Ok(n) = n.parse::<u32>()
        {
            vmax = Some(vmax.map_or(n, |m| m.max(n)));
            def = Some((format!("v[{n}]"), rest.to_string()));
        } else if let Some(r) = t.strip_prefix("let s")
            && let Some((n, rest)) = r.split_once(": ")
            && let Ok(n) = n.parse::<u32>()
            && let Some((ty, rest)) = rest.split_once(" = ")
            && ty.chars().all(|c| c.is_ascii_alphanumeric())
        {
            let rest = rename(rest, &types, vmax);
            types.insert(n, ty.to_string());
            let m = smax.entry(ty.to_string()).or_insert(n);
            *m = (*m).max(n);
            body.push_str(&format!("{}s_{ty}[{n}] = {rest}\n", &line[..ind]));
            continue;
        }
        match def {
            Some((lhs, rest)) => {
                let rest = rename(&rest, &types, vmax);
                body.push_str(&format!("{}{lhs} = {rest}\n", &line[..ind]));
            }
            None => {
                body.push_str(&rename(line, &types, vmax));
                body.push('\n');
            }
        }
    }
    let mut out = head;
    out.push('\n');
    if let Some(m) = vmax {
        out.push_str(&format!(
            "    let mut v = vec![relift_ir::Value(0); {}];\n",
            m + 1
        ));
    }
    for (ty, m) in &smax {
        out.push_str(&format!(
            "    let mut s_{ty}: Vec<{ty}> = vec![Default::default(); {}];\n",
            m + 1
        ));
    }
    out.push_str(&body);
    out
}

/// `text`, a formatted file of templates, with each template longer than
/// [`SPLIT_LINES`] cut by [`split`]. A template starts at its doc comment
/// before a line `pub(super) fn ` and ends at the line `}`.
fn split_file(text: &str) -> String {
    let mut out = String::with_capacity(text.len() + text.len() / 64);
    let mut cur = String::new();
    let mut inside = false;
    for line in text.lines() {
        if !inside && line.starts_with("pub(super) fn ") {
            inside = true;
        }
        if inside {
            cur.push_str(line);
            cur.push('\n');
            if line == "}" {
                out.push_str(&split(&cur));
                cur.clear();
                inside = false;
            }
        } else {
            out.push_str(line);
            out.push('\n');
        }
    }
    out.push_str(&cur);
    out
}

/// Most lines of one generated function before [`split`] cuts it.
const SPLIT_LINES: usize = 1200;

/// `code`, one flattened template, cut into functions of at most about
/// [`SPLIT_LINES`] lines when it is longer: each run of the top-level
/// `match word & MASK` arms becomes `NAME_K` with the same prelude, and
/// `NAME` matches the same mask and calls the part that holds the arm.
/// rustc's memory and time grow faster than a function's length, and the
/// largest templates (the `F7` group in 64-bit mode, 56,000 lines) made one
/// crate need over 13 GB to compile. An arm is never cut.
fn split(code: &str) -> String {
    let lines: Vec<&str> = code.lines().collect();
    if lines.len() <= SPLIT_LINES {
        return code.to_string();
    }
    let Some(sig) = lines.iter().position(|l| l.starts_with("pub(super) fn ")) else {
        return code.to_string();
    };
    let Some(m) = lines
        .iter()
        .position(|l| l.starts_with("    match word & "))
    else {
        return code.to_string();
    };
    let Some(name) = lines[sig]
        .strip_prefix("pub(super) fn ")
        .and_then(|r| r.split_once('('))
        .map(|(n, _)| n.to_string())
    else {
        return code.to_string();
    };
    // The arms: (pattern, first line, one past the last line).
    let mut arms: Vec<(String, usize, usize)> = Vec::new();
    let mut default: Option<String> = None;
    let mut i = m + 1;
    while i < lines.len() {
        let l = lines[i];
        if l == "    }" {
            break;
        }
        if let Some(p) = l
            .strip_prefix("        ")
            .and_then(|r| r.strip_suffix(" => {"))
            .filter(|p| !p.starts_with(' '))
        {
            let start = i;
            while i < lines.len() && lines[i] != "        }" {
                i += 1;
            }
            arms.push((p.to_string(), start, i + 1));
            i += 1;
            continue;
        }
        if let Some(d) = l.strip_prefix("        _ => ") {
            default = Some(d.to_string());
            i += 1;
            continue;
        }
        // A shape this does not know: leave the template whole.
        return code.to_string();
    }
    let end = i;
    if arms.len() < 2
        || default.as_deref() != Some("unreachable!(),")
        || lines[end + 1..]
            .iter()
            .any(|l| !l.trim().is_empty() && *l != "}")
    {
        return code.to_string();
    }
    let prelude = &lines[sig + 1..m];
    let mut parts: Vec<Vec<usize>> = vec![Vec::new()];
    let mut size = 0;
    for (k, (_, a, b)) in arms.iter().enumerate() {
        if size > 0 && size + (b - a) > SPLIT_LINES {
            parts.push(Vec::new());
            size = 0;
        }
        parts.last_mut().unwrap_or_else(|| unreachable!()).push(k);
        size += b - a;
    }
    let mut out = String::new();
    for l in &lines[..=sig] {
        out.push_str(l);
        out.push('\n');
    }
    out.push_str(lines[m]);
    out.push('\n');
    for (n, part) in parts.iter().enumerate() {
        let pats: Vec<&str> = part.iter().map(|&k| arms[k].0.as_str()).collect();
        let _ = writeln!(
            out,
            "        {} => {name}_{n}(word, b, st),",
            pats.join(" | ")
        );
    }
    out.push_str("        _ => unreachable!(),\n    }\n}\n");
    for (n, part) in parts.iter().enumerate() {
        let _ = writeln!(out, "\n/// Part {n} of [`{name}`].");
        out.push_str(&lines[sig].replacen(&format!("fn {name}("), &format!("fn {name}_{n}("), 1));
        out.push('\n');
        for l in prelude {
            out.push_str(l);
            out.push('\n');
        }
        out.push_str(lines[m]);
        out.push('\n');
        for &k in part {
            for l in &lines[arms[k].1..arms[k].2] {
                out.push_str(l);
                out.push('\n');
            }
        }
        out.push_str("        _ => unreachable!(),\n    }\n}\n");
    }
    out
}

/// `line` with the identifiers `vN` and `sN` of [`flatten`]'s bindings as
/// their array elements; string literals are left alone.
fn rename(line: &str, types: &std::collections::HashMap<u32, String>, vmax: Option<u32>) -> String {
    let b = line.as_bytes();
    let mut out = String::with_capacity(line.len() + 16);
    let mut i = 0;
    let mut in_str = false;
    while i < b.len() {
        let c = b[i] as char;
        if in_str {
            out.push(c);
            if c == '\\' && i + 1 < b.len() {
                out.push(b[i + 1] as char);
                i += 2;
                continue;
            }
            if c == '"' {
                in_str = false;
            }
            i += 1;
            continue;
        }
        if c == '"' {
            in_str = true;
            out.push(c);
            i += 1;
            continue;
        }
        let ident = |x: u8| x.is_ascii_alphanumeric() || x == b'_';
        if ident(b[i]) && (i == 0 || !ident(b[i - 1])) {
            let mut j = i;
            while j < b.len() && ident(b[j]) {
                j += 1;
            }
            let w = &line[i..j];
            let num = |p: &str| w.strip_prefix(p).and_then(|n| n.parse::<u32>().ok());
            match (num("v"), num("s")) {
                (Some(n), _) if vmax.is_some_and(|m| n <= m) => out.push_str(&format!("v[{n}]")),
                (_, Some(n)) if types.contains_key(&n) => {
                    out.push_str(&format!("s_{}[{n}]", types[&n]));
                }
                _ => out.push_str(w),
            }
            i = j;
            continue;
        }
        out.push(c);
        i += 1;
    }
    out
}

/// Output file `class` of the generated templates `ok`.
fn render(ok: &[(Op, String)], class: &str) -> String {
    let long = MODE.with(std::cell::Cell::get) == Mode::Long;
    let mut out = String::from(HEADER);
    if long {
        out.push_str("//!\n//! The 64-bit mode templates.\n");
    }
    if class == "mod" {
        out.push_str("\n#![allow(non_snake_case, unused, clippy::all)]\n\n");
        for c in &CLASSES[1..] {
            let _ = writeln!(out, "mod {c};");
        }
        out.push_str("\n/// The templates.\n#[derive(Clone, Copy, Debug, PartialEq, Eq)]\npub enum Encoding {\n");
        for (o, _) in ok {
            let _ = writeln!(out, "    /// `{}`.\n    {},", o.name(), o.name());
        }
        out.push_str(
            "}\n\n/// The template of `code` in map `map` (0 one-byte, 1 0F, 2 0F 38, 3 0F 3A).\n",
        );
        out.push_str("pub(super) fn template(map: u8, code: u8) -> Option<super::GenFn> {\n    Some(match (map, code) {\n");
        for (o, _) in ok {
            let _ = writeln!(
                out,
                "        ({}, {:#04x}) => {}::{},",
                o.map as u8,
                o.code,
                class_of(o.map),
                o.name()
            );
        }
        out.push_str("        _ => return None,\n    })\n}\n");
        return out;
    }
    out.push_str("\nuse relift_ir::{BinOp, Builder, CmpOp, Order, UnOp, Width};\n\nuse super::Encoding;\nuse crate::lift::rt::{self, LiftError, St, Target};\n");
    out.push_str(if long {
        "use crate::regs64 as regs;\n\n"
    } else {
        "use crate::regs;\n\n"
    });
    for (o, code) in ok {
        if class_of(o.map) == class {
            let mut code = flatten(&code.replace("st: &mut St)", "st: &mut St<'_>)"));
            if long {
                code = code
                    .replace("LiftError::Undefined(ENC)", "LiftError::Undefined64(ENC)")
                    .replace(
                        "LiftError::Unsupported(ENC)",
                        "LiftError::Unsupported64(ENC)",
                    );
            }
            out.push_str(&code);
            out.push('\n');
        }
    }
    out
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().collect();
    let usage = || {
        eprintln!(
            "usage: relift-cpu-x86-gen parse|gen SAIL_LIB MODEL_DIR | try SAIL_LIB MODEL_DIR OPCODE..."
        );
        ExitCode::from(2)
    };
    if args.get(1).map(String::as_str) == Some("split") {
        for path in &args[2..] {
            let text = match std::fs::read_to_string(path) {
                Ok(t) => t,
                Err(e) => {
                    eprintln!("{path}: {e}");
                    return ExitCode::FAILURE;
                }
            };
            if let Err(e) =
                relift_cache::write_if_changed(Path::new(path), split_file(&text).as_bytes())
            {
                eprintln!("{path}: {e}");
                return ExitCode::FAILURE;
            }
        }
        return ExitCode::SUCCESS;
    }
    if args.len() < 4 {
        return usage();
    }
    let cmd = match args[1].strip_suffix("64") {
        Some(c) => {
            MODE.with(|m| m.set(Mode::Long));
            c.to_string()
        }
        None => args[1].clone(),
    };
    let m = match load(&args[2], &args[3]) {
        Ok(m) => m,
        Err(e) => {
            eprintln!("{e}");
            return ExitCode::FAILURE;
        }
    };
    match cmd.as_str() {
        "parse" => {
            let (ok, bad) = m.parse_all();
            for (n, e) in &bad {
                println!("{n}: {e}");
            }
            eprintln!("{ok} functions parsed, {} failed", bad.len());
            ExitCode::SUCCESS
        }
        "try" => {
            relift_sail::eval::set_trace(true);
            for a in &args[4..] {
                let Some(o) = Op::parse(a) else {
                    println!("{a}: not an opcode");
                    continue;
                };
                match one(&m, &o) {
                    Ok(t) => println!("{}", t.code),
                    Err(e) => println!("{}: {e}", o.name()),
                }
            }
            ExitCode::SUCCESS
        }
        "gen" => {
            let Some(class) = args.get(4) else {
                return usage();
            };
            match generate(&m, class) {
                Ok(text) => {
                    print!("{text}");
                    ExitCode::SUCCESS
                }
                Err(e) => {
                    eprintln!("{e}");
                    ExitCode::FAILURE
                }
            }
        }
        "kat" | "kat-fp" => {
            let (Some(runner), Some(dir)) = (args.get(4), args.get(5)) else {
                return usage();
            };
            let long = MODE.with(std::cell::Cell::get) == Mode::Long;
            let len_of = |code: &[u8]| {
                let l = if long {
                    relift_cpu_x86::lift::lift_bytes64(code, kat64::CODE)
                } else {
                    relift_cpu_x86::lift::lift_bytes(code, 0x1000)
                };
                l.ok()
                    .filter(|l| !matches!(l.block.exit.flow, relift_ir::Flow::Trap(_)))
                    .map(|l| l.len as usize)
            };
            if cmd == "kat-fp" {
                for class in kat_fp::CLASSES {
                    match kat_fp::run(runner, class, &len_of) {
                        Ok(text) => {
                            let p = Path::new(dir).join(format!("{class}.txt"));
                            if let Err(e) = relift_cache::write_if_changed(&p, text.as_bytes()) {
                                eprintln!("{}: {e}", p.display());
                                return ExitCode::FAILURE;
                            }
                        }
                        Err(e) => {
                            eprintln!("{class}: {e}");
                            return ExitCode::FAILURE;
                        }
                    }
                }
                return ExitCode::SUCCESS;
            }
            let classes = if long { kat64::CLASSES } else { kat::CLASSES };
            for class in classes {
                let text = if long {
                    kat64::run(runner, class, &len_of)
                } else {
                    kat::run(runner, class, &len_of)
                };
                match text {
                    Ok(text) => {
                        let p = Path::new(dir).join(format!("{class}.txt"));
                        if let Err(e) = relift_cache::write_if_changed(&p, text.as_bytes()) {
                            eprintln!("{}: {e}", p.display());
                            return ExitCode::FAILURE;
                        }
                    }
                    Err(e) => {
                        eprintln!("{class}: {e}");
                        return ExitCode::FAILURE;
                    }
                }
            }
            ExitCode::SUCCESS
        }
        "missing" => {
            let (ok, bad) = all(&m);
            print!("{}", missing(ok.len(), &bad));
            ExitCode::SUCCESS
        }
        "gen-all" => {
            let (Some(out), Some(miss)) = (args.get(4), args.get(5)) else {
                return usage();
            };
            let (ok, bad) = all(&m);
            eprintln!(
                "{} of {} templates generated",
                ok.len(),
                ok.len() + bad.len()
            );
            for class in CLASSES {
                let p = Path::new(out).join(format!("{class}.rs"));
                if let Err(e) = relift_cache::write_if_changed(&p, render(&ok, class).as_bytes()) {
                    eprintln!("{}: {e}", p.display());
                    return ExitCode::FAILURE;
                }
            }
            if let Err(e) =
                relift_cache::write_if_changed(Path::new(miss), missing(ok.len(), &bad).as_bytes())
            {
                eprintln!("{miss}: {e}");
                return ExitCode::FAILURE;
            }
            ExitCode::SUCCESS
        }
        "survey" => {
            let mut ok = 0;
            let ops = Op::all();
            for o in &ops {
                match one(&m, o) {
                    Ok(_) => ok += 1,
                    Err(e) => println!("{}: {}", o.name(), e.chars().take(160).collect::<String>()),
                }
            }
            eprintln!("{ok} of {} templates generated", ops.len());
            ExitCode::SUCCESS
        }
        _ => usage(),
    }
}
