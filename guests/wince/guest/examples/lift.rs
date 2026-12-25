//! Discovers and lifts a CE ARM program and prints the counts: functions,
//! instructions, imports by DLL and the instructions that did not lift.
//!
//! `cargo run -p relift-wince --example lift -- PROGRAM [--json] [--v4]`

use std::collections::BTreeMap;
use std::process::ExitCode;

use relift_cpu_arm32::decode::Profile;
use relift_wince::{Program, lift};
use serde_json::json;

fn main() -> ExitCode {
    let mut path = None;
    let mut as_json = false;
    let mut profile = Profile::V5te;
    for a in std::env::args().skip(1) {
        match a.as_str() {
            "--json" => as_json = true,
            "--v4" => profile = Profile::V4t,
            _ => path = Some(a),
        }
    }
    let Some(path) = path else {
        eprintln!("usage: lift PROGRAM [--json] [--v4]");
        return ExitCode::from(2);
    };
    let bytes = match std::fs::read(&path) {
        Ok(b) => b,
        Err(e) => {
            eprintln!("{path}: {e}");
            return ExitCode::from(2);
        }
    };
    let program = match Program::parse(&bytes) {
        Ok(p) => p.with_profile(profile),
        Err(e) => {
            eprintln!("{path}: {e}");
            return ExitCode::from(1);
        }
    };
    let lifted = lift(&program);
    let found = &lifted.found;
    let mut by_dll: BTreeMap<&str, Vec<String>> = BTreeMap::new();
    for id in found.used_imports() {
        let i = &program.imports[id as usize];
        let name = match &i.symbol {
            relift_wince::Symbol::Ordinal(o) => format!("#{o}"),
            relift_wince::Symbol::Name(n) => n.clone(),
        };
        by_dll.entry(i.dll.as_str()).or_default().push(name);
    }
    if as_json {
        let rows: Vec<_> = found
            .unlifted
            .iter()
            .map(|u| {
                json!({
                    "at": format!("{:#010x}", u.at.addr),
                    "thumb": u.at.thumb,
                    "function": format!("{:#010x}", u.function.addr),
                    "message": u.message,
                    "raw": format!("{:#x}", u.raw),
                })
            })
            .collect();
        let out = json!({
            "functions": found.functions(),
            "instructions": found.instructions,
            "candidates": found.candidates,
            "dropped": found.dropped,
            "imports": by_dll,
            "import_sites": found.import_sites.len(),
            "unresolved": found.unresolved.len(),
            "unlifted": rows,
        });
        println!("{out:#}");
    } else {
        println!(
            "{} functions, {} instructions, {} pointer candidates ({} dropped)",
            found.functions(),
            found.instructions,
            found.candidates,
            found.dropped
        );
        println!(
            "{} import sites, {} unresolved transfers",
            found.import_sites.len(),
            found.unresolved.len()
        );
        for (dll, names) in &by_dll {
            println!("import {dll}: {}", names.join(" "));
        }
        for u in &found.unlifted {
            println!(
                "unlifted {:#010x} in {:#010x}: {} ({:#x})",
                u.at.addr, u.function.addr, u.message, u.raw
            );
        }
    }
    ExitCode::from(u8::from(!found.unlifted.is_empty()))
}
