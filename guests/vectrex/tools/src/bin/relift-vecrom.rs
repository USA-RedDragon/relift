//! `relift-vecrom`: print the layout and header of a Vectrex cartridge, or
//! check a user-supplied system ROM.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_vectrex_formats::rom::VECTORS;
use relift_vectrex_formats::{Cartridge, Header, SystemRom};
use relift_vectrex_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect Vectrex images.
#[derive(Parser, Debug)]
#[command(name = "relift-vecrom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the size, banking and each bank's header.
    Info {
        /// The image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// Check a system ROM image the user supplies: size and vectors.
    Rom {
        /// The image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-vecrom", |cli| match cli.command {
        Command::Info { file, json } => {
            let bytes = input(&file)?;
            let cart = Cartridge::parse(&bytes).map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&to_json(&cart))
            } else {
                print_text(&cart)
            }
        }
        Command::Rom { file, json } => {
            let bytes = input(&file)?;
            let rom = SystemRom::parse(&bytes).map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                let v: serde_json::Map<String, Value> = VECTORS
                    .iter()
                    .zip(rom.vectors)
                    .map(|(n, a)| ((*n).to_string(), json!(a)))
                    .collect();
                print_json(&json!({ "bytes": bytes.len(), "vectors": v }))
            } else {
                let mut out = std::io::stdout().lock();
                writeln!(out, "system ROM: {} bytes", bytes.len())?;
                for (n, a) in VECTORS.iter().zip(rom.vectors) {
                    writeln!(out, "{n}: ${a:04X}")?;
                }
                Ok(())
            }
        }
    })
}

fn lossy(b: &[u8]) -> String {
    b.iter()
        .map(|&c| {
            if (0x20..0x7f).contains(&c) {
                char::from(c)
            } else {
                '?'
            }
        })
        .collect()
}

fn header_json(h: &Header) -> Value {
    let lines: Vec<Value> = h
        .lines
        .iter()
        .map(|l| {
            json!({
                "height": l.height,
                "width": l.width,
                "y": l.y,
                "x": l.x,
                "text": l.text_lossy(),
            })
        })
        .collect();
    json!({
        "copyright": lossy(&h.copyright),
        "year": h.year,
        "music": h.music,
        "lines": lines,
        "code_start": h.code_start,
    })
}

fn to_json(c: &Cartridge) -> Value {
    json!({
        "image_bytes": c.len,
        "banking": c.banking.name(),
        "banks": c.headers.iter().map(header_json).collect::<Vec<_>>(),
    })
}

fn print_text(c: &Cartridge) -> Result<(), BoxError> {
    let mut out = std::io::stdout().lock();
    writeln!(out, "size: {} bytes, banking {}", c.len, c.banking.name())?;
    for (i, h) in c.headers.iter().enumerate() {
        writeln!(out, "bank {i}: copyright \"{}\"", lossy(&h.copyright))?;
        writeln!(out, "  music: ${:04X}", h.music)?;
        for l in &h.lines {
            writeln!(
                out,
                "  title: \"{}\" (size {}x{} at {},{})",
                l.text_lossy(),
                l.height,
                l.width,
                l.y,
                l.x
            )?;
        }
        writeln!(out, "  code start: ${:04X}", h.code_start)?;
    }
    Ok(())
}
