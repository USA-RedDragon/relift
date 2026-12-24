//! Generates the TLCS-900/H lifting templates in
//! `cpus/tlcs900h/src/lift/generated.rs` from the Sail model in
//! `cpus/tlcs900h/sail/tlcs900h.sail`: one template per defined opcode of
//! every page and one per interrupt entry. Run it only to regenerate;
//! normal builds use the committed output.
//!
//! ```text
//! relift-cpu-tlcs900h-gen gen SAIL_LIB MODEL > OUT
//! relift-cpu-tlcs900h-gen try SAIL_LIB MODEL OPCODE...
//! ```
//!
//! `SAIL_LIB` is the `lib` directory of the Sail compiler sources, as
//! `cpus/arm64/gen/fetch-sail.sh` downloads it; `MODEL` is
//! `cpus/tlcs900h/sail/tlcs900h.sail`.
//!
//! `OPCODE` is a hex byte with an optional page prefix: `1a`, `srcb20`,
//! `srcw80`, `srcl20`, `regbc8`, `regw03`, `regle8`, `dst40`, `irq0` to
//! `irq63` (decimal) or `modec3` (the addressing mode of a first byte).
//!
//! An opcode no decode clause takes, or whose template never finishes (the
//! model calls it undefined for the page's operand size), has no template.

mod cut;

use std::fmt::Write as _;
use std::path::Path;
use std::process::ExitCode;

use relift_cpu_tlcs900h::Group;
use relift_sail::model::Model;
use relift_sail::stage::{self, Form};

use cut::{GROUP, Tlcs};

/// Every group, in the order of their numbers.
const ALL: [Group; 10] = [
    Group::Base,
    Group::SrcB,
    Group::SrcW,
    Group::SrcL,
    Group::RegB,
    Group::RegW,
    Group::RegL,
    Group::Dst,
    Group::Accept,
    Group::Mode,
];

/// The name prefix of a group's templates.
fn name(g: Group) -> &'static str {
    match g {
        Group::Base => "Op",
        Group::SrcB => "SrcB",
        Group::SrcW => "SrcW",
        Group::SrcL => "SrcL",
        Group::RegB => "RegB",
        Group::RegW => "RegW",
        Group::RegL => "RegL",
        Group::Dst => "Dst",
        Group::Accept => "Irq",
        Group::Mode => "Mode",
    }
}

/// The prefix `try` reads.
fn prefix(g: Group) -> &'static str {
    match g {
        Group::Base => "",
        Group::Accept => "irq",
        g => name(g),
    }
}

/// The Sail decode function.
fn decoder(g: Group) -> &'static str {
    match g {
        Group::Base => "__DecodeBase",
        Group::SrcB | Group::SrcW | Group::SrcL => "__DecodeSrc",
        Group::RegB | Group::RegW | Group::RegL => "__DecodeReg",
        Group::Dst => "__DecodeDst",
        Group::Accept => "__Accept",
        Group::Mode => "__DecodeMode",
    }
}

/// The codes of a group.
fn codes(g: Group) -> Vec<u8> {
    match g {
        Group::Base => (0..=255u8)
            .filter(|c| relift_cpu_tlcs900h::page(*c) == Group::Base)
            .collect(),
        Group::Accept => (0..relift_cpu_tlcs900h::ENTRIES).collect(),
        Group::Mode => (0..=255u8)
            .filter(|c| relift_cpu_tlcs900h::page(*c).memory())
            .collect(),
        _ => (0..=255u8).collect(),
    }
}

/// One template: its group and code.
#[derive(Clone, Copy)]
struct Op {
    group: Group,
    code: u8,
}

impl Op {
    fn all() -> Vec<Op> {
        ALL.iter()
            .flat_map(|&group| codes(group).into_iter().map(move |code| Op { group, code }))
            .collect()
    }

    fn parse(s: &str) -> Option<Op> {
        let s = s.replace(' ', "").to_ascii_lowercase();
        let group = ALL
            .iter()
            .filter(|g| s.starts_with(&prefix(**g).to_ascii_lowercase()))
            .max_by_key(|g| prefix(**g).len())?;
        let rest = &s[prefix(*group).len()..];
        let code = if *group == Group::Accept {
            rest.parse().ok()?
        } else {
            u8::from_str_radix(rest, 16).ok()?
        };
        codes(*group).contains(&code).then_some(Op {
            group: *group,
            code,
        })
    }
}

impl Form for Op {
    fn name(&self) -> String {
        format!("{}{:02X}", name(self.group), self.code)
    }

    fn mask(&self) -> u64 {
        if self.group == Group::Accept {
            0x3F
        } else {
            0xFF
        }
    }

    fn value(&self) -> u64 {
        u64::from(self.code)
    }

    fn word_bits(&self) -> u32 {
        if self.group == Group::Accept { 6 } else { 8 }
    }

