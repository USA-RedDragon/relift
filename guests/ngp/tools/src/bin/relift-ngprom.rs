//! `relift-ngprom`: print the header and flash layout of a Neo Geo Pocket
//! or Pocket Color cartridge image.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_ngp_formats::Header;
use relift_ngp_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect Neo Geo Pocket cartridge images.
#[derive(Parser, Debug)]
#[command(name = "relift-ngprom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the header and flash layout.
    Info {
        /// The ROM image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-ngprom", |cli| match cli.command {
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

fn to_json(h: &Header) -> Value {
    json!({
        "license": h.license.text(),
        "startup": h.startup,
        "software_id": h.software_id,
        "version": h.version,
        "system_flag": h.system_flag,
        "system": h.system.name(),
        "title": h.title,
        "layout": {
            "bytes": h.layout.bytes,
            "mbit": h.layout.mbit,
            "chip0": h.layout.chip0,
            "chip1": h.layout.chip1,
        },
    })
}

fn print_text(h: &Header) -> Result<(), BoxError> {
    let mut o = std::io::stdout().lock();
    writeln!(
        o,
        "system: {} (flag ${:02X})",
        h.system.name(),
        h.system_flag
    )?;
    writeln!(o, "license: {}", h.license.text())?;
    writeln!(o, "title: {}", h.title)?;
    writeln!(
        o,
        "software id: ${:04X}, version {}",
        h.software_id, h.version
    )?;
    writeln!(o, "startup: ${:08X}", h.startup)?;
    writeln!(
        o,
        "flash: {} Mbit ({} bytes), chip 0 {} bytes, chip 1 {} bytes",
        h.layout.mbit, h.layout.bytes, h.layout.chip0, h.layout.chip1
    )?;
    Ok(())
}
