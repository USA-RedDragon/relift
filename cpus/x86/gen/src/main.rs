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
//! relift-cpu-x86-gen gen-all SAIL_LIB MODEL_DIR REPO_ROOT MISSING_TXT
//! relift-cpu-x86-gen kat|kat-fp|kat-avx SAIL_LIB MODEL_DIR RUNNER OUT_DIR
//! ```
//!
//! A command with the suffix `64` (`gen64`, `try64`, `missing64`,
//! `survey64`) works on the 64-bit mode templates (`lift/generated64`).
//!
//! `SAIL_LIB` is the `lib` directory of the Sail compiler sources, as
//! `cpus/arm64/gen/fetch-sail.sh` downloads it; `MODEL_DIR` is the model's
//! `model` directory, read in the order of its `x86.sail_project`.
//! `OPCODE` is a hex opcode with its map's escape bytes: `01`, `0faf`,
//! `0f38f0`, `0f3a0f`; a `v` in front is the VEX form (`v0f58`, `v0f38f2`).
//! A VEX template is the opcode of a VEX map, its word carrying VEX.pp,
//! VEX.L, VEX.W and whether VEX.vvvv names a register (`decode.rs`).

mod cut;
mod kat;
mod kat64;
mod kat_avx;
mod kat_avx64;
mod kat_fp;
mod outline;
mod tables;

use std::fmt::Write as _;
use std::path::Path;
use std::process::ExitCode;

use relift_cpu_x86::decode::{Map, Mode, word};
use relift_sail::ir::{self, Ex, Stmt};
use relift_sail::model::Model;
use relift_sail::stage::{self, Form, Line};

use cut::{MAP, MODE, VEX, X86};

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
    vex: bool,
}

impl Op {
    fn all() -> Vec<Op> {
        if cut::system() {
            return SYS_OPS
                .iter()
                .map(|&(map, code)| Op {
                    map,
                    code,
                    vex: false,
                })
                .collect();
        }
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
                    out.push(Op {
                        map,
                        code,
                        vex: false,
                    });
                }
            }
        }
        for map in [Map::M0f, Map::M0f38, Map::M0f3a] {
            for code in 0..=255u8 {
                out.push(Op {
                    map,
                    code,
                    vex: true,
                });
            }
        }
        out
    }

    fn parse(s: &str) -> Option<Op> {
        let s = s.replace(' ', "").to_ascii_lowercase();
        let (vex, s) = match s.strip_prefix('v') {
            Some(r) => (true, r.to_string()),
            None => (false, s),
        };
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
        if vex && map == Map::Base {
            return None;
        }
        Some(Op { map, code, vex })
    }
}

impl Form for Op {
    fn name(&self) -> String {
        let m = match self.map {
            Map::Base => "",
            Map::M0f => "0f",
            Map::M0f38 => "0f38",
            Map::M0f3a => "0f3a",
        };
        let v = if self.vex { "V" } else { "" };
        format!("Op{v}{m}{:02X}", self.code)
    }

    fn mask(&self) -> u64 {
        word::MAP | word::OPCODE | word::VEX
    }

    fn value(&self) -> u64 {
        let v = if self.vex { word::VEX } else { 0 };
        ((self.map as u64) << word::MAP_SHIFT) | u64::from(self.code) | v
    }

