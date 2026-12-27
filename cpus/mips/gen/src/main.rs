//! `relift-cpu-mips-gen`: generates a MIPS profile's decode table and
//! lifting templates from sail-cheri-mips's MIPS model plus the profile's
//! overlay (`vr4300.sail`, `r3000a.sail`), with the shared Sail frontend
//! (`relift-sail`).
//!
//! Usage: `relift-cpu-mips-gen gen SAIL_LIB MODEL_SRC OVERLAY OUT`, where
//! OUT is `decode` or one of the profile's template classes (`int`, `ldst`,
//! `branch`, `system`, `cop1` for the VR4300), or `try SAIL_LIB MODEL_SRC
//! OVERLAY NAME...`.

mod cut;
mod flat;
mod profile;

use std::collections::HashMap;
use std::fmt::Write as _;
use std::process::ExitCode;

use relift_sail::model::Model;
use relift_sail::stage::{self, Form};

use cut::Mips;
use profile::Profile;

/// The model files the generator reads, in load order.
const SRC_FILES: &[&str] = &[
    "notrace.sail",
    "prelude.sail",
    "mips_prelude.sail",
    "mips_tlb.sail",
    "mips_wrappers.sail",
    "mips_ast_decl.sail",
    "mips_insts.sail",
    "mips_ri.sail",
    "mips_epilogue.sail",
];

/// The `$ifdef` names the model is read with: the implicit-width
/// `sign_extend` and `zero_extend` signatures.
const DEFINES: &[&str] = &["FEATURE_IMPLICITS"];

/// The decode group the generator builds from the model's `decode` clauses.
const GROUP: &str = "__DecodeMIPS";

/// One encoding: a decode clause with a bit pattern.
struct Enc {
    /// The Rust name: the mnemonic in camel case.
    name: String,
    mnemonic: &'static str,
    class: &'static str,
    mask: u32,
    value: u32,
}

impl Form for Enc {
    fn name(&self) -> String {
        self.name.clone()
    }
    fn mask(&self) -> u64 {
        u64::from(self.mask)
    }
    fn value(&self) -> u64 {
        u64::from(self.value)
    }
    fn group(&self) -> Option<&'static str> {
        Some(GROUP)
    }
    /// Every word with the encoding's fixed bits decodes to it: `load`
    /// checks that no two clauses share a word.
    fn reachable(&self, _known: u64, _value: u64) -> bool {
        true
    }
}

/// `COP1.S` as `Cop1S`, `BC1FL` as `Bc1fl`.
fn rust_name(mnemonic: &str) -> String {
    mnemonic
        .split('.')
        .map(|p| {
            let mut c = p.chars();
            c.next()
                .map(|f| f.to_ascii_uppercase().to_string() + &c.as_str().to_ascii_lowercase())
                .unwrap_or_default()
        })
        .collect()
}

/// The text after the first parenthesis group of `rest` at depth 0 and the
/// group itself: a decode clause's pattern and its body.
fn split_pattern(rest: &str) -> Option<(&str, &str)> {
    let mut depth = 0i32;
    for (i, c) in rest.bytes().enumerate() {
        match c {
            b'(' => depth += 1,
            b')' => {
                depth -= 1;
                if depth == 0 {
                    return Some((&rest[..=i], &rest[i + 1..]));
                }
            }
            _ => {}
        }
    }
    None
}

/// The AST constructor a decode clause body builds: `X` in `Some(X(..))`.
fn constructor(body: &str) -> String {
    let inner = body.strip_prefix("Some(").unwrap_or(body);
    inner
        .split(|c: char| c == '(' || c.is_whitespace())
        .next()
        .unwrap_or_default()
        .to_string()
}

/// Copies the model's `decode` clauses into one group whose bodies run
/// `execute` through the overlay's `mips_run`, with the model's synonym
/// field types spelled as bit vectors, and gives each clause's constructor.
fn build_group(m: &mut Model, profile: &Profile) -> Vec<String> {
    let raws = m.funcs.get("decode").cloned().unwrap_or_default();
    let mut text = String::new();
    let mut ctors = Vec::new();
    for raw in &raws {
        let Some(rest) = raw.strip_prefix("function clause decode") else {
            continue;
        };
        let Some((pat, after)) = split_pattern(rest) else {
            continue;
        };
        let mut pat = pat.to_string();
        for (syn, w) in [("regno", 5), ("IntRegEnc", 5), ("imm16", 16)] {
            pat = pat.replace(&format!(": {syn}"), &format!(": bits({w})"));
        }
        let body = after.trim_start().strip_prefix('=').unwrap_or("").trim();
        let ctor = constructor(body);
        if !profile.keeps_clause(&ctor, body) {
            continue;
        }
        ctors.push(ctor);
        let _ = write!(text, "function clause {GROUP} {pat} = mips_run({body})\n\n");
    }
    m.load_text(&text);
    ctors
}

