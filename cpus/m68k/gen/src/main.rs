//! Generates the 68000 lifting templates in `cpus/m68k/src/lift/generated/`
//! from the m68k-sail model (`fetch-sail.sh` downloads it at the pinned
//! commit) and the relift overlays in `cpus/m68k/sail/`. Run it only to
//! regenerate; normal builds use the committed output.
//!
//! ```text
//! relift-cpu-m68k-gen gen SAIL_LIB MODEL_DIR OVERLAYS OUT_DIR
//! relift-cpu-m68k-gen tables SAIL_LIB MODEL_DIR OVERLAYS OUT_DIR
//! relift-cpu-m68k-gen try SAIL_LIB MODEL_DIR OVERLAYS WORD...
//! relift-cpu-m68k-gen stats SAIL_LIB MODEL_DIR OVERLAYS
//! ```
//!
//! `OVERLAYS` is a comma-separated list of overlay files, loaded in order
//! after the model: `cpus/m68k/sail/m68000.sail` for the 68000, followed by
//! a variant's own overlay (such as a 68070 one) for another output.
//!
//! `gen` writes the templates as code; `tables` writes the same templates
//! with their straight-line builder statements as the shared tables of
//! `relift_sail::tables` (the committed form). Both write one file per
//! opcode line (`l0.rs` to `lf.rs`), `exc.rs` for the shared exception
//! templates and `mod.rs` with the form table.
//!
//! Forms: the opcode space starts as the 16 lines (mask 0xF000); a form
//! whose template needs more fixed bits (an `ea` constructor chosen by the
//! mode field, a size that must be concrete) is split on exactly those
//! bits, recursively, so every form is one mask/value pair and the forms
//! partition all 65536 operation words. The exception templates take the
//! vector number as their word, and the entry blocks 0x100 plus the vector
//! (group `__ExcM68K`).
//!
//! `WORD` is a hex operation word (`4e75`), optionally with a mask
//! (`4e40/fff0`); an `x` prefix names an exception template by vector
//! (`x03`).

mod cut;
mod share;
mod tables;

use std::collections::HashMap;
use std::fmt::Write as _;
use std::path::Path;
use std::process::ExitCode;

use relift_sail::model::Model;
use relift_sail::stage::{self, Form};

/// The model files, in load order (`api.sail` and `main.sail`, the
/// model's own driver and self-tests, are not loaded).
pub const FILES: &[&str] = &[
    "types.sail",
    "config.sail",
    "choices.sail",
    "state.sail",
    "mem.sail",
    "fetch.sail",
    "cc.sail",
    "exceptions.sail",
    "fp.sail",
    "ea.sail",
    "render.sail",
    "harness.sail",
    "insts_begin.sail",
    "insts_move.sail",
    "insts_arith.sail",
    "insts_logic.sail",
    "insts_shift.sail",
    "insts_bits.sail",
    "insts_bcd.sail",
    "insts_flow.sail",
    "insts_sys.sail",
    "insts_020.sail",
    "insts_040.sail",
    "insts_fpu.sail",
    "insts_mmu.sail",
    "insts_end.sail",
    "decode.sail",
    "step.sail",
];

const GROUP: &str = "__DecodeM68K";
const XGROUP: &str = "__ExcM68K";

/// The constructors of words that are not instructions on a 68000.
const ILLEGAL: &[&str] = &["RAW_WORD", "ALINE", "FLINE", "PMMU_FLINE"];

/// One form: a mask/value pair of operation words, or of vector numbers
/// for an exception template.
#[derive(Clone)]
struct Fm {
    mask: u32,
    value: u32,
    exc: bool,
}

impl Form for Fm {
    fn name(&self) -> String {
        if self.exc {
            format!("X{:03X}_{:03X}", self.value, self.mask)
        } else {
            format!("F{:04X}_{:04X}", self.value, self.mask)
        }
    }

    fn mask(&self) -> u64 {
        u64::from(self.mask)
    }

    fn value(&self) -> u64 {
        u64::from(self.value)
    }

    fn word_bits(&self) -> u32 {
        if self.exc { 9 } else { 16 }
    }

