//! Generates the A64 lifting templates in `cpus/arm64/src/lift/sail/generated`
//! from the sail-arm model. Run it only to regenerate; normal builds use the
//! committed output.
//!
//! ```text
//! relift-cpu-arm64-gen classes
//! relift-cpu-arm64-gen parse-all SAIL_LIB MODEL_SRC
//! relift-cpu-arm64-gen try SAIL_LIB MODEL_SRC ENCODING...
//! relift-cpu-arm64-gen gen SAIL_LIB MODEL_SRC ENCODING_LIST CLASS > OUT
//! relift-cpu-arm64-gen oracle SAIL_LIB MODEL_SRC
//! relift-cpu-arm64-gen oracle-word SAIL_LIB MODEL_SRC HEX
//! ```
//!
//! `gen` writes each class file with its runs of builder calls as the
//! tables the lifter runs (`tables.rs`).
//!
//! `SAIL_LIB` is the `lib` directory of the Sail compiler sources and
//! `MODEL_SRC` the `arm-v9.4-a/src` directory of sail-arm. `gen` prints the
//! templates of the listed encodings in one class ([`CLASSES`]), the file
//! `cpus/arm64/src/lift/sail/generated/CLASS.rs`. `oracle` serves
//! `relift-check --oracle cmd:...` requests for the pointer authentication
//! forms from the model evaluated concretely (see `oracle.rs`);
//! `oracle-word` runs one word on a fixed state and prints the outcome.

mod cut;
mod oracle;
mod tables;
mod template;

use relift_sail::{model, stage};

use std::fmt::Write as _;
use std::process::ExitCode;

use relift_cpu_arm64::cpu::Va;
use relift_cpu_arm64::decode::Encoding;
use relift_cpu_arm64::lift::sail::FormLine;

fn main() -> ExitCode {
    let run = std::thread::Builder::new()
        .stack_size(256 << 20)
        .spawn(real_main)
        .expect("spawns the worker thread");
    run.join().expect("worker finishes")
}

fn by_name(n: &str) -> Option<Encoding> {
    Encoding::all().find(|e| e.name() == n)
}

/// The sail-arm commit the committed output is generated from.
const SAIL_ARM: &str = "5416ef6b43e9527c38dc71fb752259c1d01a47e1";

/// The rems-project/sail commit whose `lib` the generator reads.
const SAIL_LIB: &str = "c44944f11b71e5c9bd4b30cdbf79ea32f6dcf456";

/// The output files, one per instruction class.
const CLASSES: [&str; 18] = [
    "int",
    "ldst",
    "excl",
    "branch",
    "system",
    "simd_ldst_multi",
    "simd_ldst_multi_post",
    "simd_ldst_single",
    "simd_same",
    "simd_same_ext",
    "simd_shift",
    "simd_shift_narrow",
    "simd_shift_scalar",
    "simd_misc",
    "simd_elem",
    "simd_elem_sat",
    "simd_other",
    "fp",
];

/// The class of an encoding, from its AARCHMRS name.
fn class_of(name: &str) -> &'static str {
    let has = |s: &str| name.contains(s);
    if has("float") {
        "fp"
    } else if has("asimd") || has("asisd") || has("crypto") {
        simd_class(name)
    } else if has("_ldstexclr") || has("_ldstord") {
        "excl"
    } else if has("_ldst") || has("loadlit") {
        "ldst"
    } else if has("branch") {
        "branch"
    } else if has("hints") || has("barriers") || has("system") || has("exception") || has("pstate")
    {
        "system"
    } else {
        "int"
    }
}