fn load(lib: &str, src: &str, overlay: &str) -> Result<(Model, Vec<Enc>), String> {
    let profile = cut::profile();
    let mut m = Model::load_defined(lib.as_ref(), src.as_ref(), SRC_FILES, DEFINES)
        .map_err(|e| e.to_string())?;
    let mut replaced = Vec::new();
    for path in overlay.split(',') {
        replaced.extend(
            m.load_overlay(path.as_ref())
                .map_err(|e| format!("{path}: {e}"))?,
        );
    }
    if replaced.is_empty() {
        return Err("the overlay replaces no function".into());
    }
    let stale: Vec<&str> = m
        .patched
        .iter()
        .filter(|(_, n)| *n == 0)
        .map(|(p, _)| p.as_str())
        .collect();
    if !stale.is_empty() {
        return Err(format!("overlay lines that change nothing: {stale:?}"));
    }
    let ctors = build_group(&mut m, profile);
    let mut seen: HashMap<String, usize> = HashMap::new();
    let mut encs: Vec<Enc> = Vec::new();
    for p in stage::clauses(&m, GROUP, 32) {
        let ctor = ctors.get(p.index).cloned().unwrap_or_default();
        let k = seen.entry(ctor.clone()).or_default();
        let (mnemonic, class) = profile
            .mnemonics
            .iter()
            .find(|(c, _, _)| *c == ctor)
            .and_then(|(_, ns, class)| ns.get(*k).map(|n| (*n, *class)))
            .ok_or_else(|| format!("decode clause {} of {ctor} has no mnemonic", *k + 1))?;
        *k += 1;
        if let Some(o) = encs
            .iter()
            .find(|o| (u64::from(o.value) ^ p.value) & u64::from(o.mask) & p.mask == 0)
        {
            return Err(format!("{mnemonic} and {} share words", o.mnemonic));
        }
        encs.push(Enc {
            name: rust_name(mnemonic),
            mnemonic,
            class,
            mask: p.mask as u32,
            value: p.value as u32,
        });
    }
    for (ctor, ns, _) in profile.mnemonics {
        if seen.get(*ctor).copied().unwrap_or(0) != ns.len() {
            return Err(format!(
                "{ctor}: the model's clauses and the mnemonics differ"
            ));
        }
    }
    Ok((m, encs))
}

/// The header of every generated file.
fn header(p: &Profile) -> String {
    format!(
        "//! Generated by relift-cpu-mips-gen from sail-cheri-mips 13a9c3fb0c3f8d320d4f4650a63d23d3a8b12724,\n\
         //! the Sail library at c44944f11b71e5c9bd4b30cdbf79ea32f6dcf456 and the {} overlay\n\
         //! `cpus/mips/gen/{}.sail`. Do not edit; see `cpus/mips/gen/README.md` to regenerate.\n\
         //! Derived from sail-cheri-mips (BSD-2-Clause, see `NOTICE-sail-cheri-mips` next to this\n\
         //! crate's manifest); the Sail library parts are BSD-2-Clause.\n",
        p.title, p.name
    )
}

fn write_table(p: &Profile, encs: &[Enc]) -> String {
    let mut s = header(p);
    let _ = writeln!(
        s,
        "\n/// A {} encoding: a decode clause of sail-cheri-mips or the overlay.",
        p.title
    );
    s.push_str("#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]\npub enum Encoding {\n");
    for e in encs {
        let _ = writeln!(s, "    /// `{}`.", e.mnemonic);
        let _ = writeln!(s, "    {},", e.name);
    }
    s.push_str("}\n\n/// The mnemonic of every encoding, in `Encoding` order.\n");
    s.push_str("pub(crate) const NAMES: &[&str] = &[\n");
    for e in encs {
        let _ = writeln!(s, "    \"{}\",", e.mnemonic);
    }
    s.push_str("];\n\n/// Every encoding with its fixed bits and template class, in the\n/// model's decode order.\n");
    s.push_str("pub(crate) static FORMS: &[(Encoding, u32, u32, &str)] = &[\n");
    for e in encs {
        let _ = writeln!(
            s,
            "    (Encoding::{}, {:#010x}, {:#010x}, \"{}\"),",
            e.name, e.mask, e.value, e.class
        );
    }
    s.push_str("];\n");
    s
}

fn write_class(
    p: &Profile,
    m: &Model,
    encs: &[Enc],
    class: &str,
    fails: &mut Vec<(String, String)>,
) -> String {
    if matches!(p.name, "mips32r2" | "mips64r2") {
        return write_user_class(p, m, encs, fails);
    }
    let mut s = header(p);
    s.push_str("\n#![allow(non_snake_case, unused, clippy::all)]\n\n");
    s.push_str("use relift_ir::{BinOp, Builder, CmpOp, UnOp, Width};\n\n");
    let r = p.module;
    let _ = write!(
        s,
        "use {r}::decode::Encoding;\nuse {r}::lift::rt::{{self, Access, Exc, St, Target}};\nuse {r}::lift::{{GenFn, LiftError}};\n\n"
    );
    let mut ok = Vec::new();
    for e in encs.iter().filter(|e| e.class == class) {
        let shard_cop2 = p.name == "r3000a" && e.name == "Cop2";
        match stage::template::<Mips>(m, e)
            .and_then(|t| flat::flatten(&t, shard_cop2).map_err(str::to_owned))
        {
            Ok(code) => {
                s.push_str(&code);
                s.push('\n');
                ok.push(e.name.clone());
            }
            Err(err) => fails.push((e.name.clone(), err)),
        }
    }
    for t in relift_sail::outline::take::<Mips>() {
        match flat::flatten(&t, false) {
            Ok(code) => {
                s.push_str(&code);
                s.push('\n');
            }
            Err(err) => fails.push(("outlined helper".into(), err.into())),
        }
    }
    s.push_str("/// The generated template of `enc`, if there is one.\npub(crate) fn template(enc: Encoding) -> Option<GenFn> {\n    Some(match enc {\n");
    for n in &ok {
        let _ = writeln!(s, "        Encoding::{n} => {n},");
    }
    s.push_str("        _ => return None,\n    })\n}\n");
    s
}

