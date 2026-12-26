//! `relift-cpu-riscv-gen`: generates the RISC-V decode table and lifting
//! templates from the official Sail RISC-V model (sail-riscv) with the
//! shared Sail frontend (`relift-sail`).
//!
//! ```text
//! relift-cpu-riscv-gen decode SAIL_LIB MODEL_SRC > cpus/riscv/src/decode/generated.rs
//! relift-cpu-riscv-gen lift SAIL_LIB MODEL_SRC PROFILE CLASS > cpus/riscv/src/lift/generated/<module>/<class>.rs
//! relift-cpu-riscv-gen try SAIL_LIB MODEL_SRC PROFILE NAME|WORD...
//! ```
//!
//! The decode rows are the clauses of the model's scattered mapping
//! `encdec` read in the decode direction (`relift_sail::mapping`): every
//! nested mapping of a clause's bit side (register fields, operation
//! fields) expands to one row per alternative. A row's `when` guard is
//! evaluated for the profile: a row whose guard fails is not the profile's,
//! and a guard that reads word bits fixes them. Rows of constructors that
//! no profile class takes (`profile::CLASSES`) are left out. Each profile
//! is the model plus its overlay `cpus/riscv/gen/<module>.sail`, which
//! fixes the model's configuration values (XLEN) for it.

mod cut;
mod profile;

use std::collections::BTreeSet;
use std::fmt::Write as _;
use std::path::Path;
use std::process::ExitCode;

use relift_sail::ast::{Clause, Expr, Lit};
use relift_sail::eval::{E, Gen};
use relift_sail::mapping::DecodeRow;
use relift_sail::model::Model;
use relift_sail::stage::{self, Form};

use cut::Riscv;
use profile::{CLASSES, PROFILES, Profile};

/// The pinned files (`sources.txt`); the model's are read in this order.
const SOURCES: &str = include_str!("../sources.txt");

/// The Sail library files the model includes that `Model::load` does not
/// read: the generic `==` and `!=` of enums, and `result`.
const EXTRA_LIB: &[&str] = &["generic_equality.sail", "result.sail"];

/// The decode group the generator builds from the `encdec` rows.
const GROUP: &str = "__DecodeRiscv";

/// The model files, in load order, relative to `MODEL_SRC`.
fn model_files() -> Vec<&'static str> {
    SOURCES
        .lines()
        .filter_map(|l| {
            let mut f = l.split_whitespace();
            match (f.next(), f.next()) {
                (Some("sail-riscv"), Some(p)) => p.strip_prefix("model/"),
                _ => None,
            }
        })
        .filter(|p| p.ends_with(".sail"))
        .collect()
}

/// One encoding of a profile: a decode row with the bits its guard fixes.
#[derive(Clone, Debug)]
struct Enc {
    name: String,
    mnemonic: String,
    class: &'static str,
    mask: u32,
    value: u32,
    /// The fixed bits of the row's own pattern.
    own: (u64, u64),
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
    fn reachable(&self, _known: u64, _value: u64) -> bool {
        true
    }
    /// Only the encoding's own row: an earlier, more specific row that
    /// shares its words (FENCE.TSO in FENCE) takes them in the decoder.
    fn takes_clause(&self, mask: u64, value: u64) -> bool {
        (mask, value) == self.own
    }
}

/// The constructor a row decodes to.
fn ctor(row: &DecodeRow) -> &str {
    match &row.value {
        Expr::Call(c, _) => c,
        Expr::Id(c) => c,
        _ => "",
    }
}

/// The name of the enum member or literal `e`, lower case.
fn lower(e: &Expr) -> Option<String> {
    match e {
        Expr::Id(n) => Some(n.to_ascii_lowercase()),
        Expr::Lit(Lit::Bool(b)) => Some(b.to_string()),
        Expr::Lit(Lit::Int(n)) => Some(n.to_string()),
        _ => None,
    }
}

