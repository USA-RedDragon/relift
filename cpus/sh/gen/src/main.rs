//! `relift-cpu-sh-gen`: generates the SuperH decode table and lifting
//! templates from our Sail models with the shared Sail frontend
//! (`relift-sail`).
//!
//! ```text
//! relift-cpu-sh-gen decode SAIL_LIB > cpus/sh/src/decode/generated.rs
//! relift-cpu-sh-gen lift SAIL_LIB > cpus/sh/src/lift/generated.rs
//! relift-cpu-sh-gen try SAIL_LIB VARIANT WORD...
//! ```
//!
//! Each [`Variant`] has a list of model files in `cpus/sh/sail`, loaded in
//! order: the first with [`Model::load`], every later one as an overlay
//! ([`Model::load_overlay`]), so an overlay's `function clause __DecodeSH`
//! goes before the base model's and wins, and its functions replace the
//! base model's of the same name. The decode table is the union of the
//! variants' clauses, in order, each row with the variants whose models
//! have that clause.
//!
//! `lift` writes one template per decode row and variant, and the entry
//! templates (`__EntrySH`) of each variant; a variant whose template is the
//! same code as an earlier variant's shares it. `WORD` is a hex opcode, or
//! `e0`, `e1`, `e2` and a vector (`e104`) for an entry template.

mod cut;

use std::collections::HashMap;
use std::fmt::Write as _;
use std::path::Path;
use std::process::ExitCode;

use relift_cpu_sh::Variant;
use relift_sail::model::Model;
use relift_sail::stage::{self, Form};

/// The model files of each variant, in load order, relative to
/// `cpus/sh/sail`.
const VARIANTS: &[(Variant, &[&str])] = &[
    (Variant::Sh2, &["sh2.sail"]),
    (Variant::Sh4, &["sh2.sail", "sh4.sail"]),
];

/// The decode group: the scattered function whose clauses are the
/// encodings.
const GROUP: &str = "__DecodeSH";

/// The entry group: exception processing, word kind and vector.
const ENTRY: &str = "__EntrySH";

/// The entry kinds, in the order of their numbers.
const ENTRIES: &[&str] = &["EntryException", "EntryInterrupt", "EntryIllegal"];

/// The directory of the models, from the repository root.
const SAIL_DIR: &str = "cpus/sh/sail";

/// One decode row.
struct Row {
    name: String,
    raw: String,
    mask: u16,
    value: u16,
    variants: u8,
}

fn load(lib: &str, files: &[&str]) -> Result<Model, String> {
    let dir = Path::new(SAIL_DIR);
    let mut m = Model::load(Path::new(lib), dir, &files[..1]).map_err(|e| e.to_string())?;
    for f in &files[1..] {
        m.load_overlay(&dir.join(f))
            .map_err(|e| format!("{f}: {e}"))?;
    }
    Ok(m)
}

/// The body of a clause: `execute_MOV_rr(n, m)`.
fn body(raw: &str) -> Option<&str> {
    raw.split_once(") =").map(|(_, b)| b.trim())
}

/// The execute function a clause calls, without `execute_`.
fn mnemonic(raw: &str) -> String {
    body(raw)
        .and_then(|b| b.strip_prefix("execute_"))
        .and_then(|f| f.split(|c: char| c == '(' || c.is_whitespace()).next())
        .unwrap_or_default()
        .to_string()
}

/// The size a clause passes as its first argument (`0b00` byte, `0b01`
/// word, `0b10` long), for the rows that share an execute function.
fn size_suffix(raw: &str) -> &'static str {
    let first = body(raw)
        .and_then(|b| b.split_once('('))
        .map(|(_, a)| a.trim_start());
    match first {
        Some(a) if a.starts_with("0b00,") => "B",
        Some(a) if a.starts_with("0b01,") => "W",
        Some(a) if a.starts_with("0b10,") => "L",
        _ => "",
    }
}

/// `execute_MOV_store(0b01, m, n)` as `MovStoreW`.
fn encoding_name(raw: &str) -> Option<String> {
    let f = mnemonic(raw);
    if f.is_empty() {
        return None;
    }
    let mut s: String = f
        .split('_')
        .map(|p| {
            let mut c = p.chars();
            c.next()
                .map(|h| h.to_ascii_uppercase().to_string() + &c.as_str().to_ascii_lowercase())
                .unwrap_or_default()
        })
        .collect();
    s.push_str(size_suffix(raw));
    Some(s)
}

