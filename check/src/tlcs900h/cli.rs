//! `relift-check --oracle ares-tlcs900h ...`

use std::path::PathBuf;
use std::process::ExitCode;

use super::ares;
use crate::z80::ares::binary;
use crate::z80::mutate::Mutation;

pub const USAGE: &str = "\
usage: relift-check --oracle ares-tlcs900h rand N SEED [--irq] [--ngp-bus] > IN.jsonl
       relift-check --oracle ares-tlcs900h compare IN.jsonl OUT.jsonl
       relift-check --oracle ares-tlcs900h run [N [SEED]] [--bin FILE] [--all] [--ngp-bus] [--mutate [flip-const|drop-set]]
run feeds random states to the ares oracle (--bin, RELIFT_ARES_TLCS900H or
~/.cache/relift/ares-oracle/bin/tlcs900h-step, built by check/oracle/ares/build-step.sh):
N states per form (every defined opcode under every prefix byte, so every addressing
mode), then 10 N per interrupt entry; default 20 and seed 31. --all lists every form
that differs. --mutate breaks every lifted block and succeeds when at least 95% of the
forms catch it. --ngp-bus runs every state on a two-speed 8/16-bit bus with wait states
from a random prefetch queue, lifted with the prefetch queue model.";

fn ares_run(args: &[String]) -> Result<bool, String> {
    let mut nums = Vec::new();
    let mut bin = binary("RELIFT_ARES_TLCS900H", "tlcs900h-step");
    let mut mutation = None;
    let mut all = false;
    let mut ngp = false;
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--bin" => {
                bin = PathBuf::from(args.get(i + 1).ok_or("--bin needs a file")?);
                i += 1;
            }
            "--all" => all = true,
            "--ngp-bus" => ngp = true,
            "--mutate" => {
                mutation = Some(match args.get(i + 1).and_then(|v| Mutation::parse(v)) {
                    Some(m) => {
                        i += 1;
                        m
                    }
                    None => Mutation::FlipConst,
                });
            }
            a => nums.push(a.parse::<u64>().map_err(|_| format!("bad number {a}"))?),
        }
        i += 1;
    }
    if !bin.exists() {
        return Err(format!(
            "{} is missing; build it with check/oracle/ares/build-step.sh",
            bin.display()
        ));
    }
    let n = nums.first().copied().unwrap_or(20) as usize;
    ares::check(
        n,
        nums.get(1).copied().unwrap_or(31),
        &bin,
        mutation,
        all,
        ngp,
    )
}

fn run(args: &[String]) -> Result<bool, String> {
    let Some((sub, rest)) = args.split_first() else {
        return Err("bad arguments".into());
    };
    match (sub.as_str(), rest) {
        ("rand", [n, seed, rest @ ..]) => {
            let n = n.parse().map_err(|_| "N is not a number")?;
            let seed = seed.parse().map_err(|_| "SEED is not a number")?;
            let ngp = rest.iter().any(|f| f == "--ngp-bus");
            let irq = rest.iter().any(|f| f == "--irq");
            if rest.iter().any(|f| f != "--ngp-bus" && f != "--irq") {
                return Err("rand takes N SEED [--irq] [--ngp-bus]".into());
            }
            let lines = if irq {
                ares::irq_states(n, seed, ngp)
            } else {
                ares::states(n, seed, ngp)
            };
            println!("{}", lines.join("\n"));
            Ok(true)
        }
        ("compare", [input, output]) => {
            let ins = std::fs::read_to_string(input).map_err(|e| format!("{input}: {e}"))?;
            let outs = std::fs::read_to_string(output).map_err(|e| format!("{output}: {e}"))?;
            let mut rep = ares::Report {
                verbose: true,
                ..ares::Report::default()
            };
            ares::compare(&ins, &outs, None, &mut rep);
            rep.print(&format!("{input} against {output}"), true);
            Ok(rep.unexplained == 0)
        }
        ("run", rest) => ares_run(rest),
        _ => Err(format!("unknown command {sub}")),
    }
}

/// Handles `--oracle ares-tlcs900h ...`; `None` when the arguments are for
/// another oracle.
pub fn dispatch(args: &[String]) -> Option<ExitCode> {
    let i = args.iter().position(|a| a == "--oracle")?;
    if args.get(i + 1).map(String::as_str) != Some("ares-tlcs900h") {
        return None;
    }
    let rest: Vec<String> = args
        .iter()
        .enumerate()
        .filter(|(j, _)| *j != i && *j != i + 1)
        .map(|(_, a)| a.clone())
        .collect();
    Some(match run(&rest) {
        Ok(true) => ExitCode::SUCCESS,
        Ok(false) => ExitCode::FAILURE,
        Err(e) => {
            eprintln!("{e}\n{USAGE}");
            ExitCode::from(2)
        }
    })
}
