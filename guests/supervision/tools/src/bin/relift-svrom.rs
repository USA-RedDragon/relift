//! `relift-svrom`: print the size, banks and vectors of a Supervision cartridge
//! image.

use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_supervision_formats::{BANK, Cartridge};
use relift_supervision_tools::{input, print_json, run};
use serde_json::{Value, json};

/// Inspect Supervision cartridge images.
#[derive(Parser, Debug)]
#[command(name = "relift-svrom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the size, banks and vectors of an image.
    Info {
        /// The cartridge image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-svrom", |cli| match cli.command {
        Command::Info { file, json } => {
            let rom = input(&file)?;
            let cart = Cartridge::parse(&rom).map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&to_json(&cart))
            } else {
                print_text(&cart);
                Ok(())
            }
        }
    })
}

fn to_json(c: &Cartridge) -> Value {
    json!({
        "len": c.len,
        "banks": c.banks,
        "bank_size": BANK,
        "fixed_bank": c.fixed_bank,
        "nmi": c.vectors.nmi,
        "reset": c.vectors.reset,
        "irq": c.vectors.irq,
    })
}

fn print_text(c: &Cartridge) {
    println!("size: {} bytes", c.len);
    println!(
        "banks: {} x {BANK} bytes, bank {} fixed at 0xC000",
        c.banks, c.fixed_bank
    );
    println!(
        "vectors: nmi {:#06x} reset {:#06x} irq {:#06x}",
        c.vectors.nmi, c.vectors.reset, c.vectors.irq
    );
}
