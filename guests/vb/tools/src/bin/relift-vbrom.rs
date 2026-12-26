//! `relift-vbrom`: print the header, ROM layout and vector table of a
//! Virtual Boy cartridge image; write the console timing cart
//! (`check/oracle/vb-timing`) and read its results from a save file.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_vb_formats::Header;
use relift_vb_formats::header::VECTORS;
use relift_vb_formats::synth;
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
    /// Write the console timing cart (a synthetic 64 KiB image).
    TimingCart {
        /// The image to write.
        out: PathBuf,
    },
    /// Print each timing cart probe's timer counts and clocks per pass
    /// from the cartridge RAM it ran with.
    TimingRead {
        /// The save file (a copy of the cartridge RAM).
        save: PathBuf,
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
        Command::TimingCart { out } => {
            let rom = synth::timing_hw(0x1_0000);
            relift_cache::write_if_changed(&out, &rom)
                .map_err(|e| format!("{}: {e}", out.display()))?;
            Ok(())
        }
        Command::TimingRead { save } => {
            let sram = input(&save)?;
            let counts = synth::timing_hw_counts(&sram)
                .ok_or_else(|| format!("{}: no finished timing cart run in it", save.display()))?;
            let mut o = std::io::stdout().lock();
            writeln!(o, "probe\tcounts\tclocks_per_pass")?;
            for (p, c) in synth::TIMING_PROBES.iter().zip(counts) {
                let per_pass = f64::from(c) * 400.0 / f64::from(synth::TIMING_HW_PASSES);
                writeln!(o, "{}\t{c}\t{per_pass:.2}", p.name)?;
            }
            Ok(())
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
