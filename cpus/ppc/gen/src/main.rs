//! `relift-cpu-ppc-gen`: generates the PowerPC decode table and lifting
//! templates from `cpus/ppc/sail/prelude.sail` and `power.sail` (the
//! rems-project Sail POWER model, ported) on the shared Sail frontend
//! (`relift-sail`). Run it only to regenerate; builds use the committed
//! output.
//!
//! ```text
//! relift-cpu-ppc-gen gen SAIL_LIB MODEL_DIR decode|lift > OUT
//! relift-cpu-ppc-gen try SAIL_LIB MODEL_DIR NAME...
//! ```
//!
//! `SAIL_LIB` is the `lib` directory `cpus/arm64/gen/fetch-sail.sh`
//! downloads; `MODEL_DIR` is `cpus/ppc/sail`.

mod cut;

use std::collections::HashMap;
use std::fmt::Write as _;
use std::path::Path;
use std::process::ExitCode;

use relift_sail::model::Model;
use relift_sail::stage::{self, Form};

use cut::Ppc;

/// The model files, in load order.
const FILES: &[&str] = &["prelude.sail", "power.sail", "ext.sail"];

/// The decode group the generator builds from the model's `decode` clauses.
const GROUP: &str = "__DecodePPC";

/// Every AST constructor the model decodes, with its template class and
/// whether only 64-bit implementations have it (Xenon yes, Gekko no).
const FORMS: &[(&str, &str, bool)] = &[
    ("B", "branch", false),
    ("Bc", "branch", false),
    ("Bclr", "branch", false),
    ("Bcctr", "branch", false),
    ("Crand", "cr", false),
    ("Crnand", "cr", false),
    ("Cror", "cr", false),
    ("Crxor", "cr", false),
    ("Crnor", "cr", false),
    ("Creqv", "cr", false),
    ("Crandc", "cr", false),
    ("Crorc", "cr", false),
    ("Mcrf", "cr", false),
    ("Sc", "system", false),
    ("Lbz", "ldst", false),
    ("Lbzu", "ldst", false),
    ("Lbzx", "ldst", false),
    ("Lbzux", "ldst", false),
    ("Lhz", "ldst", false),
    ("Lhzu", "ldst", false),
    ("Lhzx", "ldst", false),
    ("Lha", "ldst", false),
    ("Lhau", "ldst", false),
    ("Lhax", "ldst", false),
    ("Lwz", "ldst", false),
    ("Lwzu", "ldst", false),
    ("Lwzx", "ldst", false),
    ("Lwzux", "ldst", false),
    ("Lwa", "ldst", true),
    ("Lwax", "ldst", true),
    ("Ld", "ldst", true),
    ("Ldu", "ldst", true),
    ("Ldx", "ldst", true),
    ("Stb", "ldst", false),
    ("Stbu", "ldst", false),
    ("Stbx", "ldst", false),
    ("Stbux", "ldst", false),
    ("Sth", "ldst", false),
    ("Sthu", "ldst", false),
    ("Sthx", "ldst", false),
    ("Stw", "ldst", false),
    ("Stwu", "ldst", false),
    ("Stwx", "ldst", false),
    ("Stwux", "ldst", false),
    ("Std", "ldst", true),
    ("Stdu", "ldst", true),
    ("Stdx", "ldst", true),
    ("Stdux", "ldst", true),
    ("Addi", "int", false),
    ("Addis", "int", false),
    ("Add", "int", false),
    ("Addc", "int", false),
    ("Adde", "int", false),
    ("Addic", "int", false),
    ("AddicDot", "int", false),
    ("Subf", "int", false),
    ("Subfc", "int", false),
    ("Subfe", "int", false),
    ("Subfic", "int", false),
    ("Neg", "int", false),
    ("Mulli", "int", false),
    ("Mullw", "int", false),
    ("Mulhw", "int", false),
    ("Mulhwu", "int", false),
    ("Mulld", "int", true),
    ("Mulhd", "int", true),
    ("Mulhdu", "int", true),
    ("Divw", "int", false),
    ("Divwu", "int", false),
    ("Divd", "int", true),
    ("Divdu", "int", true),
    ("Cmp", "int", false),
    ("Cmpi", "int", false),
    ("Cmpl", "int", false),
    ("Cmpli", "int", false),
    ("Andi", "int", false),
    ("Andis", "int", false),
    ("Ori", "int", false),
    ("Oris", "int", false),
    ("Xori", "int", false),
    ("Xoris", "int", false),
    ("And", "int", false),
    ("Andc", "int", false),
    ("Or", "int", false),
    ("Orc", "int", false),
    ("Xor", "int", false),
    ("Nor", "int", false),
    ("Nand", "int", false),
    ("Eqv", "int", false),
    ("Extsb", "int", false),
    ("Extsh", "int", false),
    ("Extsw", "int", true),
    ("Cntlzw", "int", false),
    ("Cntlzd", "int", true),
    ("Rlwinm", "int", false),
    ("Rlwimi", "int", false),
    ("Rlwnm", "int", false),
    ("Rldicl", "int", true),
    ("Rldicr", "int", true),
    ("Rldic", "int", true),
    ("Rldimi", "int", true),
    ("Slw", "int", false),
    ("Srw", "int", false),
    ("Srawi", "int", false),
    ("Sraw", "int", false),
    ("Sld", "int", true),
    ("Srd", "int", true),
    ("Srad", "int", true),
    ("Sradi", "int", true),
    ("Mfspr", "system", false),
    ("Mtspr", "system", false),
    ("Mfcr", "system", false),
    ("Mtcrf", "system", false),
    ("Addme", "int", false),
    ("Subfme", "int", false),
    ("Addze", "int", false),
    ("Subfze", "int", false),
    ("Lhzux", "ldst", false),
    ("Lhaux", "ldst", false),
    ("Lwaux", "ldst", true),
    ("Ldux", "ldst", true),
    ("Sthux", "ldst", false),
    ("Lhbrx", "ldst", false),
    ("Lwbrx", "ldst", false),
    ("Ldbrx", "ldst", true),
    ("Sthbrx", "ldst", false),
    ("Stwbrx", "ldst", false),
    ("Stdbrx", "ldst", true),
    ("Lmw", "ldst", false),
    ("Stmw", "ldst", false),
    ("Lswi", "ldst", false),
    ("Stswi", "ldst", false),
    ("Lwarx", "atomic", false),
    ("Stwcx", "atomic", false),
    ("Ldarx", "atomic", true),
    ("Stdcx", "atomic", true),
    ("Mcrxr", "system", false),
    ("Mtocrf", "system", false),
    ("Mfocrf", "system", false),
    ("Rldcl", "int", true),
    ("Rldcr", "int", true),
    ("Sync", "system", false),
    ("Dcbf", "system", false),
    ("Dcbst", "system", false),
    ("Dcbt", "system", false),
    ("Dcbtst", "system", false),
    ("Icbi", "system", false),
    ("Tw", "trap", false),
    ("Twi", "trap", false),
    ("Td", "trap", true),
    ("Tdi", "trap", true),
    ("Eieio", "system", false),
    ("Isync", "system", false),
    ("Dcbz", "system", false),
    ("Mftb", "system", false),
];