/// The file of a SIMD encoding, by its AARCHMRS group, so no file grows
/// past about 2 MB.
fn simd_class(name: &str) -> &'static str {
    let group = name
        .split('_')
        .find(|p| p.starts_with("asimd") || p.starts_with("asisd") || p.starts_with("crypto"))
        .unwrap_or("");
    match group {
        "asisdlse" => "simd_ldst_multi",
        "asisdlsep" => "simd_ldst_multi_post",
        "asisdlso" | "asisdlsop" => "simd_ldst_single",
        g if g.starts_with("asimdsame2")
            || g.starts_with("asisdsame2")
            || g.ends_with("fp16")
                && (g.starts_with("asimdsame") || g.starts_with("asisdsame")) =>
        {
            "simd_same_ext"
        }
        g if g.starts_with("asimdsame") || g.starts_with("asisdsame") => "simd_same",
        "asimdshf" if name.ends_with("_N") || name.ends_with("_C") => "simd_shift_narrow",
        "asimdshf" => "simd_shift",
        "asisdshf" => "simd_shift_scalar",
        g if g.starts_with("asimdmisc")
            || g.starts_with("asisdmisc")
            || g == "asimdall"
            || g == "asisdpair"
            || g == "asisdone" =>
        {
            "simd_misc"
        }
        "asimdelem" | "asisdelem" if name.starts_with("SQ") => "simd_elem_sat",
        "asimdelem" | "asisdelem" => "simd_elem",
        _ => "simd_other",
    }
}

/// `lines` with the first occurrence of each `(from, to)` among its frame
/// lines replaced.
fn renamed(lines: &[stage::Line], subs: &[(String, String)]) -> Vec<stage::Line> {
    let mut done = vec![false; subs.len()];
    lines
        .iter()
        .map(|l| match l {
            stage::Line::Raw(r) => {
                let mut r = r.clone();
                for (k, (from, to)) in subs.iter().enumerate() {
                    if !done[k] && r.contains(from.as_str()) {
                        r = r.replacen(from.as_str(), to, 1);
                        done[k] = true;
                    }
                }
                stage::Line::Raw(r)
            }
            l => l.clone(),
        })
        .collect()
}

fn header(class: &str) -> String {
    format!(
        "//! Generated by relift-cpu-arm64-gen from sail-arm {SAIL_ARM} and the Sail
//! library at {SAIL_LIB}: the `{class}` templates. Do not edit; see
//! `cpus/arm64/gen/README.md` to regenerate. Derived from sail-arm
//! (BSD-3-Clause-Clear, see `NOTICE-sail-arm` next to this crate's
//! manifest); the Sail library parts are BSD-2-Clause.

#![allow(non_snake_case, unused, clippy::all)]

use relift_ir::{{AtomicOp, BinOp, Builder, CmpOp, CryptoOp, Endian, FpOp, FpRound, Order, UnOp, Width}};

use crate::decode::{{Encoding, Feature}};
use crate::lift::LiftError;
use crate::lift::sail::{{GenFn, align, half}};
use crate::lift::sail::rt::{{self, Kind, St, Target}};
use crate::regs;
"
    )
}

#[cfg(test)]
#[test]
fn header_names_the_pinned_models_without_a_release_version() {
    let header = header("int");
    assert_eq!(
        header.lines().next(),
        Some(
            format!("//! Generated by relift-cpu-arm64-gen from sail-arm {SAIL_ARM} and the Sail")
                .as_str()
        )
    );
    assert!(header.contains(SAIL_LIB));
}

