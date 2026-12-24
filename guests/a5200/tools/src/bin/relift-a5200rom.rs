//! `relift-a5200rom`: print the layout of an Atari 5200 cartridge image, or
//! check the size of a user-supplied BIOS.

use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_a5200_formats::{Cartridge, check_bios};
use relift_a5200_tools::{input, print_json, run};
use serde_json::{Value, json};

/// Inspect Atari 5200 cartridge images.
#[derive(Parser, Debug)]
#[command(name = "relift-a5200rom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the size, layout and mirroring of an image.
    Info {
        /// The cartridge image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
        /// Use this layout (`one-chip`, `two-chip`, `4k`, `8k`, `32k`, `40k`).
        #[arg(long)]
        layout: Option<String>,
    },
    /// Check that a file has the size of a BIOS.
    Bios {
        /// The BIOS image.
        file: PathBuf,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-a5200rom", |cli| match cli.command {
        Command::Info { file, json, layout } => {
            let rom = input(&file)?;
            let cart = Cartridge::parse(&rom, layout.as_deref())
                .map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&to_json(&cart))
            } else {
                print_text(&cart);
                Ok(())
            }
        }
        Command::Bios { file } => {
            let rom = input(&file)?;
            check_bios(&rom).map_err(|e| format!("{}: {e}", file.display()))?;
            println!("bios: {} bytes, ok", rom.len());
            Ok(())
        }
    })
}

fn to_json(c: &Cartridge) -> Value {
    let l = &c.layout;
    json!({
        "len": c.len,
        "kind": format!("{:?}", l.kind),
        "chips": l.chips.map(|x| format!("{x:?}")),
        "load_addr": l.load_addr,
        "banks": l.banks,
        "mirrors": l.mirrors,
        "hotspots": l.hotspots,
        "reset": c.reset,
        "ambiguous": l.ambiguous,
        "source": l.source.name(),
        "reasons": l.reasons,
    })
}

fn print_text(c: &Cartridge) {
    let l = &c.layout;
    println!("size: {} bytes", c.len);
    println!("kind: {:?} ({})", l.kind, l.source.name());
    if let Some(x) = l.chips {
        println!("chips: {x:?}");
    }
    println!(
        "load: ${:04X}, mirrors {}, banks {}",
        l.load_addr, l.mirrors, l.banks
    );
    println!("reset: ${:04X}", c.reset);
    println!("ambiguous: {}", if l.ambiguous { "yes" } else { "no" });
    for r in &l.reasons {
        println!("reason: {r}");
    }
}
