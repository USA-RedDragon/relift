//! Generates the 6502 family lifting templates in
//! `cpus/mos6502/src/lift/generated.rs` from the Sail model in
//! `cpus/mos6502/sail/mos6502.sail`: for each template set (`Variant::set`)
//! one template per opcode and one per interrupt entry, a template shared
//! by sets whose code is the same written once. Run it only to regenerate;
//! normal builds use the committed output.
//!
//! ```text
//! relift-cpu-mos6502-gen gen SAIL_LIB MODEL > OUT
//! relift-cpu-mos6502-gen try SAIL_LIB MODEL SET OPCODE...
//! ```
//!
//! `SAIL_LIB` is the `lib` directory of the Sail compiler sources, as
//! `cpus/arm64/gen/fetch-sail.sh` downloads it; `MODEL` is
//! `cpus/mos6502/sail/mos6502.sail`. `SET` is a set name (`nmos`, `sc02`,
//! `rockwell`, `wdc`, `huc`, `rp2a03`); `OPCODE` is a hex byte (`7d`) or an entry
//! (`irq0` IRQ, `irq1` NMI, `irq2` RESET; on `huc` also `irq3` TIMER and
//! `irq4` IRQ2).

mod cut;

use std::collections::HashMap;
use std::fmt::Write as _;
use std::path::Path;
use std::process::ExitCode;

use relift_cpu_mos6502::{Group, Variant};
use relift_sail::model::Model;
use relift_sail::stage::{self, Form};

use cut::{GROUP, LIVE, Mos6502, VARIANT};

/// The template sets: a variant of each and the prefix of its templates.
const SETS: [(Variant, &str); 7] = [
    (Variant::Nmos, "Nmos"),
    (Variant::Sc02, "Sc02"),
    (Variant::Rockwell, "Rockwell"),
    (Variant::Wdc, "Wdc"),
    (Variant::HuC6280, "Huc"),
    (Variant::Rp2a03, "Rp2a03"),
    (Variant::Synertek, "Synertek"),
];

/// The interrupt entries of a set: IRQ, NMI and RESET, and on the HuC6280
/// TIMER and IRQ2.
fn entries(set: usize) -> u8 {
    if SETS[set].0 == Variant::HuC6280 {
        5
    } else {
        3
    }
}

fn huc(set: usize) -> bool {
    SETS[set].0 == Variant::HuC6280
}

/// One template: its set, group and code.
#[derive(Clone, Copy)]
struct Op {
    set: usize,
    group: Group,
    code: u8,
}

impl Op {
    fn all(set: usize) -> Vec<Op> {
        let base = (0..=255u8).map(|code| Op {
            set,
            group: Group::Base,
            code,
        });
        let accept = (0..entries(set)).map(|code| Op {
            set,
            group: Group::Accept,
            code,
        });
        base.chain(accept).collect()
    }

    fn parse(set: usize, s: &str) -> Option<Op> {
        let s = s.to_ascii_lowercase();
        match s.strip_prefix("irq") {
            Some(n) => n.parse().ok().filter(|c| *c < entries(set)).map(|code| Op {
                set,
                group: Group::Accept,
                code,
            }),
            None => u8::from_str_radix(&s, 16).ok().map(|code| Op {
                set,
                group: Group::Base,
                code,
            }),
        }
    }
}

impl Form for Op {
    fn name(&self) -> String {
        let p = SETS[self.set].1;
        match self.group {
            Group::Base => format!("{p}Op{:02X}", self.code),
            Group::Accept => format!("{p}Irq{}", self.code),
        }
    }

    fn mask(&self) -> u64 {
        match self.group {
            Group::Base => 0xFF,
            Group::Accept if huc(self.set) => 0x7,
            Group::Accept => 0x3,
        }
    }

    fn value(&self) -> u64 {
        u64::from(self.code)
    }

    fn word_bits(&self) -> u32 {
        match self.group {
            Group::Base => 8,
            Group::Accept if huc(self.set) => 3,
            Group::Accept => 2,
        }
    }

