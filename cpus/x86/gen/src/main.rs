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
//! relift-cpu-x86-gen split FILE...
//! relift-cpu-x86-gen tables FILE...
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
use relift_sail::model::Model;
use relift_sail::stage::{self, Form};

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
    if class == "mod" {
        return Ok(render_dispatch(&ok));
    }
    let ok: Vec<(Op, String)> = ok.iter().map(|(o, c)| (*o, prepare(c))).collect();
    Ok((0..chunks(class))
        .map(|k| render_chunk(&ok, class, k))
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
            (m + 1).next_power_of_two()
        ));
    }
    for (ty, m) in &smax {
        out.push_str(&format!(
            "    let mut s_{ty}: Vec<{ty}> = vec![Default::default(); {}];\n",
            (m + 1).next_power_of_two()
        ));
    }
    out.push_str(&body);
    out
}

/// `text`, a formatted file of templates, with each template longer than
/// [`SPLIT_LINES`] cut by [`split`]. A template starts at its doc comment
/// before a line `pub fn ` and ends at the line `}`.
fn split_file(text: &str) -> String {
    let mut out = String::with_capacity(text.len() + text.len() / 64);
    let mut cur = String::new();
    let mut inside = false;
    for line in text.lines() {
        if !inside && line.starts_with("pub fn ") {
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
    let Some(sig) = lines.iter().position(|l| l.starts_with("pub fn ")) else {
        return code.to_string();
    };
    let Some(m) = lines
        .iter()
        .position(|l| l.starts_with("    match word & "))
    else {
        return code.to_string();
    };
    let Some(name) = lines[sig]
        .strip_prefix("pub fn ")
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
        if let Some(first) = l.strip_prefix("        ").filter(|p| p.starts_with("0x")) {
            let start = i;
            let mut p = first.to_string();
            while !p.ends_with(" => {") {
                i += 1;
                match lines.get(i).and_then(|c| c.strip_prefix("        | ")) {
                    Some(c) => {
                        p.push_str(" | ");
                        p.push_str(c);
                    }
                    None => return code.to_string(),
                }
            }
            let p = p.trim_end_matches(" => {");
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
        out.push_str(&lines[sig].replacen(
            &format!("pub fn {name}("),
            &format!("fn {name}_{n}("),
            1,
        ));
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
fn render_encoding(ok: &[(Op, String)]) -> String {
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

/// `lib.rs` of crate `k` of map `class`: its templates of `ok`.
fn render_chunk(ok: &[(Op, String)], class: &str, k: usize) -> String {
    let long = bits() == "64";
    let at = assign(ok);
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

/// `code`, one template as the evaluator wrote it, as the template crates
/// hold it: flattened, public, and with the paths of the template runtime.
fn prepare(code: &str) -> String {
    let mut code = flatten(&code.replace("st: &mut St)", "st: &mut St<'_>)"))
        .replace("pub(super) fn ", "pub fn ")
        .replace("crate::", "relift_cpu_x86_rt::");
    if bits() == "64" {
        code = code
            .replace("LiftError::Undefined(ENC)", "LiftError::Undefined64(ENC)")
            .replace(
                "LiftError::Unsupported(ENC)",
                "LiftError::Unsupported64(ENC)",
            );
    }
    code
}

/// The templates of `ok` prepared, with the runs they repeat moved into
/// the shared crate's helpers, and that crate's `lib.rs`.
fn outlined(ok: &[(Op, String)]) -> (Vec<(Op, String)>, String) {
    let codes: Vec<String> = ok.iter().map(|(_, c)| prepare(c)).collect();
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
    lib.push_str(&o.helpers);
    let ok = ok.iter().map(|(op, _)| *op).zip(o.codes).collect();
    (ok, lib)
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

/// Every file of the current mode's templates, as (path from the
/// repository root, text).
fn render_all(ok: &[(Op, String)]) -> Vec<(String, String)> {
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
    let (shaped, lib) = outlined(ok);
    let sdir = format!("cpus/x86/templates/{}-shared", bits());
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
            out.push((format!("{dir}/src/lib.rs"), render_chunk(&shaped, class, k)));
            out.push((format!("{dir}/Cargo.toml"), render_manifest(class, k)));
        }
    }
    out
}

/// A rewrite of one formatted file: its path and text to the new text.
type Pass = fn(&str, &str) -> Result<String, String>;

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().collect();
    let usage = || {
        eprintln!(
            "usage: relift-cpu-x86-gen parse|gen SAIL_LIB MODEL_DIR | try SAIL_LIB MODEL_DIR OPCODE..."
        );
        ExitCode::from(2)
    };
    let pass: Option<Pass> = match args.get(1).map(String::as_str) {
        Some("split") => Some(|_, t| Ok(split_file(t))),
        Some("tables") => Some(tables::tables),
        _ => None,
    };
    if let Some(pass) = pass {
        for path in &args[2..] {
            let text = match std::fs::read_to_string(path) {
                Ok(t) => t,
                Err(e) => {
                    eprintln!("{path}: {e}");
                    return ExitCode::FAILURE;
                }
            };
            let text = match pass(path, &text) {
                Ok(t) => t,
                Err(e) => {
                    eprintln!("{e}");
                    return ExitCode::FAILURE;
                }
            };
            if let Err(e) = relift_cache::write_if_changed(Path::new(path), text.as_bytes()) {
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
            for (rel, text) in render_all(&ok) {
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