/// One encoding: a decode clause with its fixed bits.
struct Enc {
    name: &'static str,
    class: &'static str,
    ppc64: bool,
    mask: u32,
    value: u32,
}

impl Form for Enc {
    fn name(&self) -> String {
        self.name.to_string()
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
/// `execute` through `ppc_run`, and gives each clause's constructor.
fn build_group(m: &mut Model) -> Vec<String> {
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
        let body = after.trim_start().strip_prefix('=').unwrap_or("").trim();
        ctors.push(constructor(body));
        let _ = write!(text, "function clause {GROUP} {pat} = ppc_run({body})\n\n");
    }
    m.load_text(&text);
    ctors
}

fn load(lib: &str, dir: &str) -> Result<(Model, Vec<Enc>), String> {
    cut::check_slots()?;
    let mut m = Model::load(Path::new(lib), Path::new(dir), FILES).map_err(|e| e.to_string())?;
    let ctors = build_group(&mut m);
    let mut seen: HashMap<String, usize> = HashMap::new();
    let mut encs: Vec<Enc> = Vec::new();
    for p in stage::clauses(&m, GROUP, 32) {
        let ctor = ctors.get(p.index).cloned().unwrap_or_default();
        *seen.entry(ctor.clone()).or_default() += 1;
        let &(name, class, ppc64) = FORMS
            .iter()
            .find(|(c, _, _)| *c == ctor)
            .ok_or_else(|| format!("decode clause of {ctor} is not in FORMS"))?;
        if let Some(o) = encs
            .iter()
            .find(|o| (u64::from(o.value) ^ p.value) & u64::from(o.mask) & p.mask == 0)
        {
            return Err(format!("{name} and {} share words", o.name));
        }
        encs.push(Enc {
            name,
            class,
            ppc64,
            mask: p.mask as u32,
            value: p.value as u32,
        });
    }
    for (ctor, _, _) in FORMS {
        if seen.get(*ctor).copied().unwrap_or(0) != 1 {
            return Err(format!("{ctor}: not exactly one decode clause"));
        }
    }
    Ok((m, encs))
}

const HEADER: &str = "\
//! Generated by relift-cpu-ppc-gen from `cpus/ppc/sail/prelude.sail`,
//! `cpus/ppc/sail/ext.sail` (relift's own) and `cpus/ppc/sail/power.sail` (ported from the rems-project Sail POWER
//! model, BSD-2-Clause, see `NOTICE-sail-power` next to this crate's
//! manifest) with the Sail library at c44944f11b71e5c9bd4b30cdbf79ea32f6dcf456.
//! Do not edit; see `cpus/ppc/gen/README.md` to regenerate.
";

fn write_table(encs: &[Enc]) -> String {
    let mut s = String::from(HEADER);
    s.push_str("\n/// A PowerPC encoding: a decode clause of the model.\n");
    s.push_str("#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]\npub enum Encoding {\n");
    for e in encs {
        let _ = writeln!(s, "    /// `{}`.", e.name.to_ascii_lowercase());
        let _ = writeln!(s, "    {},", e.name);
    }
    s.push_str("}\n\n/// Every encoding with its fixed bits, its template class and whether only\n/// 64-bit implementations have it, in the model's decode order.\n");
    s.push_str("pub(crate) static FORMS: &[(Encoding, u32, u32, &str, bool)] = &[\n");
    for e in encs {
        let _ = writeln!(
            s,
            "    (Encoding::{}, {:#010x}, {:#010x}, \"{}\", {}),",
            e.name, e.mask, e.value, e.class, e.ppc64
        );
    }
    s.push_str("];\n");
    s
}

fn write_lift(m: &Model, encs: &[Enc]) -> Result<String, String> {
    let mut s = String::from(HEADER);
    s.push_str("\n#![allow(non_snake_case, unused, clippy::all)]\n\n");
    s.push_str("use relift_ir::{BinOp, Builder, CmpOp, Order, UnOp, Width};\n\n");
    s.push_str("use super::rt::{self, St, Target};\nuse super::{GenFn, LiftError};\nuse crate::decode::Encoding;\nuse crate::regs;\n\n");
    let mut fails = Vec::new();
    let mut ok = Vec::new();
    for e in encs {
        match stage::template::<Ppc>(m, e) {
            Ok(t) => {
                s.push_str(&t.code);
                s.push('\n');
                ok.push(e.name);
            }
            Err(err) => fails.push(format!("{}: {err}", e.name)),
        }
    }
    if !fails.is_empty() {
        return Err(fails.join("\n"));
    }
    s.push_str("/// The generated template of `enc`.\npub(super) fn template(enc: Encoding) -> Option<GenFn> {\n    Some(match enc {\n");
    for n in &ok {
        let _ = writeln!(s, "        Encoding::{n} => {n},");
    }
    s.push_str("    })\n}\n");
    Ok(s)
}

fn real_main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.len() < 4 {
        eprintln!(
            "usage: relift-cpu-ppc-gen gen SAIL_LIB MODEL_DIR decode|lift | try SAIL_LIB MODEL_DIR NAME..."
        );
        return ExitCode::from(2);
    }
    let (m, encs) = match load(&args[1], &args[2]) {
        Ok(x) => x,
        Err(e) => {
            eprintln!("{e}");
            return ExitCode::FAILURE;
        }
    };
    match args[0].as_str() {
        "try" => {
            for n in &args[3..] {
                match encs.iter().find(|e| e.name.eq_ignore_ascii_case(n)) {
                    None => println!("// {n}: no such encoding"),
                    Some(e) => match stage::template::<Ppc>(&m, e) {
                        Ok(t) => println!("{}", t.code),
                        Err(err) => println!("// {n}: {err}"),
                    },
                }
            }
            ExitCode::SUCCESS
        }
        "gen" => {
            let text = match args[3].as_str() {
                "decode" => Ok(write_table(&encs)),
                "lift" => write_lift(&m, &encs),
                _ => return ExitCode::from(2),
            };
            match text {
                Ok(t) => {
                    print!("{t}");
                    ExitCode::SUCCESS
                }
                Err(e) => {
                    eprintln!("{e}");
                    ExitCode::FAILURE
                }
            }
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
