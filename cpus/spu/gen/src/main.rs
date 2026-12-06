//! `relift-cpu-spu-gen`: generates the SPU decode table and lifting
//! templates from `cpus/spu/sail` (relift's own Sail model of the SPU
//! ISA) on the shared Sail frontend
//! (`relift-sail`). Run it only to regenerate; builds use the committed
//! output.
//!
//! ```text
//! relift-cpu-spu-gen gen SAIL_LIB MODEL_DIR decode|lift > OUT
//! relift-cpu-spu-gen try SAIL_LIB MODEL_DIR NAME...
//! ```
//!
//! `SAIL_LIB` is the `lib` directory `cpus/arm64/gen/fetch-sail.sh`
//! downloads; `MODEL_DIR` is `cpus/spu/sail`.

mod cut;

use std::collections::HashMap;
use std::fmt::Write as _;
use std::path::Path;
use std::process::ExitCode;

use relift_sail::model::Model;
use relift_sail::stage::{self, Form};

use cut::Spu;

/// The model files, in load order.
const FILES: &[&str] = &[
    "prelude.sail",
    "spu.sail",
    "control.sail",
    "fp.sail",
    "run.sail",
];

/// The decode group the generator builds from the model's `decode` clauses.
const GROUP: &str = "__DecodeSPU";

/// Every AST constructor the model decodes, with the encoding name of each
/// of its decode clauses in order and its template class.
const FORMS: &[(&str, &[&str], &str)] = &[
    ("Lqd", &["Lqd"], "ldst"),
    ("Lqx", &["Lqx"], "ldst"),
    ("Lqa", &["Lqa"], "ldst"),
    ("Lqr", &["Lqr"], "ldst"),
    ("Stqd", &["Stqd"], "ldst"),
    ("Stqx", &["Stqx"], "ldst"),
    ("Stqa", &["Stqa"], "ldst"),
    ("Stqr", &["Stqr"], "ldst"),
    ("GenCtlD", &["Cbd", "Chd", "Cwd", "Cdd"], "ldst"),
    ("GenCtlX", &["Cbx", "Chx", "Cwx", "Cdx"], "ldst"),
    ("Ilh", &["Ilh"], "const"),
    ("Ilhu", &["Ilhu"], "const"),
    ("Il", &["Il"], "const"),
    ("Ila", &["Ila"], "const"),
    ("Iohl", &["Iohl"], "const"),
    ("Fsmbi", &["Fsmbi"], "const"),
    (
        "IntRR",
        &[
            "Ah", "A", "Sfh", "Sf", "Addx", "Cg", "Cgx", "Sfx", "Bg", "Bgx", "Mpy", "Mpyu", "Mpyh",
            "Mpys", "Mpyhh", "Mpyhha", "Mpyhhu", "Mpyhhau", "Avgb", "Absdb", "And", "Andc", "Or",
            "Orc", "Xor", "Nand", "Nor", "Eqv", "Shlh", "Shl", "Roth", "Rot", "Rothm", "Rotm",
            "Rotmah", "Rotma",
        ],
        "int",
    ),
    (
        "IntRI10",
        &[
            "Ahi", "Ai", "Sfhi", "Sfi", "Mpyi", "Mpyui", "Andbi", "Andhi", "Andi", "Orbi", "Orhi",
            "Ori", "Xorbi", "Xorhi", "Xori",
        ],
        "int",
    ),
    (
        "IntRI7",
        &[
            "Shlhi", "Shli", "Rothi", "Roti", "Rothmi", "Rotmi", "Rotmahi", "Rotmai",
        ],
        "shift",
    ),
    ("Mpya", &["Mpya"], "int"),
    ("IntUn", &["Clz", "Cntb", "Xsbh", "Xshw", "Xswd"], "int"),
    ("Fsm", &["Fsmb", "Fsmh", "Fsm"], "int"),
    ("Gb", &["Gbb", "Gbh", "Gb"], "int"),
    ("Sumb", &["Sumb"], "int"),
    ("Orx", &["Orx"], "int"),
    ("Selb", &["Selb"], "shift"),
    ("Shufb", &["Shufb"], "shift"),
    (
        "QShiftR",
        &[
            "Shlqbi",
            "Shlqby",
            "Shlqbybi",
            "Rotqbi",
            "Rotqby",
            "Rotqbybi",
            "Rotqmbi",
            "Rotqmby",
            "Rotqmbybi",
        ],
        "shift",
    ),
    (
        "QShiftI",
        &[
            "Shlqbii", "Shlqbyi", "Rotqbii", "Rotqbyi", "Rotqmbii", "Rotqmbyi",
        ],
        "shift",
    ),
    (
        "CmpRR",
        &[
            "Ceqb", "Ceqh", "Ceq", "Cgtb", "Cgth", "Cgt", "Clgtb", "Clgth", "Clgt",
        ],
        "cmp",
    ),
    (
        "CmpRI",
        &[
            "Ceqbi", "Ceqhi", "Ceqi", "Cgtbi", "Cgthi", "Cgti", "Clgtbi", "Clgthi", "Clgti",
        ],
        "cmp",
    ),
    ("HaltRR", &["Heq", "Hgt", "Hlgt"], "halt"),
    ("HaltRI", &["Heqi", "Hgti", "Hlgti"], "halt"),
    ("Br", &["Br"], "branch"),
    ("Bra", &["Bra"], "branch"),
    ("Brsl", &["Brsl"], "branch"),
    ("Brasl", &["Brasl"], "branch"),
    ("Bi", &["Bi"], "branch"),
    ("Iret", &["Iret"], "branch"),
    ("Bisled", &["Bisled"], "branch"),
    ("Bisl", &["Bisl"], "branch"),
    ("BrIf", &["Brz", "Brnz", "Brhz", "Brhnz"], "branch"),
    ("BiIf", &["Biz", "Binz", "Bihz", "Bihnz"], "branch"),
    ("Hint", &["Hbr", "Hbra", "Hbrr"], "hint"),
    ("StopSig", &["Stop"], "control"),
    ("Stopd", &["Stopd"], "control"),
    ("Nop", &["Lnop", "Nop"], "control"),
    ("SyncI", &["Sync", "Dsync"], "control"),
    ("Mfspr", &["Mfspr"], "control"),
    ("Mtspr", &["Mtspr"], "control"),
    ("Rdch", &["Rdch"], "channel"),
    ("Rchcnt", &["Rchcnt"], "channel"),
    ("Wrch", &["Wrch"], "channel"),
    ("FArith", &["Fa", "Fs", "Fm"], "fp"),
    ("FMulAdd", &["Fma", "Fms", "Fnms"], "fp"),
    ("FCompare", &["Fceq", "Fcgt", "Fcmeq", "Fcmgt"], "fp"),
    ("FConvert", &["Csflt", "Cuflt", "Cflts", "Cfltu"], "fp"),
    ("FEstimate", &["Frest", "Frsqest"], "fp"),
    ("FInterp", &["Fi"], "fp"),
    ("DArith", &["Dfa", "Dfs", "Dfm"], "fp"),
    ("DMulAdd", &["Dfma", "Dfms", "Dfnms", "Dfnma"], "fp"),
    ("DConvert", &["Frds", "Fesd"], "fp"),
    ("Fscrrd", &["Fscrrd"], "fp"),
    ("Fscrwr", &["Fscrwr"], "fp"),
    (
        "DAbsent",
        &["Dfceq", "Dfcmeq", "Dfcgt", "Dfcmgt", "Dftsv"],
        "fp",
    ),
];