fn rows(lib: &str) -> Result<Vec<Row>, String> {
    let mut rows: Vec<Row> = Vec::new();
    for (v, files) in VARIANTS {
        let m = load(lib, files)?;
        let raws = m.funcs.get(GROUP).cloned().unwrap_or_default();
        for c in stage::clauses(&m, GROUP, 16) {
            let raw = raws[c.index].clone();
            if let Some(r) = rows.iter_mut().find(|r| r.raw == raw) {
                r.variants |= v.bit();
                continue;
            }
            let name =
                encoding_name(&raw).ok_or_else(|| format!("clause without execute_: {raw}"))?;
            let name = if rows.iter().any(|r| r.name == name) {
                format!("{name}{v:?}")
            } else {
                name
            };
            rows.push(Row {
                name,
                raw,
                mask: c.mask as u16,
                value: c.value as u16,
                variants: v.bit(),
            });
        }
        let mine: Vec<&Row> = rows.iter().filter(|r| r.variants & v.bit() != 0).collect();
        for (i, a) in mine.iter().enumerate() {
            for b in &mine[i + 1..] {
                if (a.value ^ b.value) & a.mask & b.mask == 0 {
                    return Err(format!("{v:?}: {} and {} share words", a.name, b.name));
                }
            }
        }
    }
    Ok(rows)
}

const HEADER: &str = "\
//! Generated by relift-cpu-sh-gen from `cpus/sh/sail`: every decode clause of
//! every variant's models. Do not edit; see `cpus/sh/gen/README.md` to
//! regenerate.

";

fn write_table(rows: &[Row]) -> String {
    let mut s = String::from(HEADER);
    s.push_str("/// A SuperH encoding: a decode clause of a variant's models.\n");
    s.push_str("#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]\npub enum Encoding {\n");
    for r in rows {
        let _ = writeln!(s, "    /// `{}`.", mnemonic(&r.raw));
        let _ = writeln!(s, "    {},", r.name);
    }
    s.push_str("}\n\n/// The mnemonic of every row, in `FORMS` order.\n");
    s.push_str("pub(super) const NAMES: &[&str] = &[\n");
    for r in rows {
        let _ = writeln!(s, "    \"{}\",", mnemonic(&r.raw));
    }
    s.push_str("];\n\n/// Every row: the encoding, its fixed bits and their values, and the\n/// variants that have it (`Variant::bit`), in decode order.\n");
    s.push_str("pub(super) static FORMS: &[(Encoding, u16, u16, u8)] = &[\n");
    for r in rows {
        let _ = writeln!(
            s,
            "    (Encoding::{}, {:#06x}, {:#06x}, {}),",
            r.name, r.mask, r.value, r.variants
        );
    }
    s.push_str("];\n");
    s
}

/// One template to generate.
struct Fm {
    name: String,
    mask: u64,
    value: u64,
    entry: bool,
}

impl Form for Fm {
    fn name(&self) -> String {
        self.name.clone()
    }

    fn mask(&self) -> u64 {
        self.mask
    }

    fn value(&self) -> u64 {
        self.value
    }

    fn word_bits(&self) -> u32 {
        if self.entry { 10 } else { 16 }
    }

    fn group(&self) -> Option<&'static str> {
        Some(if self.entry { ENTRY } else { GROUP })
    }

    fn reachable(&self, _known: u64, _value: u64) -> bool {
        true
    }
}

const LIFT_HEADER: &str = "\
//! Generated by relift-cpu-sh-gen from `cpus/sh/sail`: the lifting template
//! of every decode row and entry kind of every variant. Do not edit; see
//! `cpus/sh/gen/README.md` to regenerate.

#![allow(non_snake_case, unused, clippy::all)]

use relift_ir::{BinOp, Builder, CmpOp, UnOp, Width};

use super::rt::{self, Kind, St, Target};
use super::{GenFn, LiftError};
use crate::{Encoding as E, Variant, regs};

/// The template ids, for [`LiftError`].
type Encoding = Template;

";