    fn group(&self) -> Option<&'static str> {
        Some(if self.exc { XGROUP } else { GROUP })
    }

    fn reachable(&self, _known: u64, _value: u64) -> bool {
        true
    }
}

/// A generated form.
struct Done {
    f: Fm,
    ast: String,
    sites: u32,
    code: Result<stage::Template, String>,
}

fn split_bits(e: &str) -> Option<u32> {
    let i = e.find("(0x")?;
    let j = e[i..].find(')')?;
    u32::from_str_radix(&e[i + 3..i + j], 16).ok()
}

fn run(m: &Model, f: Fm, out: &mut Vec<Done>) {
    cut::EXC_GROUP.with(|c| c.set(f.exc));
    match stage::template::<cut::M68k>(m, &f) {
        Ok(t) => {
            let ast = cut::LAST_AST
                .with(|a| a.borrow().clone())
                .unwrap_or_default();
            let sites = cut::LAST_SITES.with(|a| *a.borrow());
            out.push(Done {
                f,
                ast,
                sites,
                code: Ok(t),
            });
        }
        Err(e) => match split_bits(&e).filter(|_| e.starts_with("needs a split")) {
            Some(bits) if bits & f.mask == 0 => {
                if std::env::var_os("RELIFT_M68K_GEN_DEBUG").is_some() {
                    eprintln!("split {:04x}/{:04x} on {bits:04x}: {e}", f.value, f.mask);
                }
                for i in 0..1u64 << bits.count_ones() {
                    let v = stage::deposit(i, u64::from(bits)) as u32;
                    let g = Fm {
                        mask: f.mask | bits,
                        value: f.value | v,
                        exc: f.exc,
                    };
                    run(m, g, out);
                }
            }
            _ => out.push(Done {
                f,
                ast: String::new(),
                sites: 0,
                code: Err(e),
            }),
        },
    }
}

fn load(lib: &str, dir: &str, overlays: &str) -> Result<Model, String> {
    let mut m =
        Model::load(Path::new(lib), Path::new(dir), FILES).map_err(|e| format!("{dir}: {e}"))?;
    for o in overlays.split(',').filter(|o| !o.is_empty()) {
        m.load_overlay(Path::new(o))
            .map_err(|e| format!("{o}: {e}"))?;
    }
    let unused: Vec<&String> = m
        .patched
        .iter()
        .filter(|(_, n)| *n == 0)
        .map(|(l, _)| l)
        .collect();
    if !unused.is_empty() {
        return Err(format!(
            "overlay patch lines that change nothing: {unused:?}"
        ));
    }
    Ok(m)
}

/// Every form: the 16 opcode lines split as their templates need, then
/// the exception templates.
fn all(m: &Model) -> Vec<Done> {
    let mut done = Vec::new();
    for line in 0..16u32 {
        let f = Fm {
            mask: 0xF000,
            value: line << 12,
            exc: false,
        };
        run(m, f, &mut done);
    }
    for q in (0..4u32).chain(16..32) {
        let f = Fm {
            mask: 0x1F0,
            value: q << 4,
            exc: true,
        };
        run(m, f, &mut done);
    }
    done
}

fn stats(done: &[Done]) -> Vec<String> {
    let (mut ok, mut legal_words, mut legal_forms) = (0, 0u64, 0);
    let mut failed = Vec::new();
    for d in done {
        let name = d.f.name();
        match &d.code {
            Ok(_) if d.f.exc => {}
            Ok(_) => {
                ok += 1;
                if !ILLEGAL.contains(&d.ast.as_str()) {
                    legal_words += 1u64 << (16 - d.f.mask.count_ones());
                    legal_forms += 1;
                }
            }
            Err(e) => failed.push(format!("{name}: {}", e.lines().next().unwrap_or(""))),
        }
    }
    let exc = done.iter().filter(|d| d.f.exc && d.code.is_ok()).count();
    eprintln!(
        "forms: {ok} generated, {} failed; legal: {legal_forms} forms, {legal_words} words; {exc} exception templates",
        failed.len()
    );
    failed
}

const HEADER: &str = "\
#![allow(non_snake_case, unused, clippy::all)]