    fn group(&self) -> Option<&'static str> {
        Some(decoder(self.group))
    }

    fn reachable(&self, _known: u64, _value: u64) -> bool {
        true
    }
}

fn load(lib: &str, path: &str) -> Result<Model, String> {
    let model = Path::new(path);
    let dir = model.parent().unwrap_or(Path::new("."));
    let file = model
        .file_name()
        .and_then(|f| f.to_str())
        .ok_or_else(|| format!("{path}: not a file"))?;
    Model::load(Path::new(lib), dir, &[file]).map_err(|e| format!("{path}: {e}"))
}

/// The template of `o`; `Ok(None)` when the opcode is undefined.
fn one(m: &Model, o: &Op) -> Result<Option<stage::Template>, String> {
    GROUP.with(|g| g.set(o.group));
    match stage::template::<Tlcs>(m, o) {
        Ok(t) if t.code.contains("st.cycles(") || t.code.contains("st.mode_set(") => Ok(Some(t)),
        Ok(_) => Ok(None),
        Err(e) if e.contains("no clause of") => Ok(None),
        Err(e) => Err(e),
    }
}

const HEADER: &str = "\
//! Generated by relift-cpu-tlcs900h-gen from
//! `cpus/tlcs900h/sail/tlcs900h.sail`: one lifting template per defined
//! opcode of every page and per interrupt entry. Do not edit; see
//! `cpus/tlcs900h/gen/README.md` to regenerate.

#![allow(non_snake_case, unused, clippy::all)]

use relift_ir::{BinOp, Builder, CmpOp, UnOp, Width};

use super::rt::{self, Kind, LiftError, St, Target};
use crate::regs;

";

fn generate(m: &Model) -> Result<String, String> {
    let mut out = String::from(HEADER);
    let mut body = String::new();
    let mut failed = Vec::new();
    let mut have = Vec::new();
    for o in &Op::all() {
        match one(m, o) {
            Ok(Some(t)) => {
                body.push_str(&t.code);
                body.push('\n');
                have.push(*o);
            }
            Ok(None) => {}
            Err(e) => failed.push(format!("{}: {e}", o.name())),
        }
    }
    for g in ALL {
        let n = have.iter().filter(|o| o.group == g).count();
        eprintln!("{}: {n} templates", name(g));
    }
    eprintln!(
        "{} templates generated, {} failed",
        have.len(),
        failed.len()
    );
    if !failed.is_empty() {
        return Err(failed.join("\n"));
    }
    out.push_str(
        "/// The templates.\n#[derive(Clone, Copy, Debug, PartialEq, Eq)]\npub enum Encoding {\n",
    );
    for o in &have {
        let _ = writeln!(out, "    /// `{}`.\n    {},", o.name(), o.name());
    }
    out.push_str("}\n\n");
    out.push_str(&body);
    out.push_str("/// The template of `code` in group `group` (0 base, 1 to 3 source memory, 4 to 6 register, 7 destination memory, 8 interrupt entry, 9 addressing mode).\n");
    out.push_str(
        "pub(super) fn template(group: u8, code: u8) -> Option<super::GenFn> {\n    Some(match (group, code) {\n",
    );
    for o in &have {
        let _ = writeln!(
            out,
            "        ({}, {:#04x}) => {},",
            o.group as u8,
            o.code,
            o.name()
        );
    }
    out.push_str("        _ => return None,\n    })\n}\n");
    Ok(out)
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().collect();
    if args.len() < 4 {
        eprintln!(
            "usage: relift-cpu-tlcs900h-gen gen SAIL_LIB MODEL | try SAIL_LIB MODEL OPCODE..."
        );
        return ExitCode::from(2);
    }
    let m = match load(&args[2], &args[3]) {
        Ok(m) => m,
        Err(e) => {
            eprintln!("{e}");
            return ExitCode::FAILURE;
        }
    };
    match args[1].as_str() {
        "gen" => match generate(&m) {
            Ok(text) => {
                print!("{text}");
                ExitCode::SUCCESS
            }
            Err(e) => {
                eprintln!("{e}");
                ExitCode::FAILURE
            }
        },
        "try" => {
            for a in &args[4..] {
                let Some(o) = Op::parse(a) else {
                    println!("{a}: not an opcode");
                    continue;
                };
                GROUP.with(|g| g.set(o.group));
                match stage::template::<Tlcs>(&m, &o) {
                    Ok(t) => println!("{}", t.code),
                    Err(e) => println!("{}: {e}", o.name()),
                }
            }
            ExitCode::SUCCESS
        }
        _ => {
            eprintln!(
                "usage: relift-cpu-tlcs900h-gen gen SAIL_LIB MODEL | try SAIL_LIB MODEL OPCODE..."
            );
            ExitCode::from(2)
        }
    }
}
