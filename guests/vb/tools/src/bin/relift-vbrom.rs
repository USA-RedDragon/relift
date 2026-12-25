//! `relift-vbrom`: print the header, ROM layout and vector table of a
//! Virtual Boy cartridge image.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_vb_formats::Header;
use relift_vb_formats::header::VECTORS;
use relift_vb_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect Virtual Boy cartridge images.
#[derive(Parser, Debug)]
#[command(name = "relift-vbrom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the header, ROM layout and vectors.
    Info {
        /// The ROM image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-vbrom", |cli| match cli.command {
        Command::Info { file, json } => {
            let rom = input(&file)?;
            let h = Header::parse(&rom).map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&to_json(&h, &rom))
            } else {
                print_text(&h, &rom)
            }
        }
    })
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn to_json(h: &Header, rom: &[u8]) -> Value {
    let vectors: Vec<Value> = VECTORS
        .iter()
        .map(|v| {
            json!({
                "name": v.name,
                "address": v.address,
                "first_word": hex(&Header::slot(rom, v)[..4]),
            })
        })
        .collect();
    json!({
        "title": h.title,
        "title_raw": hex(&h.title_raw),
        "maker": h.maker,
        "game_code": h.game_code,
        "version": h.version,
        "reserved_zero": h.reserved_zero,
        "layout": {
            "bytes": h.layout.bytes,
            "mbit": h.layout.mbit,
            "mirrors": h.layout.mirrors,
        },
        "vectors": vectors,
    })
}

fn print_text(h: &Header, rom: &[u8]) -> Result<(), BoxError> {
    let mut o = std::io::stdout().lock();
    writeln!(o, "title: {}", h.title)?;
    writeln!(
        o,
        "maker: {}, game code: {}, version 1.{}",
        h.maker, h.game_code, h.version
    )?;
    writeln!(
        o,
        "rom: {} Mbit ({} bytes), {} mirrors in the 16 MiB window",
        h.layout.mbit, h.layout.bytes, h.layout.mirrors
    )?;
    if !h.reserved_zero {
        writeln!(o, "note: the reserved header bytes are not zero")?;
    }
    for v in &VECTORS {
        writeln!(
            o,
            "vector ${:08X} {}: {}",
            v.address,
            v.name,
            hex(&Header::slot(rom, v)[..4])
        )?;
    }
    Ok(())
}