use relift_ir::{BinOp, Builder, CmpOp, Endian, Order, UnOp, Width};

use super::Encoding;
use crate::lift::LiftError;
use crate::lift::rt::{self, St};
use crate::regs;
";

fn file_doc(what: &str, overlays: &str) -> String {
    let names = overlays
        .split(',')
        .filter(|o| !o.is_empty())
        .collect::<Vec<_>>()
        .join("` and `");
    format!(
        "//! Generated by relift-cpu-m68k-gen from m68k-sail \
         0b5a0b240f60f6a91e4dcceaeb9bd6a71ac51ae6\n//! (MIT) and `{names}`: {what}.\n\
         //! Do not edit; see `cpus/m68k/gen/README.md` to regenerate.\n\n"
    )
}

/// Writes the output files into `dir`, named for the `overlays` they come
/// from; `tables` selects the data form. A directory other than
/// `generated` is a variant's, whose templates share the 68000's
/// `Encoding`.
fn write(done: &[Done], dir: &Path, tables: bool, overlays: &str) -> Result<(), String> {
    let sub = dir
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("generated");
    let mut files: Vec<(String, String, Vec<&Done>)> = (0..16)
        .map(|l| {
            (
                format!("l{l:x}"),
                format!("the templates of opcode line {l:X}"),
                Vec::new(),
            )
        })
        .collect();
    files.push((
        "exc".into(),
        "the shared exception templates".into(),
        Vec::new(),
    ));
    for d in done {
        let k = if d.f.exc {
            16
        } else {
            (d.f.value >> 12) as usize
        };
        files[k].2.push(d);
    }
    let mut forms = String::new();
    let mut excs = String::new();
    let mut mods = String::new();
    let mut idx = 0u16;
    std::fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    for (file, what, ds) in &files {
        let path = dir.join(format!("{file}.rs"));
        let shown = format!("cpus/m68k/src/lift/{sub}/{file}.rs");
        let mut pass = relift_sail::tables::Pass::new(&tables::SPEC, &shown);
        let mut body = file_doc(what, overlays);
        body.push_str(HEADER);
        let mut templates = Vec::new();
        let mut seen: HashMap<String, String> = HashMap::new();
        for d in ds {
            let t = d
                .code
                .as_ref()
                .map_err(|e| format!("{}: {e}", d.f.name()))?;
            let own = d.f.name();
            let key = t
                .code
                .replace(&format!("Encoding::{own}"), "Encoding::_")
                .replace(&format!("fn {own}("), "fn _(")
                .replace(&format!("`{own}`"), "`_`");
            let n = match seen.get(&key) {
                Some(n) => n.clone(),
                None => {
                    seen.insert(key, own.clone());
                    let id = if d.f.exc { 0x8000 + idx } else { idx };
                    idx += 1;
                    let code = if tables {
                        stage::render(&pass.template(&t.lines)?)
                    } else {
                        t.code.clone()
                    };
                    templates.push(
                        code.replace(&format!("Encoding::{own}"), &format!("Encoding({id:#06x})")),
                    );
                    own
                }
            };
            if d.f.exc {
                let _ = writeln!(
                    excs,
                    "    ({:#05x}, {:#05x}, {file}::{n}),",
                    d.f.mask, d.f.value
                );
            } else {
                let _ = writeln!(
                    forms,
                    "    ({:#06x}, {:#06x}, \"{}\", {}, {file}::{n}),",
                    d.f.mask, d.f.value, d.ast, d.sites
                );
            }
        }
        body.push('\n');
        let text = if tables {
            body.push_str(&share::render(&templates));
            pass.finish(&body)
        } else {
            body.push_str(&templates.join("\n"));
            body
        };
        relift_cache::write_if_changed(&path, text.as_bytes()).map_err(|e| e.to_string())?;
        let _ = writeln!(mods, "mod {file};");
    }
    let mut m = file_doc("the form tables", overlays);
    m.push_str(&mods);
    m.push_str(if sub == "generated" {
        "\nuse super::GenFn;\n\n\
         /// A template's id: its index in [`FORMS`], or `0x8000` plus its\n\
         /// index after them for an exception template.\n\
         #[derive(Clone, Copy, Debug, PartialEq, Eq)]\n\
         pub struct Encoding(pub u16);\n\n"
    } else {
        "\nuse super::GenFn;\n\n\
         /// A template's id, numbered as in [`FORMS`] (the type is the\n\
         /// 68000's).\n\
         pub use super::generated::Encoding;\n\n"
    });
    m.push_str(
        "/// The forms of the operation words: mask, value, the model's\n\
         /// instruction constructor, exception sites and the template. The\n\
         /// forms partition all 65536 words.\n\
         pub static FORMS: &[(u16, u16, &str, u32, GenFn)] = &[\n",
    );
    m.push_str(&forms);
    m.push_str(
        "];\n\n/// The shared exception templates (the vector number) and the\n\
         /// entry blocks (0x100 plus the vector): mask, value and the\n\
         /// template, whose word is that number.\n\
         pub static EXC_FORMS: &[(u16, u16, GenFn)] = &[\n",
    );
    m.push_str(&excs);
    m.push_str("];\n");
    relift_cache::write_if_changed(&dir.join("mod.rs"), m.as_bytes()).map_err(|e| e.to_string())?;
    Ok(())
}