/// The value of the constructor's argument named `arg`, fixed by the row
/// or written in the clause: the member, literal or struct it is.
fn arg_value(row: &DecodeRow, i: usize) -> Option<Expr> {
    let Expr::Call(_, args) = &row.value else {
        return None;
    };
    match args.get(i)? {
        Expr::Id(n) => row
            .fixed
            .iter()
            .find(|(f, _)| f == n)
            .map(|(_, v)| v.clone())
            .or_else(|| Some(Expr::Id(n.clone()))),
        e => Some(e.clone()),
    }
}

/// The struct field `f` of `e`, lower case.
fn field(e: &Expr, f: &str) -> Option<String> {
    match e {
        Expr::Struct(fs) => fs.iter().find(|(n, _)| n == f).and_then(|(_, v)| lower(v)),
        _ => None,
    }
}

/// The mnemonic of a row (the coverage id): the operation member of the
/// constructors with one, else from the constructor and its fixed fields.
fn mnemonic(row: &DecodeRow) -> Result<String, String> {
    let c = ctor(row);
    let a = |i: usize| arg_value(row, i).and_then(|e| lower(&e));
    let unsigned = |i: usize| a(i).as_deref() == Some("true");
    let width = |i: usize| match a(i).as_deref() {
        Some("1") => Some("b"),
        Some("2") => Some("h"),
        Some("4") => Some("w"),
        Some("8") => Some("d"),
        _ => None,
    };
    let m = match c {
        "UTYPE" | "ITYPE" | "SHIFTIOP" | "RTYPE" | "RTYPEW" | "SHIFTIWOP" | "BTYPE" => {
            let Expr::Call(_, args) = &row.value else {
                return Err(format!("{c} without arguments"));
            };
            a(args.len() - 1)
        }
        "CSRReg" => a(3),
        "CSRImm" => a(3).map(|o| format!("{o}i")),
        "LOAD" => width(4).map(|w| format!("l{w}{}", if unsigned(3) { "u" } else { "" })),
        "STORE" => width(3).map(|w| format!("s{w}")),
        "MUL" => arg_value(row, 3).and_then(|op| {
            let part = field(&op, "result_part")?;
            let (s1, s2) = (field(&op, "signed_rs1")?, field(&op, "signed_rs2")?);
            Some(
                match (part.as_str(), s1.as_str(), s2.as_str()) {
                    ("low", "signed", "signed") => "mul",
                    ("high", "signed", "signed") => "mulh",
                    ("high", "signed", "unsigned") => "mulhsu",
                    ("high", "unsigned", "unsigned") => "mulhu",
                    _ => return None,
                }
                .to_string(),
            )
        }),
        "DIV" | "REM" => Some(format!(
            "{}{}",
            c.to_ascii_lowercase(),
            if unsigned(3) { "u" } else { "" }
        )),
        "DIVW" | "REMW" => Some(format!(
            "{}{}w",
            c[..3].to_ascii_lowercase(),
            if unsigned(3) { "u" } else { "" }
        )),
        "FENCE_TSO" => Some("fence.tso".into()),
        "FENCEI" => Some("fence.i".into()),
        "SFENCE_VMA" => Some("sfence.vma".into()),
        c => Some(c.to_ascii_lowercase()),
    };
    m.ok_or_else(|| format!("no mnemonic for the row {}", row.raw))
}

/// `fence.i` as `FenceI`.
fn rust_name(mnemonic: &str) -> String {
    mnemonic
        .split('.')
        .map(|p| {
            let mut c = p.chars();
            c.next()
                .map(|f| f.to_ascii_uppercase().to_string() + c.as_str())
                .unwrap_or_default()
        })
        .collect()
}

/// The decode clause of a row whose body runs `body`.
fn clause(row: &DecodeRow, body: Expr) -> Clause {
    row.clause(body)
}

/// The fixed bits of a decode clause's pattern.
fn own_bits(m: &Model, i: usize) -> Result<(u64, u64), String> {
    stage::clauses(m, GROUP, 32)
        .into_iter()
        .find(|c| c.index == i)
        .map(|c| (c.mask, c.value))
        .ok_or_else(|| format!("decode row {i} fixes no bits"))
}