fn write_user_class(
    p: &Profile,
    m: &Model,
    encs: &[Enc],
    fails: &mut Vec<(String, String)>,
) -> String {
    let mut out = header(p);
    let unop = if p.name == "mips32r2" { "UnOp, " } else { "" };
    let module = p.module;
    let _ = write!(
        out,
        "\nuse relift_ir::{{BinOp, Builder, CmpOp, {unop}Width}};\nuse {module}::decode::Encoding;\nuse {module}::lift::{{GenFn, LiftError, rt::{{self, Exc, St, Target}}}};\n\n"
    );
    for e in encs {
        match stage::template::<Mips>(m, e) {
            Ok(t) => {
                let name = e.name.to_ascii_lowercase();
                let code = t.code.replace(
                    &format!("pub(super) fn {}(", e.name),
                    &format!("fn {name}("),
                );
                let reads_word = code.contains("w >>");
                let code = if reads_word {
                    code
                } else {
                    code.replace("word: u32", "_: u32")
                };
                for line in code.lines() {
                    let trimmed = line.trim();
                    if trimmed.starts_with("const ENC: ")
                        || trimmed.starts_with("let pc = ")
                        || (!reads_word && trimmed.starts_with("let w = "))
                    {
                        continue;
                    }
                    let line = line.replace("(w >> 0)", "w");
                    if let Some((lhs, rhs)) = line.split_once(" = (")
                        && let Some(rhs) = rhs.strip_suffix(") | 0x0u128;")
                    {
                        let _ = writeln!(out, "{lhs} = {rhs};");
                    } else {
                        let _ = writeln!(out, "{line}");
                    }
                }
                out.push('\n');
            }
            Err(err) => fails.push((e.name.clone(), err)),
        }
    }
    out.push_str(
        "pub(crate) fn template(enc: Encoding) -> Option<GenFn> {\n    Some(match enc {\n",
    );
    for e in encs {
        let _ = writeln!(
            out,
            "        Encoding::{} => {},",
            e.name,
            e.name.to_ascii_lowercase()
        );
    }
    out.push_str("    })\n}\n");
    out
}

fn real_main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.len() < 5 {
        eprintln!(
            "usage: relift-cpu-mips-gen gen|try SAIL_LIB MODEL_SRC OVERLAY[,OVERLAY...] decode|CLASS|NAME..."
        );
        return ExitCode::from(2);
    }
    let first = args[3].split(',').next().unwrap_or_default();
    let p = match std::fs::read_to_string(first)
        .map_err(|e| e.to_string())
        .and_then(|t| profile::of_overlay(&t))
    {
        Ok(p) => p,
        Err(e) => {
            eprintln!("{first}: {e}");
            return ExitCode::FAILURE;
        }
    };
    cut::set_profile(p);
    let (m, encs) = match load(&args[1], &args[2], &args[3]) {
        Ok(x) => x,
        Err(e) => {
            eprintln!("{e}");
            return ExitCode::FAILURE;
        }
    };
    match args[0].as_str() {
        "try" => {
            for n in &args[4..] {
                match encs.iter().find(|e| &e.name == n || e.mnemonic == n) {
                    None => println!("// {n}: no such {} encoding", p.title),
                    Some(e) => match stage::template::<Mips>(&m, e) {
                        Ok(t) => println!("{}", t.code),
                        Err(err) => println!("// {n}: {err}"),
                    },
                }
            }
            ExitCode::SUCCESS
        }
        "gen" => {
            let mut fails = Vec::new();
            let text = match args[4].as_str() {
                "decode" => write_table(p, &encs),
                c if p.classes.contains(&c) => write_class(p, &m, &encs, c, &mut fails),
                _ => return ExitCode::from(2),
            };
            for (n, e) in &fails {
                eprintln!("FAIL {n}: {e}");
            }
            if !fails.is_empty() {
                return ExitCode::FAILURE;
            }
            print!("{text}");
            ExitCode::SUCCESS
        }
        _ => ExitCode::from(2),
    }
}

fn main() -> ExitCode {
    std::thread::Builder::new()
        .stack_size(256 << 20)
        .spawn(real_main)
        .expect("spawns the worker thread")
        .join()
        .expect("worker finishes")
}