    fn group(&self) -> Option<&'static str> {
        Some("__X86Decode")
    }

    /// LES and LDS (C4, C5) with a register operand are VEX prefixes,
    /// which the decoder gives the VEX templates.
    fn reachable(&self, known: u64, value: u64) -> bool {
        let md = 0b11 << (word::MODRM_SHIFT + 6);
        let les = !self.vex && self.map == Map::Base && matches!(self.code, 0xC4 | 0xC5);
        !(les && known & md == md && value & md == md)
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
    if MODE.with(std::cell::Cell::get) == Mode::Long {
        m.overlay_text(include_str!("../relift64.sail"));
    }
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

/// VEX opcodes the generator does not try, and why: the 256-bit GFNI
/// forms unroll to some 18,000 and 28,000 `let`s, whose nested scopes
/// overflow LLVM's debug-info recursion (a runtime intrinsic's work, like
/// the AES rounds).
const VEX_SKIPPED: &[(Map, u8, &str)] = &[
    (
        Map::M0f38,
        0xCF,
        "VGF2P8MULB: the field multiply unrolls past LLVM's scope depth (a runtime intrinsic's work)",
    ),
    (
        Map::M0f3a,
        0xCE,
        "VGF2P8AFFINEQB: the affine transform unrolls past LLVM's scope depth (a runtime intrinsic's work)",
    ),
];

/// Why the AES rounds are skipped.
const AES: &str = "AES rounds: the model's bit-by-bit S-box and MixColumns unroll to some 60,000 lines (a runtime intrinsic's work)";

fn one(m: &Model, o: &Op) -> Result<stage::Template, String> {
    let vex_skip = if o.vex { VEX_SKIPPED } else { &[] };
    if let Some((_, _, why)) = SKIPPED
        .iter()
        .chain(vex_skip.iter())
        .find(|(mp, c, _)| *mp == o.map && *c == o.code)
    {
        return Err((*why).to_string());
    }
    MAP.with(|c| c.set(o.map));
    VEX.with(|c| c.set(o.vex));
    cut::OPNAME.with(|n| *n.borrow_mut() = o.name());
    let t = stage::template::<X86>(m, o)?;
    Ok(t)
}

/// The opcodes of the system set (`templates/32-sys`): CPL 0 code's
/// privileged and segment instructions, generated with the system cut
/// (`cut::SYSTEM`). The lifter's system mode tries them before the user
/// set.
const SYS_OPS: &[(Map, u8)] = &[
    (Map::Base, 0x06),
    (Map::Base, 0x07),
    (Map::Base, 0x0E),
    (Map::Base, 0x16),
    (Map::Base, 0x17),
    (Map::Base, 0x1E),
    (Map::Base, 0x1F),
    (Map::Base, 0x6C),
    (Map::Base, 0x6D),
    (Map::Base, 0x6E),
    (Map::Base, 0x6F),
    (Map::Base, 0x9A),
    (Map::Base, 0x9C),
    (Map::Base, 0x9D),
    (Map::Base, 0xC8),
    (Map::Base, 0xCA),
    (Map::Base, 0xCB),
    (Map::Base, 0xCF),
    (Map::Base, 0xD4),
    (Map::Base, 0xD5),
    (Map::Base, 0xE4),
    (Map::Base, 0xE5),
    (Map::Base, 0xE6),
    (Map::Base, 0xE7),
    (Map::Base, 0xEA),
    (Map::Base, 0xEC),
    (Map::Base, 0xED),
    (Map::Base, 0xEE),
    (Map::Base, 0xEF),
    (Map::Base, 0xF4),
    (Map::Base, 0xFA),
    (Map::Base, 0xFB),
    (Map::M0f, 0x00),
    (Map::M0f, 0x01),
    (Map::M0f, 0x06),
    (Map::M0f, 0x08),
    (Map::M0f, 0x09),
    (Map::M0f, 0x20),
    (Map::M0f, 0x21),
    (Map::M0f, 0x22),
    (Map::M0f, 0x23),
    (Map::M0f, 0x30),
    (Map::M0f, 0x32),
    (Map::M0f, 0xA0),
    (Map::M0f, 0xA1),
    (Map::M0f, 0xA8),
    (Map::M0f, 0xA9),
];

/// The output files: the module with the dispatch, and one per map.
const CLASSES: &[&str] = &[
    "mod", "base", "m0f", "m0f38", "m0f3a", "v0f", "v0f38", "v0f3a",
];

fn class_of(o: &Op) -> &'static str {
    match (o.vex, o.map) {
        (_, Map::Base) => "base",
        (false, Map::M0f) => "m0f",
        (false, Map::M0f38) => "m0f38",
        (false, Map::M0f3a) => "m0f3a",
        (true, Map::M0f) => "v0f",
        (true, Map::M0f38) => "v0f38",
        (true, Map::M0f3a) => "v0f3a",
    }
}

const HEADER: &str = "//! Generated by relift-cpu-x86-gen from the Sail x86 model (sail-x86,\n//! MIT) and `cpus/x86/gen/relift.sail`. Do not edit; see\n//! `cpus/x86/gen/README.md` to regenerate.\n";