fn lift(lib: &str) -> Result<String, String> {
    let rows = rows(lib)?;
    let mut bodies: Vec<(String, String)> = Vec::new();
    let mut by_code: HashMap<String, String> = HashMap::new();
    let mut table: Vec<(Variant, String, String)> = Vec::new();
    let mut entries: Vec<(Variant, usize, String)> = Vec::new();
    let mut failed = Vec::new();
    for (v, files) in VARIANTS {
        let m = load(lib, files)?;
        let mut forms: Vec<(Option<String>, Option<usize>, Fm)> = rows
            .iter()
            .filter(|r| r.variants & v.bit() != 0)
            .map(|r| {
                (
                    Some(r.name.clone()),
                    None,
                    Fm {
                        name: r.name.clone(),
                        mask: u64::from(r.mask),
                        value: u64::from(r.value),
                        entry: false,
                    },
                )
            })
            .collect();
        for (k, n) in ENTRIES.iter().enumerate() {
            forms.push((
                None,
                Some(k),
                Fm {
                    name: (*n).to_string(),
                    mask: 0x300,
                    value: (k as u64) << 8,
                    entry: true,
                },
            ));
        }
        for (enc, kind, f) in forms {
            let t = match stage::template::<cut::Sh>(&m, &f) {
                Ok(t) => t,
                Err(e) => {
                    failed.push(format!("{v:?} {}: {e}", f.name));
                    continue;
                }
            };
            let key = t
                .code
                .replace(&format!("Encoding::{}", f.name), "Encoding::_")
                .replace(&format!("fn {}(", f.name), "fn _(")
                .replace(&format!("`{}`", f.name), "`_`");
            let name = match by_code.get(&key) {
                Some(n) => n.clone(),
                None => {
                    let mut name = f.name.clone();
                    if bodies.iter().any(|(n, _)| *n == name) {
                        name = format!("{name}{v:?}");
                    }
                    let code = t
                        .code
                        .replace(
                            &format!("Encoding::{}", f.name),
                            &format!("Encoding::{name}"),
                        )
                        .replace(&format!("fn {}(", f.name), &format!("fn {name}("))
                        .replace(&format!("`{}`", f.name), &format!("`{name}`"));
                    bodies.push((name.clone(), code));
                    by_code.insert(key, name.clone());
                    name
                }
            };
            match (enc, kind) {
                (Some(e), _) => table.push((*v, e, name)),
                (None, Some(k)) => entries.push((*v, k, name)),
                _ => {}
            }
        }
    }
    eprintln!(
        "{} rows, {} templates, {} failed",
        rows.len(),
        bodies.len(),
        failed.len()
    );
    if !failed.is_empty() {
        return Err(failed.join("\n"));
    }
    let mut s = String::from(LIFT_HEADER);
    s.push_str("/// A generated template.\n#[derive(Clone, Copy, Debug, PartialEq, Eq)]\npub enum Template {\n");
    for (n, _) in &bodies {
        let _ = writeln!(s, "    /// `{n}`.\n    {n},");
    }
    s.push_str("}\n\n");
    for (_, code) in &bodies {
        s.push_str(code);
        s.push('\n');
    }
    s.push_str("/// The template of encoding `e` on `v`.\npub(super) fn template(v: Variant, e: E) -> Option<GenFn> {\n    Some(match (v, e) {\n");
    for (v, e, n) in &table {
        let _ = writeln!(s, "        (Variant::{v:?}, E::{e}) => {n},");
    }
    s.push_str("        _ => return None,\n    })\n}\n\n");
    s.push_str("/// The entry template of kind `k` (0 an exception the runtime raises, 1 an\n/// interrupt, 2 an illegal instruction) on `v`.\npub(super) fn entry(v: Variant, k: u8) -> Option<GenFn> {\n    Some(match (v, k) {\n");
    for (v, k, n) in &entries {
        let _ = writeln!(s, "        (Variant::{v:?}, {k}) => {n},");
    }
    s.push_str("        _ => return None,\n    })\n}\n");
    Ok(s)
}

fn try_words(lib: &str, variant: &str, words: &[String]) -> Result<(), String> {
    let (_, files) = VARIANTS
        .iter()
        .find(|(v, _)| format!("{v:?}").eq_ignore_ascii_case(variant))
        .ok_or_else(|| format!("no variant {variant}"))?;
    let m = load(lib, files)?;
    for w in words {
        let (entry, h) = match w.strip_prefix('e') {
            Some(h) => (true, h),
            None => (false, w.as_str()),
        };
        let Ok(x) = u64::from_str_radix(h, 16) else {
            println!("{w}: not a word");
            continue;
        };
        let f = Fm {
            name: format!("T{w}"),
            mask: if entry { 0x3FF } else { 0xFFFF },
            value: x,
            entry,
        };
        match stage::template::<cut::Sh>(&m, &f) {
            Ok(t) => println!("{}", t.code),
            Err(e) => println!("{w}: {e}"),
        }
    }
    Ok(())
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if let Err(e) = cut::check_slots() {
        eprintln!("{e}");
        return ExitCode::FAILURE;
    }
    let r = match (args.first().map(String::as_str), args.get(1)) {
        (Some("decode"), Some(lib)) => rows(lib).map(|r| {
            eprintln!("{} decode rows", r.len());
            print!("{}", write_table(&r));
        }),
        (Some("lift"), Some(lib)) => lift(lib).map(|t| print!("{t}")),
        (Some("try"), Some(lib)) if args.len() >= 3 => try_words(lib, &args[2], &args[3..]),
        _ => {
            eprintln!(
                "usage: relift-cpu-sh-gen decode SAIL_LIB | lift SAIL_LIB | try SAIL_LIB VARIANT WORD..."
            );
            return ExitCode::from(2);
        }
    };
    match r {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("{e}");
            ExitCode::FAILURE
        }
    }
}
