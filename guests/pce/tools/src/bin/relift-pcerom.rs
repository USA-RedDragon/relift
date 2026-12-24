//! `relift-pcerom`: print the layout of a PC Engine / TurboGrafx-16 HuCard
//! image, or check the size of a user-supplied system card.

use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand, ValueEnum};
use relift_pce_formats::{Card, Options, System, check_syscard};
use relift_pce_tools::{input, print_json, run};
use serde_json::{Value, json};

/// Inspect PC Engine cards.
#[derive(Parser, Debug)]
#[command(name = "relift-pcerom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Clone, Copy, Debug, ValueEnum)]
enum Console {
    Pce,
    Supergrafx,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the layout, header and mapper of a card.
    Info {
        /// The card image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
        /// Force the bit order: `normal` or `reversed`.
        #[arg(long)]
        bits: Option<String>,
        /// Force the console.
        #[arg(long, value_enum)]
        console: Option<Console>,
    },
    /// Check that a file has the size of a system card.
    Syscard {
        /// The system card image.
        file: PathBuf,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-pcerom", |cli| match cli.command {
        Command::Info {
            file,
            json,
            bits,
            console,
        } => {
            let bytes = input(&file)?;
            let ext = file
                .extension()
                .and_then(|e| e.to_str())
                .map(str::to_ascii_lowercase);
            let reversed = match bits.as_deref() {
                None => None,
                Some("normal") => Some(false),
                Some("reversed") => Some(true),
                Some(o) => return Err(format!("--bits takes normal or reversed, not {o}").into()),
            };
            let system = console.map(|c| match c {
                Console::Pce => System::Pce,
                Console::Supergrafx => System::SuperGrafx,
            });
            let card = Card::parse(&bytes, ext.as_deref(), Options { reversed, system })
                .map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&to_json(&card))
            } else {
                print_text(&card);
                Ok(())
            }
        }
        Command::Syscard { file } => {
            let bytes = input(&file)?;
            check_syscard(&bytes).map_err(|e| format!("{}: {e}", file.display()))?;
            println!("syscard: {} bytes, ok", bytes.len());
            Ok(())
        }
    })
}

fn to_json(c: &Card) -> Value {
    json!({
        "file_len": c.file_len,
        "copier_header": c.copier_header,
        "reversed": c.reversed,
        "system": c.system.name(),
        "mapper": c.mapper.name(),
        "banks": c.banks,
        "reset": c.reset,
        "ambiguous": c.ambiguous,
        "reasons": c.reasons,
    })
}

fn print_text(c: &Card) {
    println!("size: {} bytes, {} banks of 8 KiB", c.file_len, c.banks);
    println!("system: {}", c.system.name());
    println!("mapper: {}", c.mapper.name());
    println!(
        "copier header: {}",
        if c.copier_header { "yes" } else { "no" }
    );
    println!("bits: {}", if c.reversed { "reversed" } else { "normal" });
    println!("reset: ${:04X}", c.reset);
    println!("ambiguous: {}", if c.ambiguous { "yes" } else { "no" });
    for r in &c.reasons {
        println!("reason: {r}");
    }
}
