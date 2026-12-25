//! `relift-pcfxdisc`: print the tracks and boot record of a PC-FX disc
//! image, or write the boot program it names.

use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_pcfx_formats::{Boot, Disc, SectorReader};
use relift_pcfx_tools::{BoxError, print_json, run};
use serde_json::{Value, json};

/// Inspect PC-FX disc images.
#[derive(Parser, Debug)]
#[command(name = "relift-pcfxdisc", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the track table and the boot record.
    Info {
        /// The image: a `.cue` sheet, an ISO or a raw single-track BIN.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// Write the boot program the record names.
    Program {
        /// The image.
        file: PathBuf,
        /// Where to write it.
        out: PathBuf,
    },
}

fn open(file: &Path) -> Result<(Disc, Boot), BoxError> {
    let at = |e: relift_pcfx_formats::Error| format!("{}: {e}", file.display());
    let d = Disc::open(file).map_err(at)?;
    let b = Boot::find(&d).map_err(at)?;
    Ok((d, b))
}

fn main() -> ExitCode {
    run::<Cli>("relift-pcfxdisc", |cli| match cli.command {
        Command::Info { file, json } => {
            let (d, b) = open(&file)?;
            if json {
                print_json(&to_json(&d, &b))
            } else {
                print_text(&d, &b)
            }
        }
        Command::Program { file, out } => {
            let (d, b) = open(&file)?;
            let p = b
                .program(&d)
                .map_err(|e| format!("{}: {e}", file.display()))?;
            relift_cache::write_if_changed(&out, &p)
                .map_err(|e| format!("{}: {e}", out.display()))?;
            Ok(())
        }
    })
}

fn to_json(d: &Disc, b: &Boot) -> Value {
    let tracks: Vec<Value> = d
        .tracks()
        .iter()
        .map(|t| {
            json!({
                "number": t.number,
                "kind": t.kind.name(),
                "start_lba": t.start_lba,
                "sectors": t.sectors(),
            })
        })
        .collect();
    json!({
        "tracks": tracks,
        "sectors": d.sector_count(),
        "boot": {
            "track": b.track,
            "title": b.title,
            "sector": b.sector,
            "sectors": b.sectors,
            "load": b.load,
            "entry": b.entry,
            "maker_id": b.maker_id,
            "maker": b.maker,
            "volume": b.volume,
            "version": b.version,
            "country": b.country,
            "date": b.date,
        },
    })
}

fn print_text(d: &Disc, b: &Boot) -> Result<(), BoxError> {
    let mut o = std::io::stdout().lock();
    for t in d.tracks() {
        writeln!(
            o,
            "track {:02}: {} at LBA {}, {} sectors",
            t.number,
            t.kind.name(),
            t.start_lba,
            t.sectors()
        )?;
    }
    writeln!(o, "boot track: {}", b.track)?;
    writeln!(o, "title: {}", b.title)?;
    writeln!(o, "maker: {} ({})", b.maker, b.maker_id)?;
    writeln!(
        o,
        "version: {}.{:02}, country {}, date {}",
        b.version >> 8,
        b.version & 0xFF,
        b.country,
        b.date
    )?;
    writeln!(
        o,
        "program: sectors {}..{}, load ${:08X}, entry ${:08X}",
        b.sector,
        b.sector + b.sectors,
        b.load,
        b.entry
    )?;
    Ok(())
}