fn real_main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.len() == 1 && args[0] == "classes" {
        return print_classes();
    }
    if args.len() < 3 {
        eprintln!("usage: see the crate documentation");
        return ExitCode::from(2);
    }
    let m = match model::Model::load(args[1].as_ref(), args[2].as_ref(), cut::ARM64_SRC_FILES) {
        Ok(m) => m,
        Err(e) => {
            eprintln!("cannot load the model: {e}");
            return ExitCode::FAILURE;
        }
    };
    if matches!(args[0].as_str(), "try" | "gen")
        && let Err(e) = cut::verify_crypto(&m)
    {
        eprintln!("the cipher cut differs from the model: {e}");
        return ExitCode::FAILURE;
    }
    if matches!(args[0].as_str(), "try" | "gen")
        && let Err(e) = cut::verify_pac(&m)
    {
        eprintln!("the pointer authentication cut differs from the model: {e}");
        return ExitCode::FAILURE;
    }
    match args[0].as_str() {
        "oracle" => match cut::with_layout(
            match std::env::var("RELIFT_ORACLE_LAYOUT").as_deref() {
                Ok("47d") => relift_cpu_arm64::cpu::Va::BITS47_TBID,
                Ok("39d") => relift_cpu_arm64::cpu::Va::BITS39_TBID,
                _ => relift_cpu_arm64::cpu::Va::BITS39,
            },
            || oracle::serve(&m),
        ) {
            Ok(()) => ExitCode::SUCCESS,
            Err(e) => {
                eprintln!("oracle: {e}");
                ExitCode::FAILURE
            }
        },
        "oracle-word" if args.len() == 4 => {
            let Ok(word) = u32::from_str_radix(args[3].trim_start_matches("0x"), 16) else {
                eprintln!("oracle-word: not a hex word");
                return ExitCode::from(2);
            };
            let mut st = oracle::State {
                pc: 0x100_1000_0000,
                sp: 0x100_2000_2000,
                mem: vec![0; 0x4000],
                ..oracle::State::default()
            };
            for (i, x) in st.x.iter_mut().enumerate() {
                *x = 0x0000_0010_0200_0000 + 8 * i as u64;
            }
            let t = std::time::Instant::now();
            match oracle::run(&m, word, &st) {
                Ok(oracle::Outcome::Done(s)) => {
                    for (i, x) in s.x.iter().enumerate() {
                        println!("x{i} {x:#018x}");
                    }
                    println!("sp {:#018x}\npc {:#018x}\nnzcv {:?}", s.sp, s.pc, s.nzcv);
                }
                r => println!("{r:?}"),
            }
            eprintln!("{:?}", t.elapsed());
            ExitCode::SUCCESS
        }
        "parse-all" => {
            let (ok, bad) = m.parse_all();
            println!("{ok} functions parsed, {} failed", bad.len());
            for (name, err) in bad.iter().take(40) {
                println!("  {name}: {err}");
            }
            ExitCode::SUCCESS
        }
        "try" => {
            relift_sail::eval::set_trace(true);
            for n in &args[3..] {
                let (name, part) = match n.split_once('@') {
                    Some((a, b)) => (a, b.split_once('=')),
                    None => (n.as_str(), None),
                };
                let Some(enc) = by_name(name) else {
                    println!("{n}: no such encoding");
                    continue;
                };
                let hex =
                    |s: &str| u32::from_str_radix(s.trim_start_matches("0x"), 16).unwrap_or(0);
                let r = match part {
                    Some((f, v)) => template::template_part(&m, enc, hex(f), hex(v)),
                    None => template::template(&m, enc),
                };
                match r {
                    Ok(t) => println!("{}", t.code),
                    Err(e) => println!("{n}: FAIL {e}"),
                }
            }
            ExitCode::SUCCESS
        }
        "gen" if args.len() == 5 && CLASSES.contains(&args[4].as_str()) => {
            let class = args[4].as_str();
            let list = std::fs::read_to_string(&args[3]).expect("reads the encoding list");
            let mut lines: Vec<&str> = list
                .lines()
                .map(str::trim)
                .filter(|l| !l.is_empty() && !l.starts_with('#'))
                .collect();
            lines.sort();
            lines.dedup();
            let forms: Vec<(&str, FormLine)> = lines
                .iter()
                .filter_map(|l| Some((*l, FormLine::parse(l)?)))
                .collect();
            if forms.len() != lines.len() {
                eprintln!("forms.txt has a line that is not NAME or NAME@FIX=VAL[+FEATURE]");
                return ExitCode::FAILURE;
            }
            let mut body = header(class);
            let path = format!("cpus/arm64/src/lift/sail/generated/{class}.rs");
            let mut pass = relift_sail::tables::Pass::new(&tables::SPEC, &path);
            let mut table = String::new();
            let mut parts = String::new();
            let mut layouts = String::new();
            let (mut ok, mut bad) = (0, 0);
            for (text, f) in forms
                .iter()
                .filter(|(_, f)| class_of(f.encoding.name()) == class)
            {
                let enc = f.encoding;
                let r = if f.fix == 0 {
                    template::template(&m, enc)
                } else {
                    template::template_part(&m, enc, f.fix, f.val)
                };
                match r {
                    Ok(t) => {
                        body.push('\n');
                        match pass.template(&t.lines) {
                            Ok(l) => body.push_str(&stage::render(&l)),
                            Err(e) => {
                                eprintln!("{e}");
                                return ExitCode::FAILURE;
                            }
                        }
                        let n = enc.name();
                        if f.fix == 0 {
                            let _ = writeln!(table, "Encoding::{n} => {n},");
                        } else {
                            let fname = template::part_fn(enc, f.fix, f.val);
                            let feat = match f.feature {
                                Some(x) => format!("Some(Feature::{x:?})"),
                                None => "None".to_string(),
                            };
                            let _ = writeln!(
                                parts,
                                "Encoding::{n} if word & {:#010x} == {:#010x} => ({fname}, {feat}),",
                                f.fix, f.val
                            );
                        }
                        ok += 1;
                        for va in Va::ALL.into_iter().filter(|v| *v != Va::BITS39) {
                            let other = cut::with_layout(va, || {
                                if f.fix == 0 {
                                    template::template(&m, enc)
                                } else {
                                    template::template_part(&m, enc, f.fix, f.val)
                                }
                            });
                            match other {
                                Ok(o) if o.code != t.code => {
                                    let base = template::part_fn(enc, f.fix, f.val);
                                    let fname = format!(
                                        "{base}_va{}{}",
                                        va.bits,
                                        match (va.tbi, va.tbid) {
                                            (false, _) => "",
                                            (true, false) => "t",
                                            (true, true) => "d",
                                        }
                                    );
                                    body.push('\n');
                                    let lines = renamed(
                                        &o.lines,
                                        &[
                                            (format!("`{base}`"), format!("`{fname}`")),
                                            (format!("fn {base}("), format!("fn {fname}(")),
                                        ],
                                    );
                                    match pass.template(&lines) {
                                        Ok(l) => body.push_str(&stage::render(&l)),
                                        Err(e) => {
                                            eprintln!("{e}");
                                            return ExitCode::FAILURE;
                                        }
                                    }
                                    let cond = if f.fix == 0 {
                                        String::new()
                                    } else {
                                        format!(" if word & {:#010x} == {:#010x}", f.fix, f.val)
                                    };
                                    let _ = writeln!(
                                        layouts,
                                        "(Encoding::{n}, {}, {}, {}){cond} => {fname},",
                                        va.bits, va.tbi, va.tbid
                                    );
                                }
                                Ok(_) => {}
                                Err(e) => {
                                    eprintln!("{text} for {va}: {e}");
                                    bad += 1;
                                }
                            }
                        }
                    }
                    Err(e) => {
                        eprintln!("{text}: {e}");
                        bad += 1;
                    }
                }
            }
            body.push_str(
                "\n/// The generated template of `enc`, if there is one.\npub(crate) fn template(enc: Encoding) -> Option<GenFn> {\nSome(match enc {\n",
            );
            body.push_str(&table);
            body.push_str("_ => return None,\n})\n}\n");
            body.push_str(
                "\n/// The generated template of the part of `enc` that `word` is in, and the feature the part needs, if\n/// there is one.\npub(crate) fn part(enc: Encoding, word: u32) -> Option<(GenFn, Option<Feature>)> {\nSome(match enc {\n",
            );
            body.push_str(&parts);
            body.push_str("_ => return None,\n})\n}\n");
            body.push_str(
                "\n/// The template of `enc` (the word `word`) for an address layout other than the 39-bit one without\n/// top-byte ignore, where its code differs, if there is one.\npub(crate) fn layout(enc: Encoding, word: u32, va: crate::cpu::Va) -> Option<GenFn> {\nSome(match (enc, va.bits, va.tbi, va.tbid) {\n",
            );
            body.push_str(&layouts);
            body.push_str("_ => return None,\n})\n}\n");
            print!("{}", pass.finish(&body));
            eprintln!("{ok} templates generated, {bad} failed");
            if bad == 0 {
                ExitCode::SUCCESS
            } else {
                ExitCode::FAILURE
            }
        }
        _ => {
            eprintln!("usage: see the crate documentation");
            ExitCode::from(2)
        }
    }
}

/// `relift-cpu-arm64-gen classes` prints the class names, one per line.
fn print_classes() -> ExitCode {
    for c in CLASSES {
        println!("{c}");
    }
    ExitCode::SUCCESS
}