/// The words of `(mask, value)` for which the row's guard holds, as
/// further fixed bits: one `(mask, value)` per assignment of the word bits
/// the guard reads.
fn refine(m: &Model, cl: &Clause, mask: u64, value: u64) -> Result<Vec<(u64, u64)>, String> {
    let mut out = Vec::new();
    let mut todo = vec![(mask, value)];
    while let Some((mk, v)) = todo.pop() {
        let mut g: Gen<'_, Riscv> = Gen::new(m, mk, v);
        match g.run_decode(cl, 32) {
            Ok(()) => out.push((mk, v)),
            Err(E::Split(d)) => {
                let d = d & !mk & 0xFFFF_FFFF;
                if d == 0 || d.count_ones() > 4 {
                    return Err(format!("a guard reading the word bits {d:#x}"));
                }
                for k in 0..1u64 << d.count_ones() {
                    todo.push((mk | d, v | stage::deposit(k, d)));
                }
            }
            Err(E::Fail(e)) if e == "decode clause guard is false" => {}
            Err(E::Fail(e)) => return Err(e),
            Err(e) => return Err(format!("{e:?}")),
        }
    }
    out.sort();
    Ok(out)
}

fn load(lib: &str, src: &str, p: &'static Profile) -> Result<(Model, Vec<Enc>), String> {
    cut::set_profile(p);
    let files = model_files();
    let mut m = Model::load(Path::new(lib), Path::new(src), &files).map_err(|e| e.to_string())?;
    for f in EXTRA_LIB {
        m.load_file(&Path::new(lib).join(f))
            .map_err(|e| format!("{lib}/{f}: {e}"))?;
    }
    let overlay = format!("cpus/riscv/gen/{}.sail", p.module);
    m.load_overlay(Path::new(&overlay))
        .map_err(|e| format!("{overlay}: {e}"))?;
    let rows: Vec<DecodeRow> = m.decode_rows_where("encdec", 32, |v| {
        let c = match v {
            Expr::Call(c, _) | Expr::Id(c) => c.as_str(),
            _ => "",
        };
        CLASSES.iter().any(|(k, _)| *k == c)
    })?;
    let retire = |r: &DecodeRow| {
        Expr::Call(
            "RV_retire".into(),
            vec![Expr::Call("execute".into(), vec![r.value.clone()])],
        )
    };
    m.define(
        GROUP,
        rows.iter()
            .map(|r| (r.raw.clone(), clause(r, retire(r))))
            .collect(),
    );
    let ctors: BTreeSet<&str> = rows.iter().map(ctor).collect();
    if let Some(list) = m.funcs.get_mut("execute") {
        list.retain(|c| {
            let rest = c
                .trim_start()
                .strip_prefix("function clause execute")
                .unwrap_or("");
            let name: String = rest
                .trim_start()
                .chars()
                .take_while(|c| c.is_ascii_alphanumeric() || *c == '_')
                .collect();
            ctors.contains(name.as_str())
        });
    }
    let mut encs: Vec<Enc> = Vec::new();
    for (i, r) in rows.iter().enumerate() {
        let own = own_bits(&m, i)?;
        let cl = clause(r, Expr::Lit(Lit::Unit));
        let mnemonic = mnemonic(r)?;
        let class = CLASSES
            .iter()
            .find(|(c, _)| *c == ctor(r))
            .map(|(_, k)| *k)
            .unwrap_or_default();
        for (mask, value) in
            refine(&m, &cl, own.0, own.1).map_err(|e| format!("{mnemonic}: {e}"))?
        {
            encs.push(Enc {
                name: rust_name(&mnemonic),
                mnemonic: mnemonic.clone(),
                class,
                mask: mask as u32,
                value: value as u32,
                own,
            });
        }
    }
    for (i, a) in encs.iter().enumerate() {
        for b in &encs[i + 1..] {
            if (a.value ^ b.value) & a.mask & b.mask != 0 {
                continue;
            }
            if a.mask & b.mask != b.mask || a.mask == b.mask {
                return Err(format!(
                    "{}: {} and {} share words and the first is not more specific",
                    p.name, a.mnemonic, b.mnemonic
                ));
            }
        }
    }
    Ok((m, encs))
}