/// Every template that generates, and the failures as `name: reason`.
fn all(m: &Model) -> (Vec<(Op, stage::Template)>, Vec<String>) {
    let mut ok = Vec::new();
    let mut bad = Vec::new();
    for o in Op::all() {
        match one(m, &o) {
            Ok(t) => ok.push((o, t)),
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
    if class == "mod" {
        let ok: Vec<(Op, String)> = ok.into_iter().map(|(o, t)| (o, t.code)).collect();
        return Ok(render_dispatch(&ok));
    }
    let ok: Vec<(Op, String)> = ok
        .iter()
        .map(|(o, t)| (*o, stage::render(&prepare(t))))
        .collect();
    Ok((0..chunks(class))
        .map(|k| render_chunk(&ok, &assign(&ok), class, k))
        .collect())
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

/// `t`, one template, with its `let vN` and `let sN: T` bindings turned
/// into assignments to one array per type (`v`, `s_bool`, `s_u128`,
/// `s_i128`), declared once at the top. Every `let` is a nested lexical
/// scope to the debug information, and rustc's DWARF pass recurses once per
/// scope, so the long chains of a large template overflow its stack; the
/// arrays leave the template one scope deep. Reads the template's
/// statements; a `let` the CPU layer wrote as text counts by its text.
fn flatten(t: &stage::Template) -> Vec<Line> {
    let mut types: std::collections::HashMap<u32, String> = Default::default();
    let mut vmax: Option<u32> = None;
    let mut smax: std::collections::BTreeMap<String, u32> = Default::default();
    let sig = t
        .lines
        .iter()
        .position(|l| matches!(l, Line::Raw(r) if r.contains("fn ") && r.trim_end().ends_with('{')))
        .unwrap_or(0);
    let mut out: Vec<Line> = t.lines[..=sig.min(t.lines.len().saturating_sub(1))]
        .iter()
        .map(|l| Line::Raw(l.to_string().replace("st: &mut St)", "st: &mut St<'_>)")))
        .collect();
    let mut body: Vec<Line> = Vec::new();
    for line in t.lines.iter().skip(sig + 1) {
        let s = match line {
            Line::Raw(r) => {
                body.push(Line::Raw(ir::rename_text(r, &|w: &str| {
                    slot(w, &types, vmax).map(|e| e.to_string())
                })));
                continue;
            }
            Line::Stmt(s) => s,
        };
        body.push(Line::Stmt(match s {
            Stmt::Let {
                name,
                ty: Some(ty),
                rhs,
            } if name
                .strip_prefix('s')
                .is_some_and(|n| n.parse::<u32>().is_ok()) =>
            {
                let n: u32 = name[1..].parse().unwrap_or(0);
                let rest = rhs.subst(&|w: &str| slot(w, &types, vmax));
                types.insert(n, ty.to_string());
                let m = smax.entry(ty.to_string()).or_insert(n);
                *m = (*m).max(n);
                Stmt::Set(ir::slot(&format!("s_{ty}"), n), rest)
            }
            Stmt::Let {
                name,
                ty: None,
                rhs,
            } if name
                .strip_prefix('v')
                .is_some_and(|n| n.parse::<u32>().is_ok()) =>
            {
                let n: u32 = name[1..].parse().unwrap_or(0);
                vmax = Some(vmax.map_or(n, |m| m.max(n)));
                Stmt::Set(
                    ir::slot("v", n),
                    rhs.subst(&|w: &str| slot(w, &types, vmax)),
                )
            }
            Stmt::Text(t)
                if let Some(r) = t.strip_prefix("let v")
                    && let Some((n, rest)) = r.split_once(" = ")
                    && let Some(rest) = rest.strip_suffix(';')
                    && let Ok(n) = n.parse::<u32>() =>
            {
                vmax = Some(vmax.map_or(n, |m| m.max(n)));
                let rest = ir::subst_text(&rest.into(), &|w: &str| slot(w, &types, vmax));
                Stmt::Set(ir::slot("v", n), rest)
            }
            _ => s.subst(&|w: &str| slot(w, &types, vmax)),
        }));
    }
    if let Some(m) = vmax {
        out.push(Line::Raw(format!(
            "    let mut v = vec![relift_ir::Value(0); {}];",
            (m + 1).next_power_of_two()
        )));
    }
    for (ty, m) in &smax {
        out.push(Line::Raw(format!(
            "    let mut s_{ty}: Vec<{ty}> = vec![Default::default(); {}];",
            (m + 1).next_power_of_two()
        )));
    }
    out.extend(body);
    out
}

/// The array element of [`flatten`]'s binding `w`, if it is one: `vN` up
/// to the highest `v` bound so far, `sN` of a bound type.
fn slot(w: &str, types: &std::collections::HashMap<u32, String>, vmax: Option<u32>) -> Option<Ex> {
    let num = |p: &str| w.strip_prefix(p).and_then(|n| n.parse::<u32>().ok());
    match (num("v"), num("s")) {
        (Some(n), _) if vmax.is_some_and(|m| n <= m) => Some(ir::slot("v", n)),
        (_, Some(n)) if types.contains_key(&n) => Some(ir::slot(&format!("s_{}", types[&n]), n)),
        _ => None,
    }
}

/// The most formatted lines of one generated function before [`split`]
/// cuts it, as [`est_lines`] counts them.
const SPLIT_LINES: usize = 1200;

/// The lines rustfmt (max width 100, its default small heuristics) gives a
/// statement of a `match` arm, from the statement alone; over every x86
/// template this totals rustfmt's count to within 0.1%. A guarded effect
/// takes its `if` and `}` lines; a block value one line per statement plus
/// two; an if-else value over 50 columns five; a call whose arguments pass
/// 60 columns, or whose line passes 100, one line per argument plus two,
/// an argument array over 60 columns packed into lines of the width left.
fn est_lines(l: &Line) -> usize {
    est_text(l.to_string().trim(), 12)
}

fn est_text(t: &str, ind: usize) -> usize {
    if let Some(r) = t.strip_prefix("if ")
        && t.ends_with('}')
        && let (Some(a), Some(z)) = (r.find('{'), r.rfind('}'))
        && a < z
    {
        return 2 + est_text(r[a + 1..z].trim(), ind + 4);
    }
    if t.contains(" = {") {
        return 2 + t.matches(';').count();
    }
    if let Some(i) = t.find(" = if ") {
        let e = t[i + 3..].trim_end_matches(';');
        return if e.len() <= 50 && t.len() + ind <= 100 {
            1
        } else {
            5
        };
    }
    let Some(args) = outer_args(t) else {
        return if t.len() + ind <= 100 { 1 } else { 2 };
    };
    if args.len() <= 60 && t.len() + ind <= 100 {
        return 1;
    }
    let mut n = 2;
    for a in top_args(args) {
        match a.strip_prefix("&[").or_else(|| a.strip_prefix('[')) {
            Some(inner) if a.len() > 60 => n += 2 + inner.len().div_ceil(100 - (ind + 8)),
            _ => n += 1,
        }
    }
    n
}

/// The text between the parentheses of a statement's first call.
fn outer_args(t: &str) -> Option<&str> {
    let i = t.find('(')?;
    let mut depth = 0usize;
    for (j, c) in t[i..].char_indices() {
        match c {
            '(' | '[' | '{' => depth += 1,
            ')' | ']' | '}' => {
                depth -= 1;
                if depth == 0 {
                    return Some(&t[i + 1..i + j]);
                }
            }
            _ => {}
        }
    }
    None
}

/// `a` split at its top-level commas, each part trimmed.
fn top_args(a: &str) -> Vec<&str> {
    let mut out = Vec::new();
    let (mut depth, mut from) = (0usize, 0);
    for (i, c) in a.char_indices() {
        match c {
            '(' | '[' | '{' => depth += 1,
            ')' | ']' | '}' => depth = depth.saturating_sub(1),
            ',' if depth == 0 => {
                out.push(a[from..i].trim());
                from = i + 1;
            }
            _ => {}
        }
    }
    if !a[from..].trim().is_empty() {
        out.push(a[from..].trim());
    }
    out
}

/// `t`, one outlined template's lines, cut into functions of at most about
/// [`SPLIT_LINES`] estimated lines when it is longer: each run of the
/// top-level `match word & MASK` arms becomes `NAME_K` with the same
/// prelude, and `NAME` matches the same mask and calls the part that holds
/// the arm. rustc's memory and time grow faster than a function's length,
/// and the largest templates (the `F7` group in 64-bit mode, 56,000 lines)
/// made one crate need over 13 GB to compile. An arm is never cut, and its
/// statements are the same whichever part holds it.
fn split(t: &[Line]) -> Vec<Line> {
    let raw = |l: &Line| match l {
        Line::Raw(r) => Some(r.clone()),
        Line::Stmt(_) => None,
    };
    if t.iter().map(est_lines).sum::<usize>() <= SPLIT_LINES {
        return t.to_vec();
    }
    let Some(sig) = t
        .iter()
        .position(|l| raw(l).is_some_and(|r| r.starts_with("pub fn ")))
    else {
        return t.to_vec();
    };
    let Some(m) = t
        .iter()
        .position(|l| raw(l).is_some_and(|r| r.starts_with("match word & ")))
    else {
        return t.to_vec();
    };
    let Some(sigl) = raw(&t[sig]) else {
        return t.to_vec();
    };
    let Some(name) = sigl
        .strip_prefix("pub fn ")
        .and_then(|r| r.split_once('('))
        .map(|(n, _)| n.to_string())
    else {
        return t.to_vec();
    };
    // The arms: (pattern, first line, one past the last line).
    let mut arms: Vec<(String, usize, usize)> = Vec::new();
    let mut i = m + 1;
    loop {
        let Some(l) = t.get(i).and_then(raw) else {
            return t.to_vec();
        };
        if l == "_ => unreachable!()," {
            break;
        }
        let Some(p) = l.strip_suffix(" => {").filter(|p| p.starts_with("0x")) else {
            return t.to_vec();
        };
        let start = i;
        i += 1;
        while i < t.len() && raw(&t[i]).as_deref() != Some("}") {
            i += 1;
        }
        arms.push((p.to_string(), start, i + 1));
        i += 1;
    }
    if arms.len() < 2 || t[i + 1..].iter().any(|l| raw(l).as_deref() != Some("}")) {
        return t.to_vec();
    }
    let prelude = &t[sig + 1..m];
    let mut parts: Vec<Vec<usize>> = vec![Vec::new()];
    let mut size = 0;
    for (k, (_, a, b)) in arms.iter().enumerate() {
        let n: usize = t[*a..*b].iter().map(est_lines).sum();
        if size > 0 && size + n > SPLIT_LINES {
            parts.push(Vec::new());
            size = 0;
        }
        parts.last_mut().unwrap_or_else(|| unreachable!()).push(k);
        size += n;
    }
    let mut out: Vec<Line> = t[..=sig].to_vec();
    out.push(t[m].clone());
    for (n, part) in parts.iter().enumerate() {
        let pats: Vec<&str> = part.iter().map(|&k| arms[k].0.as_str()).collect();
        out.push(Line::Raw(format!(
            "{} => {name}_{n}(word, b, st),",
            pats.join(" | ")
        )));
    }
    for l in ["_ => unreachable!(),", "}", "}"] {
        out.push(Line::Raw(l.into()));
    }
    for (n, part) in parts.iter().enumerate() {
        out.push(Line::Raw(String::new()));
        out.push(Line::Raw(format!("/// Part {n} of [`{name}`].")));
        out.push(Line::Raw(sigl.replacen(
            &format!("pub fn {name}("),
            &format!("fn {name}_{n}("),
            1,
        )));
        out.extend(prelude.iter().cloned());
        out.push(t[m].clone());
        for &k in part {
            out.extend(t[arms[k].1..arms[k].2].iter().cloned());
        }
        for l in ["_ => unreachable!(),", "}", "}"] {
            out.push(Line::Raw(l.into()));
        }
    }
    out
}

/// How many crates the templates of each map are split over, 32-bit and
/// 64-bit mode (`cpus/x86/templates/<bits>-<map>-<k>`). The counts are
/// fixed so that regenerating never adds or drops a crate; raise one (and
/// add the crates to `cpus/x86/Cargo.toml`) when its crates grow past about
/// 3 MB of source. rustc's memory grows faster than a crate's size: all
/// templates in one crate needed over 13 GB to compile.
const CHUNKS: &[(&str, usize, usize)] = &[
    ("base", 3, 4),
    ("m0f", 3, 4),
    ("m0f38", 1, 1),
    ("m0f3a", 1, 1),
    ("v0f", 3, 3),
    ("v0f38", 2, 2),
    ("v0f3a", 1, 1),
];

/// The number of crates of map `class` in the current mode.
fn chunks(class: &str) -> usize {
    let long = MODE.with(std::cell::Cell::get) == Mode::Long;
    CHUNKS
        .iter()
        .find(|(c, _, _)| *c == class)
        .map_or(1, |&(_, a, b)| if long { b } else { a })
}

/// `32` or `64`, the current mode in the templates' crate names.
fn bits() -> &'static str {
    if MODE.with(std::cell::Cell::get) == Mode::Long {
        "64"
    } else {
        "32"
    }
}

/// The folder of crate `k` of map `class`, from the repository root.
fn chunk_dir(class: &str, k: usize) -> String {
    format!("cpus/x86/templates/{}-{class}-{k}", bits())
}

/// The Rust name of crate `k` of map `class`.
fn chunk_crate(class: &str, k: usize) -> String {
    format!("relift_cpu_x86_t{}_{class}_{k}", bits())
}

/// The crate of each template of `ok` (by index), within its map: in order,
/// by the length of its code, so that each crate holds about as much.
fn assign(ok: &[(Op, String)]) -> Vec<usize> {
    let mut out = vec![0; ok.len()];
    for class in &CLASSES[1..] {
        let n = chunks(class);
        let mine: Vec<usize> = (0..ok.len())
            .filter(|&i| class_of(&ok[i].0) == *class)
            .collect();
        let total: usize = mine.iter().map(|&i| ok[i].1.len()).sum::<usize>().max(1);
        let mut before = 0;
        for &i in &mine {
            let size = ok[i].1.len();
            out[i] = ((before + size / 2) * n / total).min(n - 1);
            before += size;
        }
    }
    out
}

/// The template names of the current mode (`encoding.rs` or
/// `encoding64.rs` of `relift-cpu-x86-rt`).
fn render_encoding(ok: &[(Op, stage::Template)]) -> String {
    let mut out = String::from(HEADER);
    if bits() == "64" {
        out.push_str("//!\n//! The 64-bit mode templates.\n");
    }
    out.push_str("\n#![allow(non_snake_case)]\n\n/// The templates.\n#[derive(Clone, Copy, Debug, PartialEq, Eq)]\npub enum Encoding {\n");
    for (o, _) in ok {
        let _ = writeln!(out, "    /// `{}`.\n    {},", o.name(), o.name());
    }
    out.push_str("}\n");
    out
}

/// The lifter's dispatch to the templates of the current mode
/// (`cpus/x86/src/lift/generated{,64}/mod.rs`).
fn render_dispatch(ok: &[(Op, String)]) -> String {
    let at = assign(ok);
    let mut out = String::from(HEADER);
    if bits() == "64" {
        out.push_str("//!\n//! The 64-bit mode templates.\n");
    }
    out.push_str(
        "\n/// The template of `code` in map `map` (0 one-byte, 1 0F, 2 0F 38, 3 0F 3A).\n",
    );
    out.push_str("pub(super) fn template(map: u8, code: u8) -> Option<super::GenFn> {\n    Some(match (map, code) {\n");
    for (i, (o, _)) in ok.iter().enumerate() {
        let _ = writeln!(
            out,
            "        ({}, {:#04x}) => {}::{},",
            o.map as u8 | if o.vex { 4 } else { 0 },
            o.code,
            chunk_crate(class_of(o), at[i]),
            o.name()
        );
    }
    out.push_str("        _ => return None,\n    })\n}\n");
    out
}

/// `lib.rs` of crate `k` of map `class`: its templates of `ok`, each in
/// crate `at[i]` (from [`assign`]).
fn render_chunk(ok: &[(Op, String)], at: &[usize], class: &str, k: usize) -> String {
    let long = bits() == "64";
    let mut out = String::from(HEADER);
    let _ = writeln!(
        out,
        "//!\n//! Part {k} of the {} templates of map `{class}`; `relift-cpu-x86` dispatches to them.",
        if long { "64-bit mode" } else { "32-bit" }
    );
    out.push_str("\n#![allow(non_snake_case, unused, clippy::all)]\n\nuse relift_ir::{BinOp, Builder, CmpOp, Order, UnOp, Width};\n\n");
    out.push_str(if long {
        "use relift_cpu_x86_rt::lift::encoding64::Encoding;\n"
    } else {
        "use relift_cpu_x86_rt::lift::encoding::Encoding;\n"
    });
    out.push_str("use relift_cpu_x86_rt::lift::rt::{self, LiftError, St, Target};\n");
    out.push_str(if long {
        "use relift_cpu_x86_rt::regs64 as regs;\n\n"
    } else {
        "use relift_cpu_x86_rt::regs;\n\n"
    });
    let _ = writeln!(out, "use {} as xh;\n", shared_crate());
    for (i, (o, code)) in ok.iter().enumerate() {
        if class_of(o) == class && at[i] == k {
            out.push_str(code);
            out.push('\n');
        }
    }
    out
}

/// `t`, one template as the evaluator wrote it, as the template crates
/// hold it: flattened, public, and with the paths of the template runtime.
fn prepare(t: &stage::Template) -> Vec<Line> {
    let long = bits() == "64";
    let sys = cut::system();
    let fix = |x: &str| -> String {
        let x = x
            .replace("pub(super) fn ", "pub fn ")
            .replace("crate::", "relift_cpu_x86_rt::");
        if sys {
            x.replace("LiftError::Undefined(ENC)", "LiftError::UndefinedSys(ENC)")
                .replace(
                    "LiftError::Unsupported(ENC)",
                    "LiftError::UnsupportedSys(ENC)",
                )
        } else if long {
            x.replace("LiftError::Undefined(ENC)", "LiftError::Undefined64(ENC)")
                .replace(
                    "LiftError::Unsupported(ENC)",
                    "LiftError::Unsupported64(ENC)",
                )
        } else {
            x
        }
    };
    flatten(t)
        .iter()
        .map(|l| match l {
            Line::Raw(r) => Line::Raw(fix(r)),
            Line::Stmt(s) if sys => Line::Stmt(fix_stmt_sys(s, &fix)),
            Line::Stmt(s) => Line::Stmt(fix_stmt(s, &fix, long)),
        })
        .collect()
}

/// `s` with `fix` applied to its text, call paths and atoms, and with
/// 64-bit mode's error kinds when `long`.
fn fix_stmt(s: &Stmt, fix: &dyn Fn(&str) -> String, long: bool) -> Stmt {
    match s {
        Stmt::Throw(k) if long => Stmt::Throw(match *k {
            "Undefined" => "Undefined64",
            "Unsupported" => "Unsupported64",
            k => k,
        }),
        Stmt::If(c, inner) => Stmt::If(fix_ex(c, fix), Box::new(fix_stmt(inner, fix, long))),
        _ => s.map(&mut |e| fix_leaf(e, fix)),
    }
}

/// `s` with `fix` applied as [`fix_stmt`] does, and the system set's
/// error kinds.
fn fix_stmt_sys(s: &Stmt, fix: &dyn Fn(&str) -> String) -> Stmt {
    match s {
        Stmt::Throw(k) => Stmt::Throw(match *k {
            "Undefined" => "UndefinedSys",
            "Unsupported" => "UnsupportedSys",
            k => k,
        }),
        Stmt::If(c, inner) => Stmt::If(fix_ex(c, fix), Box::new(fix_stmt_sys(inner, fix))),
        _ => s.map(&mut |e| fix_leaf(e, fix)),
    }
}

fn fix_ex(e: &Ex, fix: &dyn Fn(&str) -> String) -> Ex {
    e.map(&mut |x| fix_leaf(x, fix))
}

fn fix_leaf(e: &Ex, fix: &dyn Fn(&str) -> String) -> Option<Ex> {
    match e {
        Ex::Atom(a) => Some(ir::atom(fix(a))),
        Ex::Text(t) => Some(Ex::Text(fix(t).into())),
        Ex::Call(n, args) => Some(Ex::Call(
            fix(n).into(),
            args.iter().map(|a| fix_ex(a, fix)).collect(),
        )),
        _ => None,
    }
}

/// The templates of `ok` prepared, with the runs they repeat moved into
/// the shared crate's helpers, and that crate's `lib.rs`.
/// The shared crate's helpers, as IR lines, and its `lib.rs` up to them.
type Helpers = (String, Vec<Vec<Line>>);

fn outlined(ok: &[(Op, stage::Template)]) -> (Vec<(Op, String)>, Vec<Vec<Line>>, Helpers) {
    let codes: Vec<Vec<Line>> = ok.iter().map(|(_, t)| prepare(t)).collect();
    let o = outline::outline(&codes);
    eprintln!("{} shared helpers", o.count);
    let long = bits() == "64";
    let mut lib = String::from(HEADER);
    let _ = writeln!(
        lib,
        "//!\n//! The statements the {} templates share, one function per run that\n//! recurs (`cpus/x86/gen/src/outline.rs`).",
        if long { "64-bit mode" } else { "32-bit" }
    );
    lib.push_str("\n#![allow(non_snake_case, unused, clippy::all)]\n\nuse relift_ir::{BinOp, Builder, CmpOp, Order, UnOp, Value, Width};\n\n");
    lib.push_str("use relift_cpu_x86_rt::lift::rt::{self, St, Target};\n");
    lib.push_str(if long {
        "use relift_cpu_x86_rt::regs64 as regs;\n\n"
    } else {
        "use relift_cpu_x86_rt::regs;\n\n"
    });
    let ok = ok
        .iter()
        .map(|(op, _)| *op)
        .zip(o.codes.iter().map(|c| stage::render(c)))
        .collect();
    (ok, o.codes, (lib, o.helpers))
}

/// The Rust name of the current mode's shared crate.
fn shared_crate() -> String {
    format!("relift_cpu_x86_t{}_shared", bits())
}

/// `Cargo.toml` of crate `k` of map `class`, or of the shared crate for
/// `class` `shared`.
fn render_manifest(class: &str, k: usize) -> String {
    let long = bits() == "64";
    let (name, what, shared) = if class == "shared" {
        (
            shared_crate().replace('_', "-"),
            format!(
                "The statements the {} templates of relift-cpu-x86 share",
                if long { "64-bit mode" } else { "32-bit" }
            ),
            String::new(),
        )
    } else {
        (
            chunk_crate(class, k).replace('_', "-"),
            format!(
                "Part {k} of the {} templates of map {class} of relift-cpu-x86",
                if long { "64-bit mode" } else { "32-bit" }
            ),
            format!(
                "{} = {{ workspace = true }}\n",
                shared_crate().replace('_', "-")
            ),
        )
    };
    format!(
        "# Generated by relift-cpu-x86-gen (cpus/x86/gen/README.md); do not edit.\n\
         [package]\n\
         name = \"{name}\"\n\
         description = \"{what}, generated from the MIT Sail x86 model\"\n\
         version.workspace = true\n\
         edition.workspace = true\n\
         license.workspace = true\n\
         repository.workspace = true\n\
         publish.workspace = true\n\
         \n\
         [package.metadata.relift]\n\
         band = \"2\"\n\
         \n\
         [lib]\n\
         test = false\n\
         doctest = false\n\
         \n\
         [dependencies]\n\
         relift-cpu-x86-rt = {{ workspace = true }}\n\
         {shared}\
         relift-ir = {{ workspace = true }}\n\
         \n\
         [lints]\n\
         workspace = true\n"
    )
}

/// The files of the system set: one crate `templates/32-sys` without
/// shared helpers, its names (`encoding_sys.rs`) and the lifter's dispatch
/// (`lift/generated_sys`).
fn render_sys(ok: &[(Op, stage::Template)]) -> Result<Vec<(String, String)>, String> {
    let dir = "cpus/x86/templates/32-sys";
    let path = format!("{dir}/src/lib.rs");
    let mut pass = relift_sail::tables::Pass::new(&tables::SPEC, &path);
    let mut out = String::from(HEADER);
    out.push_str("//!\n//! The system set: CPL 0 templates of the privileged and segment\n//! instructions; `relift-cpu-x86` tries them first in system mode.\n");
    out.push_str("\n#![allow(non_snake_case, unused, clippy::all)]\n\nuse relift_ir::{BinOp, Builder, CmpOp, Order, UnOp, Width};\n\n");
    out.push_str("use relift_cpu_x86_rt::lift::encoding_sys::Encoding;\n");
    out.push_str("use relift_cpu_x86_rt::lift::rt::{self, LiftError, St, Target};\n");
    out.push_str("use relift_cpu_x86_rt::regs;\n\n");
    let mut disp = String::from(HEADER);
    disp.push_str("//!\n//! The system set.\n");
    disp.push_str("\n/// The template of `code` in map `map` (0 one-byte, 1 0F).\n");
    disp.push_str("pub(super) fn template(map: u8, code: u8) -> Option<super::GenFn> {\n    Some(match (map, code) {\n");
    for (o, t) in ok {
        out.push_str(&stage::render(&pass.template(&split(&prepare(t)))?));
        out.push('\n');
        let _ = writeln!(
            disp,
            "        ({}, {:#04x}) => relift_cpu_x86_t32_sys::{},",
            o.map as u8,
            o.code,
            o.name()
        );
    }
    disp.push_str("        _ => return None,\n    })\n}\n");
    let mut enc = String::from(HEADER);
    enc.push_str("//!\n//! The system set's templates.\n");
    enc.push_str("\n#![allow(non_snake_case)]\n\n/// The templates.\n#[derive(Clone, Copy, Debug, PartialEq, Eq)]\npub enum Encoding {\n");
    for (o, _) in ok {
        let _ = writeln!(enc, "    /// `{}`.\n    {},", o.name(), o.name());
    }
    enc.push_str("}\n");
    let manifest = render_manifest("base", 0)
        .replace("relift-cpu-x86-t32-base-0", "relift-cpu-x86-t32-sys")
        .replace(
            "Part 0 of the 32-bit templates of map base of relift-cpu-x86",
            "The CPL 0 system templates of relift-cpu-x86",
        )
        .replace("relift-cpu-x86-t32-shared = { workspace = true }\n", "");
    Ok(vec![
        ("cpus/x86/src/lift/generated_sys/mod.rs".into(), disp),
        ("cpus/x86/rt/src/lift/encoding_sys.rs".into(), enc),
        (path.clone(), pass.finish(&out)),
        (format!("{dir}/Cargo.toml"), manifest),
    ])
}

/// Every file of the current mode's templates, as (path from the
/// repository root, text).
fn render_all(ok: &[(Op, stage::Template)]) -> Result<Vec<(String, String)>, String> {
    if cut::system() {
        return render_sys(ok);
    }
    let set = if bits() == "64" {
        "generated64"
    } else {
        "generated"
    };
    let enc = if bits() == "64" {
        "encoding64"
    } else {
        "encoding"
    };
    let (shaped, lines, (mut lib, helpers)) = outlined(ok);
    // Crates are assigned by the whole templates' sizes; the split parts
    // stay in their template's crate.
    let at = assign(&shaped);
    let cut: Vec<Vec<Line>> = lines.iter().map(|l| split(l)).collect();
    let sdir = format!("cpus/x86/templates/{}-shared", bits());
    let mut pass = relift_sail::tables::Pass::new(&tables::SPEC, &format!("{sdir}/src/lib.rs"));
    for h in &helpers {
        lib.push_str(&stage::render(&pass.template(h)?));
        lib.push('\n');
    }
    let lib = pass.finish(&lib);
    let mut out = vec![
        (
            format!("cpus/x86/src/lift/{set}/mod.rs"),
            render_dispatch(&shaped),
        ),
        (
            format!("cpus/x86/rt/src/lift/{enc}.rs"),
            render_encoding(ok),
        ),
        (format!("{sdir}/src/lib.rs"), lib),
        (format!("{sdir}/Cargo.toml"), render_manifest("shared", 0)),
    ];
    for class in &CLASSES[1..] {
        for k in 0..chunks(class) {
            let dir = chunk_dir(class, k);
            let path = format!("{dir}/src/lib.rs");
            let mut pass = relift_sail::tables::Pass::new(&tables::SPEC, &path);
            let mut mine: Vec<(Op, String)> = Vec::new();
            for (i, (o, _)) in shaped.iter().enumerate() {
                if class_of(o) == *class && at[i] == k {
                    mine.push((*o, stage::render(&pass.template(&cut[i])?)));
                }
            }
            let text = render_chunk(&mine, &vec![k; mine.len()], class, k);
            out.push((path, pass.finish(&text)));
            out.push((format!("{dir}/Cargo.toml"), render_manifest(class, k)));
        }
    }
    Ok(out)
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().collect();
    let usage = || {
        eprintln!(
            "usage: relift-cpu-x86-gen parse|gen SAIL_LIB MODEL_DIR | try SAIL_LIB MODEL_DIR OPCODE..."
        );
        ExitCode::from(2)
    };
    if args.len() < 4 {
        return usage();
    }

    let arg = match args[1].strip_suffix("-sys") {
        Some(c) => {
            cut::SYSTEM.with(|s| s.set(true));
            c.to_string()
        }
        None => args[1].clone(),
    };
    let cmd = match arg.strip_suffix("64") {
        Some(c) => {
            MODE.with(|m| m.set(Mode::Long));
            c.to_string()
        }
        None => arg.clone(),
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
        "kat" | "kat-fp" | "kat-avx" => {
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
            if cmd == "kat-avx" {
                for class in kat_avx::CLASSES {
                    let text = if long {
                        kat_avx64::run(runner, class, &len_of)
                    } else {
                        kat_avx::run(runner, class, &len_of)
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
                return ExitCode::SUCCESS;
            }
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
            let files = match render_all(&ok) {
                Ok(f) => f,
                Err(e) => {
                    eprintln!("{e}");
                    return ExitCode::FAILURE;
                }
            };
            for (rel, text) in files {
                let p = Path::new(out).join(rel);
                if let Err(e) = relift_cache::write_if_changed(&p, text.as_bytes()) {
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

/// The CPU that ran the vectors, for a vector file's header:
/// `RELIFT_KAT_CPU` when the runner runs elsewhere (over ssh), else this
/// machine's `/proc/cpuinfo` model name.
pub(crate) fn runner_cpu() -> String {
    if let Ok(c) = std::env::var("RELIFT_KAT_CPU")
        && !c.is_empty()
    {
        return c;
    }
    std::fs::read_to_string("/proc/cpuinfo")
        .ok()
        .and_then(|t| {
            t.lines()
                .find(|l| l.starts_with("model name"))
                .and_then(|l| l.split_once(':'))
                .map(|(_, v)| v.trim().to_string())
        })
        .unwrap_or_else(|| "an unknown CPU".into())
}

#[cfg(test)]
mod tests {
    use super::est_text;

    #[test]
    fn estimates_match_rustfmt_on_template_statements() {
        // Each with the line count rustfmt gave it in an arm (indent 12).
        let cases: &[(&str, usize)] = &[
            ("v[3] = b.bin(BinOp::Add, v[1], v[2]);", 1),
            ("if s_bool[2] { return Err(LiftError::Undefined(ENC)); }", 3),
            (
                "let a560 = { let k = b.konst(Width::new(64), 0u128); b.add(v[559], k) };",
                4,
            ),
            (
                "v[74] = if s_bool[69] { st.load(b, v[73], 8, None) } else { b.konst(Width::new(8), 0) };",
                5,
            ),
            (
                "xh::h1382(b, st, w, &mut s_u128, &[9, 10, 11, 12, 13], &mut v, &[14, 15]);",
                9,
            ),
            (
                "xh::h744(b, st, &mut s_u128, &[20, 9, 23], &mut s_i128, &[21, 22], &mut s_bool, &[24, 25, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40]);",
                12,
            ),
        ];
        for (t, n) in cases {
            assert_eq!(est_text(t, 12), *n, "{t}");
        }
    }
}