fn parse_word(h: &str) -> Option<Fm> {
    let exc = h.starts_with('x');
    let h = h.trim_start_matches('x');
    let (v, mk) = match h.split_once('/') {
        Some((v, mk)) => (
            u32::from_str_radix(v, 16).ok()?,
            u32::from_str_radix(mk, 16).ok()?,
        ),
        None => (
            u32::from_str_radix(h, 16).ok()?,
            if exc { 0x1FF } else { 0xFFFF },
        ),
    };
    Some(Fm {
        mask: mk,
        value: v & mk,
        exc,
    })
}

fn real_main(args: Vec<String>) -> ExitCode {
    if args.len() < 5 {
        eprintln!(
            "usage: relift-cpu-m68k-gen gen|tables SAIL_LIB MODEL_DIR OVERLAYS OUT_DIR | try SAIL_LIB MODEL_DIR OVERLAYS WORD... | stats SAIL_LIB MODEL_DIR OVERLAYS"
        );
        return ExitCode::from(2);
    }
    if let Err(e) = cut::check_slots() {
        eprintln!("{e}");
        return ExitCode::FAILURE;
    }
    let m = match load(&args[2], &args[3], &args[4]) {
        Ok(m) => m,
        Err(e) => {
            eprintln!("{e}");
            return ExitCode::FAILURE;
        }
    };
    match args[1].as_str() {
        "try" => {
            let mut done = Vec::new();
            for h in &args[5..] {
                match parse_word(h) {
                    Some(f) => run(&m, f, &mut done),
                    None => println!("{h}: not a word"),
                }
            }
            for d in &done {
                match &d.code {
                    Ok(t) => println!("/// ast {} sites {}\n{}", d.ast, d.sites, t.code),
                    Err(e) => println!("{}: {e}", d.f.name()),
                }
            }
            ExitCode::SUCCESS
        }
        "stats" => {
            let failed = stats(&all(&m));
            for f in &failed {
                eprintln!("FAIL {f}");
            }
            if failed.is_empty() {
                ExitCode::SUCCESS
            } else {
                ExitCode::FAILURE
            }
        }
        mode @ ("gen" | "tables") if args.len() == 6 => {
            let done = all(&m);
            let failed = stats(&done);
            if !failed.is_empty() {
                eprintln!("{}", failed.join("\n"));
                return ExitCode::FAILURE;
            }
            match write(&done, Path::new(&args[5]), mode == "tables", &args[4]) {
                Ok(()) => ExitCode::SUCCESS,
                Err(e) => {
                    eprintln!("{e}");
                    ExitCode::FAILURE
                }
            }
        }
        _ => {
            eprintln!("unknown command or wrong arguments: {}", args[1]);
            ExitCode::from(2)
        }
    }
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().collect();
    std::thread::Builder::new()
        .stack_size(512 << 20)
        .spawn(move || real_main(args))
        .map(|h| h.join().unwrap_or(ExitCode::FAILURE))
        .unwrap_or(ExitCode::FAILURE)
}
