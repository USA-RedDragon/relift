//! `relift-minrom`: print the header, vector slots and size of a Pokémon
//! Mini cartridge image.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_pokemini_formats::{Header, Marker};
use relift_pokemini_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect Pokémon Mini cartridge images.
#[derive(Parser, Debug)]
#[command(name = "relift-minrom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the header, vector slots and size.
    Info {
        /// The ROM image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-minrom", |cli| match cli.command {
        Command::Info { file, json } => {
            let rom = input(&file)?;
            let h = Header::parse(&rom).map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&to_json(&h))
            } else {
                print_text(&h)
            }
        }
    })
}

fn marker(m: Marker) -> String {
    match m {
        Marker::Mn => "MN".to_string(),
        Marker::Pm => "PM".to_string(),
        Marker::Other(b) => format!("{:02X}{:02X}", b[0], b[1]),
    }
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02X}")).collect()
}

fn to_json(h: &Header) -> Value {
    json!({
        "marker": marker(h.marker),
        "code": h.code,
        "title": h.title,
        "tag": hex(&h.tag),
        "reserved_zero": h.reserved_zero,
        "bytes": h.layout.bytes,
        "span": h.layout.span,
        "vectors": h.vectors.iter().map(|v| json!({
            "key": v.key(),
            "addr": v.addr,
            "code": hex(&v.code),
            "blank": v.is_blank(),
        })).collect::<Vec<_>>(),
    })
}

fn print_text(h: &Header) -> Result<(), BoxError> {
    let mut o = std::io::stdout().lock();
    writeln!(o, "marker: {}", marker(h.marker))?;
    writeln!(o, "code: {}", h.code)?;
    writeln!(o, "title: {}", h.title)?;
    writeln!(
        o,
        "size: {} bytes (mirrors every {} bytes)",
        h.layout.bytes, h.layout.span
    )?;
    let used = h.vectors.iter().filter(|v| !v.is_blank()).count();
    writeln!(o, "vectors: {used} of {} set", h.vectors.len())?;
    for v in &h.vectors {
        writeln!(o, "  ${:04X} {:<11} {}", v.addr, v.key(), hex(&v.code))?;
    }
    Ok(())
}