/// The header of every generated file.
fn header() -> String {
    "//! Generated by relift-cpu-riscv-gen from sail-riscv 0.17.1\n\
     //! (23337e32c831e3cb569f5c3ffd7e3bfea1c62524) and the Sail library at\n\
     //! c44944f11b71e5c9bd4b30cdbf79ea32f6dcf456. Do not edit; see\n\
     //! `cpus/riscv/gen/README.md` to regenerate. Derived from sail-riscv\n\
     //! (BSD-2-Clause, see `NOTICE-sail-riscv` next to this crate's manifest).\n"
        .to_string()
}

/// One row of the table: the encoding of a profile set.
struct Row {
    enc: Enc,
    profiles: u8,
}

fn table(lib: &str, src: &str) -> Result<String, String> {
    let mut rows: Vec<Row> = Vec::new();
    for p in PROFILES {
        let (_, encs) = load(lib, src, p)?;
        for e in encs {
            match rows.iter_mut().find(|r| {
                r.enc.mnemonic == e.mnemonic && r.enc.mask == e.mask && r.enc.value == e.value
            }) {
                Some(r) => r.profiles |= p.bit,
                None => rows.push(Row {
                    enc: e,
                    profiles: p.bit,
                }),
            }
        }
    }
    let mut s = header();
    s.push_str("\n/// A RISC-V encoding: a decode row of sail-riscv's `encdec` mapping.\n");
    s.push_str("#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]\npub enum Encoding {\n");
    let mut names: Vec<(&str, &str)> = Vec::new();
    for r in &rows {
        if !names.iter().any(|(n, _)| *n == r.enc.name) {
            names.push((&r.enc.name, &r.enc.mnemonic));
        }
    }
    for (n, m) in &names {
        let _ = writeln!(s, "    /// `{m}`.\n    {n},");
    }
    s.push_str("}\n\n/// The mnemonic of every encoding, in `Encoding` order.\n");
    s.push_str("pub(crate) const NAMES: &[&str] = &[\n");
    for (_, m) in &names {
        let _ = writeln!(s, "    \"{m}\",");
    }
    s.push_str("];\n\n/// Every row: the encoding, its fixed bits and their values, the profiles\n/// that have it (`Profile::bit`) and its template class, in decode order.\n");
    s.push_str("pub(crate) static FORMS: &[(Encoding, u32, u32, u8, &str)] = &[\n");
    for r in &rows {
        let _ = writeln!(
            s,
            "    (Encoding::{}, {:#010x}, {:#010x}, {}, \"{}\"),",
            r.enc.name, r.enc.mask, r.enc.value, r.profiles, r.enc.class
        );
    }
    s.push_str("];\n");
    Ok(s)
}

fn class_file(lib: &str, src: &str, p: &'static Profile, class: &str) -> Result<String, String> {
    let (m, encs) = load(lib, src, p)?;
    let mut s = header();
    s.push_str("\n#![allow(non_snake_case, unused, clippy::all)]\n\n");
    s.push_str("use relift_ir::{BinOp, Builder, CmpOp, Order, UnOp, Width};\n\n");
    s.push_str("use crate::decode::Encoding;\nuse crate::lift::rt::{self, St, Target};\nuse crate::lift::{GenFn, LiftError};\n\n");
    let mut done: Vec<String> = Vec::new();
    let mut fails = Vec::new();
    for e in encs.iter().filter(|e| e.class == class) {
        if done.contains(&e.name) {
            continue;
        }
        let parts: Vec<&Enc> = encs.iter().filter(|x| x.name == e.name).collect();
        let whole = Enc {
            mask: parts
                .iter()
                .fold(u32::MAX, |a, x| a & x.mask & !(x.value ^ e.value)),
            ..e.clone()
        };
        let f = if parts.len() == 1 { e } else { &whole };
        match stage::template::<Riscv>(&m, f) {
            Ok(t) => {
                s.push_str(&t.code);
                s.push('\n');
                done.push(e.name.clone());
            }
            Err(err) => fails.push(format!("{}: {err}", e.mnemonic)),
        }
    }
    if !fails.is_empty() {
        return Err(fails.join("\n"));
    }
    s.push_str("/// The generated template of `enc`, if there is one.\npub(crate) fn template(enc: Encoding) -> Option<GenFn> {\n    Some(match enc {\n");
    for n in &done {
        let _ = writeln!(s, "        Encoding::{n} => {n},");
    }
    s.push_str("        _ => return None,\n    })\n}\n");
    Ok(s)
}