    fn group(&self) -> Option<&'static str> {
        Some(match (self.group, SETS[self.set].0) {
            (Group::Base, Variant::Nmos | Variant::Rp2a03) => "__Decode6502",
            (Group::Base, Variant::HuC6280) => "__DecodeHuC6280",
            (Group::Base, _) => "__Decode65C02",
            (Group::Accept, Variant::HuC6280) => "__HuC6280_Accept",
            (Group::Accept, _) => "__6502_Accept",
        })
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

fn one(m: &Model, o: &Op) -> Result<stage::Template, String> {
    GROUP.with(|g| g.set(o.group));
    VARIANT.with(|v| v.set(SETS[o.set].0));
    LIVE.with(|l| l.set(false));
    stage::template::<Mos6502>(m, o)
}

/// The live form of `o`'s template (operand bytes read when it runs), named
/// with an `L` suffix; `None` when the template reads no operand byte, when
/// it transfers control (its target stays a lift-time constant and its
/// operands must match), on the HuC6280 (its operand fetches are logical
/// addresses the MMU maps, which a live read would have to repeat), or when
/// the model uses an operand where a lift-time constant is needed.
fn one_live(m: &Model, o: &Op, fixed: &stage::Template) -> Option<String> {
    if o.group != Group::Base
        || huc(o.set)
        || !fixed.code.contains("st.fetch(")
        || fixed.code.contains("st.branch(")
    {
        return None;
    }
    GROUP.with(|g| g.set(o.group));
    VARIANT.with(|v| v.set(SETS[o.set].0));
    LIVE.with(|l| l.set(true));
    let t = stage::template::<Mos6502>(m, o);
    LIVE.with(|l| l.set(false));
    let name = o.name();
    t.ok().map(|t| {
        t.code
            .replacen(&format!("fn {name}("), &format!("fn {name}L("), 1)
            .replace(
                &format!("Encoding::{name};"),
                &format!("Encoding::{name}L;"),
            )
    })
}

const HEADER: &str = "\
//! Generated by relift-cpu-mos6502-gen from `cpus/mos6502/sail/mos6502.sail`:
//! one lifting template per opcode and per interrupt entry of each template
//! set, written once when sets share it. Do not edit; see
//! `cpus/mos6502/gen/README.md` to regenerate.

#![allow(non_snake_case, unused, clippy::all)]

use relift_ir::{BinOp, Builder, CmpOp, UnOp, Width};

use super::rt::{self, Kind, LiftError, St, Target};
use crate::regs;

";

fn generate(m: &Model) -> Result<String, String> {
    let mut out = String::from(HEADER);
    let mut body = String::new();
    let mut names: Vec<String> = Vec::new();
    let mut seen: HashMap<String, String> = HashMap::new();
    let mut table = Vec::new();
    let mut live_table = Vec::new();
    let mut failed = Vec::new();
    let mut count = 0;
    let mut fixed_only = 0;
    for (set, (variant, _)) in SETS.iter().enumerate() {
        for o in Op::all(set) {
            count += 1;
            match one(m, &o) {
                Ok(t) => {
                    let name = o.name();
                    let key = t.code.replace(&name, "@");
                    let used = seen.entry(key).or_insert_with(|| {
                        body.push_str(&t.code);
                        body.push('\n');
                        names.push(name.clone());
                        name.clone()
                    });
                    table.push((variant.set(), o, used.clone()));
                    if let Some(code) = one_live(m, &o, &t) {
                        let lname = format!("{name}L");
                        let key = code.replace(&lname, "@");
                        let used = seen.entry(key).or_insert_with(|| {
                            body.push_str(&code);
                            body.push('\n');
                            names.push(lname.clone());
                            lname.clone()
                        });
                        live_table.push((variant.set(), o, used.clone()));
                    } else if o.group == Group::Base
                        && !huc(o.set)
                        && t.code.contains("st.fetch(")
                        && !t.code.contains("st.branch(")
                    {
                        fixed_only += 1;
                    }
                }
                Err(e) => failed.push(format!("{}: {e}", o.name())),
            }
        }
    }
    eprintln!(
        "{} templates generated ({} distinct), {} live, {} non-transfers with operands kept fixed, {} failed",
        count - failed.len(),
        names.len(),
        live_table.len(),
        fixed_only,
        failed.len()
    );
    if !failed.is_empty() {
        return Err(failed.join("\n"));
    }
    out.push_str(
        "/// The templates.\n#[derive(Clone, Copy, Debug, PartialEq, Eq)]\npub enum Encoding {\n",
    );
    for n in &names {
        let _ = writeln!(out, "    /// `{n}`.\n    {n},");
    }
    out.push_str("}\n\n");
    out.push_str(&body);
    out.push_str(
        "/// The template of `code` in group `group` (0 opcode, 1 interrupt entry) of\n/// template set `set` (`Variant::set`).\n",
    );
    out.push_str(
        "pub(super) fn template(set: u8, group: u8, code: u8) -> Option<super::GenFn> {\n    Some(match (set, group, code) {\n",
    );
    for (set, o, name) in &table {
        let _ = writeln!(
            out,
            "        ({set}, {}, {:#04x}) => {name},",
            o.group as u8, o.code
        );
    }
    out.push_str("        _ => return None,\n    })\n}\n");
    out.push_str(
        "/// The live template of opcode `code` of template set `set` (operand bytes\n/// read when it runs), for the opcodes that have one.\n",
    );
    out.push_str(
        "pub(super) fn template_live(set: u8, code: u8) -> Option<super::GenFn> {\n    Some(match (set, code) {\n",
    );
    for (set, o, name) in &live_table {
        let _ = writeln!(out, "        ({set}, {:#04x}) => {name},", o.code);
    }
    out.push_str("        _ => return None,\n    })\n}\n");
    Ok(out)
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().collect();
    let usage = || {
        eprintln!(
            "usage: relift-cpu-mos6502-gen gen SAIL_LIB MODEL | try SAIL_LIB MODEL SET OPCODE..."
        );
        ExitCode::from(2)
    };
    if args.len() < 4 {
        return usage();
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
            let Some(set) = args
                .get(4)
                .and_then(|n| SETS.iter().position(|(_, p)| p.eq_ignore_ascii_case(n)))
            else {
                return usage();
            };
            for a in &args[5..] {
                let Some(o) = Op::parse(set, a) else {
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
        _ => usage(),
    }
}