/// One encoding: a decode clause with its fixed bits.
struct Enc {
    name: &'static str,
    class: &'static str,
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
/// `execute` through `spu_run`, and gives each clause's constructor.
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
        let _ = write!(text, "function clause {GROUP} {pat} = spu_run({body})\n\n");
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
        let k = seen.entry(ctor.clone()).or_default();
        let &(_, names, class) = FORMS
            .iter()
            .find(|(c, _, _)| *c == ctor)
            .ok_or_else(|| format!("decode clause of {ctor} is not in FORMS"))?;
        let name = *names
            .get(*k)
            .ok_or_else(|| format!("{ctor}: more decode clauses than names"))?;
        *k += 1;
        if let Some(o) = encs
            .iter()
            .find(|o| (u64::from(o.value) ^ p.value) & u64::from(o.mask) & p.mask == 0)
        {
            return Err(format!("{name} and {} share words", o.name));
        }
        encs.push(Enc {
            name,
            class,
            mask: p.mask as u32,
            value: p.value as u32,
        });
    }
    for (ctor, names, _) in FORMS {
        if seen.get(*ctor).copied().unwrap_or(0) != names.len() {
            return Err(format!("{ctor}: the decode clauses and the names differ"));
        }
    }
    Ok((m, encs))
}

const HEADER: &str = "\
//! Generated by relift-cpu-spu-gen from `cpus/spu/sail/prelude.sail`,
//! `spu.sail`, `control.sail`, `fp.sail` and `run.sail` (relift's own model of the SPU
//! ISA 1.2) with the
//! Sail library at c44944f11b71e5c9bd4b30cdbf79ea32f6dcf456.
//! Do not edit; see `cpus/spu/gen/README.md` to regenerate.
";

fn write_table(encs: &[Enc]) -> String {
    let mut s = String::from(HEADER);
    s.push_str("\n/// An SPU encoding: a decode clause of the model.\n");
    s.push_str("#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]\npub enum Encoding {\n");
    for e in encs {
        let _ = writeln!(s, "    /// `{}`.", e.name.to_ascii_lowercase());
        let _ = writeln!(s, "    {},", e.name);
    }
    s.push_str("}\n\n/// Every encoding with its fixed bits and its template class, in the\n/// model's decode order.\n");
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

fn write_lift(m: &Model, encs: &[Enc]) -> Result<String, String> {
    let mut s = String::from(HEADER);
    s.push_str("\n#![allow(non_snake_case, unused, clippy::all)]\n\n");
    s.push_str("use relift_ir::{BinOp, Builder, CmpOp, Order, UnOp, Width};\n\n");
    s.push_str("use super::rt::{self, St, Target};\nuse super::{GenFn, LiftError};\nuse crate::decode::Encoding;\nuse crate::regs;\n\n");
    let mut fails = Vec::new();
    let mut ok = Vec::new();
    for e in encs {
        match stage::template::<Spu>(m, e) {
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
            "usage: relift-cpu-spu-gen gen SAIL_LIB MODEL_DIR decode|lift | try SAIL_LIB MODEL_DIR NAME..."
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
                    Some(e) => match stage::template::<Spu>(&m, e) {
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