fn try_names(lib: &str, src: &str, p: &'static Profile, names: &[String]) -> Result<(), String> {
    let (m, encs) = load(lib, src, p)?;
    relift_sail::eval::set_trace(true);
    for n in names {
        let found: Vec<&Enc> = match u32::from_str_radix(n.trim_start_matches("0x"), 16) {
            Ok(w) if n.starts_with("0x") => encs
                .iter()
                .filter(|e| w & e.mask == e.value)
                .take(1)
                .collect(),
            _ => encs
                .iter()
                .filter(|e| e.name == *n || e.mnemonic == *n)
                .collect(),
        };
        if found.is_empty() {
            println!("// {n}: no {} encoding", p.name);
        }
        for e in found {
            println!(
                "// {} {:#010x} {:#010x} {}",
                e.mnemonic, e.mask, e.value, e.class
            );
            match stage::template::<Riscv>(&m, e) {
                Ok(t) => println!("{}", t.code),
                Err(err) => println!("// {n}: {err}"),
            }
        }
    }
    Ok(())
}

fn profile_of(name: &str) -> Result<&'static Profile, String> {
    PROFILES
        .iter()
        .copied()
        .find(|p| p.name == name || p.module == name)
        .ok_or_else(|| format!("no profile {name}"))
}

/// Checks that every profile is the crate's [`relift_cpu_riscv::Profile`]
/// of the same name, bit and XLEN.
fn check_profiles() -> Result<(), String> {
    for p in PROFILES {
        let q = relift_cpu_riscv::Profile::ALL
            .into_iter()
            .find(|q| q.name() == p.name)
            .ok_or_else(|| format!("relift_cpu_riscv has no profile {}", p.name))?;
        if q.bit() != p.bit || q.xlen() != p.xlen {
            return Err(format!("{}: the crate's bit or XLEN differs", p.name));
        }
    }
    Ok(())
}

fn real_main() -> ExitCode {
    if let Err(e) = check_profiles() {
        eprintln!("{e}");
        return ExitCode::FAILURE;
    }
    let args: Vec<String> = std::env::args().skip(1).collect();
    let r = match args
        .iter()
        .map(String::as_str)
        .collect::<Vec<_>>()
        .as_slice()
    {
        ["decode", lib, src] => table(lib, src).map(|t| print!("{t}")),
        ["lift", lib, src, p, class] => profile_of(p)
            .and_then(|p| class_file(lib, src, p, class))
            .map(|t| print!("{t}")),
        ["rows", lib, src, p] => profile_of(p)
            .and_then(|p| load(lib, src, p))
            .map(|(_, encs)| {
                for e in encs {
                    println!(
                        "{}\t{:#010x}\t{:#010x}\t{}",
                        e.mnemonic, e.mask, e.value, e.class
                    );
                }
            }),
        ["try", lib, src, p, names @ ..] => {
            let names: Vec<String> = names.iter().map(|s| s.to_string()).collect();
            profile_of(p).and_then(|p| try_names(lib, src, p, &names))
        }
        _ => {
            eprintln!(
                "usage: relift-cpu-riscv-gen decode SAIL_LIB MODEL_SRC | lift SAIL_LIB MODEL_SRC PROFILE CLASS | rows SAIL_LIB MODEL_SRC PROFILE | try SAIL_LIB MODEL_SRC PROFILE NAME|0xWORD..."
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

fn main() -> ExitCode {
    std::thread::Builder::new()
        .stack_size(256 << 20)
        .spawn(real_main)
        .expect("spawns the worker thread")
        .join()
        .expect("worker finishes")
}
