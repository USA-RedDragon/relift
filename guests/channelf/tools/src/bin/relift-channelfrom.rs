//! `relift-channelfrom`: print the size, board and the reasons for the choice of a
//! Channel F cartridge image, or check a BIOS image's size.

use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_channelf_formats::{Bios, Board, Cartridge};
use relift_channelf_tools::{input, print_json, run};
use serde_json::{Value, json};

/// Inspect Channel F cartridge images.
#[derive(Parser, Debug)]
#[command(name = "relift-channelfrom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the size, board and the ambiguity of an image.
    Info {
        /// The cartridge image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
        /// Use this board instead of detecting one.
        #[arg(long)]
        board: Option<String>,
    },
    /// Check that a user-supplied BIOS image has the right size.
    Bios {
        /// The BIOS image, or - for stdin.
        file: PathBuf,
    },
    /// List the board names.
    Boards,
}

fn main() -> ExitCode {
    run::<Cli>("relift-channelfrom", |cli| match cli.command {
        Command::Info { file, json, board } => {
            let rom = input(&file)?;
            let cart = Cartridge::parse(&rom, board.as_deref())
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
            let b = Bios::check(&rom).map_err(|e| format!("{}: {e}", file.display()))?;
            print_json(&json!({ "ok": true, "psus": b.psus }))
        }
        Command::Boards => {
            for b in Board::ALL {
                println!("{}", b.name());
            }
            Ok(())
        }
    })
}

fn to_json(c: &Cartridge) -> Value {
    let d = &c.decision;
    json!({
        "len": c.len,
        "board": d.board.name(),
        "source": d.source.name(),
        "ram_bytes": d.ram_bytes,
        "ambiguous": d.ambiguous,
        "alternatives": d.alternatives.iter().map(|b| b.name()).collect::<Vec<_>>(),
        "reasons": d.reasons,
    })
}

fn print_text(c: &Cartridge) {
    let d = &c.decision;
    println!("size: {} bytes", c.len);
    println!("board: {} ({})", d.board.name(), d.source.name());
    println!("ram: {} bytes", d.ram_bytes);
    if d.ambiguous {
        let alt: Vec<_> = d.alternatives.iter().map(|b| b.name()).collect();
        println!("ambiguous: yes, also fits {}", alt.join(", "));
    } else {
        println!("ambiguous: no");
    }
    for r in &d.reasons {
        println!("reason: {r}");
    }
}
