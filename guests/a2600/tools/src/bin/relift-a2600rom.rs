//! `relift-a2600rom`: print the size, bankswitch scheme, banks, RAM and the
//! reasons for the choice of an Atari 2600 cartridge image.

use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_a2600_formats::{Cartridge, Scheme};
use relift_a2600_tools::{input, print_json, run};
use serde_json::{Value, json};

/// Inspect Atari 2600 cartridge images.
#[derive(Parser, Debug)]
#[command(name = "relift-a2600rom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the size, scheme, banks, RAM and the ambiguity of an image.
    Info {
        /// The cartridge image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
        /// Use this scheme instead of detecting one (`f8`, `f6sc`, `3e`, ...).
        #[arg(long)]
        scheme: Option<String>,
    },
    /// List the scheme names.
    Schemes,
}

fn main() -> ExitCode {
    run::<Cli>("relift-a2600rom", |cli| match cli.command {
        Command::Info { file, json, scheme } => {
            let rom = input(&file)?;
            let cart = Cartridge::parse(&rom, scheme.as_deref())
                .map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&to_json(&cart))
            } else {
                print_text(&cart);
                Ok(())
            }
        }
        Command::Schemes => {
            for s in Scheme::ALL {
                println!("{}", s.name());
            }
            Ok(())
        }
    })
}

fn to_json(c: &Cartridge) -> Value {
    let d = &c.decision;
    json!({
        "len": c.len,
        "scheme": d.scheme.name(),
        "source": d.source.name(),
        "superchip": d.superchip,
        "banks": d.banks,
        "bank_size": d.scheme.bank_size(),
        "ram_bytes": d.ram_bytes,
        "detect_only": d.scheme.detect_only(),
        "ambiguous": d.ambiguous,
        "alternatives": d.alternatives.iter().map(|s| s.name()).collect::<Vec<_>>(),
        "reasons": d.reasons,
    })
}

fn print_text(c: &Cartridge) {
    let d = &c.decision;
    println!("size: {} bytes", c.len);
    println!(
        "scheme: {}{} ({})",
        d.scheme.name(),
        if d.superchip { "+superchip" } else { "" },
        d.source.name()
    );
    println!("banks: {} x {} bytes", d.banks, d.scheme.bank_size());
    println!("ram: {} bytes", d.ram_bytes);
    if d.scheme.detect_only() {
        println!("note: detected only, the runtime does not model this scheme");
    }
    if d.ambiguous {
        let alt: Vec<_> = d.alternatives.iter().map(|s| s.name()).collect();
        println!("ambiguous: yes, also fits {}", alt.join(", "));
    } else {
        println!("ambiguous: no");
    }
    for r in &d.reasons {
        println!("reason: {r}");
    }
}
