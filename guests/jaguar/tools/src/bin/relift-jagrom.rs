//! `relift-jagrom`: print the kind, layout and headers of an Atari Jaguar
//! image.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_jaguar_formats::Image;
use relift_jaguar_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect Atari Jaguar images.
#[derive(Parser, Debug)]
#[command(name = "relift-jagrom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the kind, entry, ROM facts, ABS or COFF headers.
    Info {
        /// The image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
        /// The load address of a raw binary (decimal or 0x hex).
        #[arg(long, value_parser = parse_addr)]
        load: Option<u32>,
    },
}

fn parse_addr(s: &str) -> Result<u32, String> {
    let r = match s.strip_prefix("0x").or_else(|| s.strip_prefix('$')) {
        Some(h) => u32::from_str_radix(h, 16),
        None => s.parse(),
    };
    r.map_err(|e| e.to_string())
}

fn main() -> ExitCode {
    run::<Cli>("relift-jagrom", |cli| match cli.command {
        Command::Info { file, json, load } => {
            let bytes = input(&file)?;
            let ext = file
                .extension()
                .and_then(|e| e.to_str())
                .map(str::to_ascii_lowercase);
            let img = Image::parse(&bytes, ext.as_deref(), load)
                .map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&to_json(bytes.len(), &img))
            } else {
                print_text(bytes.len(), &img)
            }
        }
    })
}

fn to_json(len: usize, i: &Image) -> Value {
    json!({
        "image_bytes": len,
        "kind": i.kind.name(),
        "entry": i.entry,
        "rom": i.rom.map(|r| json!({
            "base": r.base,
            "entry": r.entry,
            "len": r.len,
            "header_marker": r.header_marker,
        })),
        "abs": i.abs.map(|a| json!({
            "long_header": a.long_header,
            "text": a.text,
            "data": a.data,
            "bss": a.bss,
            "symbols": a.symbols,
            "text_start": a.text_start,
            "fits": a.fits,
        })),
        "coff": i.coff.as_ref().map(|c| json!({
            "entry": c.entry,
            "symbols": c.symbols,
            "sections": c.sections.iter().map(|s| json!({
                "name": s.name,
                "address": s.address,
                "size": s.size,
                "offset": s.offset,
                "fits": s.fits,
            })).collect::<Vec<_>>(),
        })),
        "raw_load": i.raw_load,
    })
}

fn print_text(len: usize, i: &Image) -> Result<(), BoxError> {
    let mut out = std::io::stdout().lock();
    writeln!(out, "kind: {} ({len} bytes)", i.kind.name())?;
    if let Some(e) = i.entry {
        writeln!(out, "entry: ${e:06X}")?;
    }
    if let Some(r) = i.rom {
        writeln!(
            out,
            "rom: {} bytes at ${:06X}, header marker {}",
            r.len,
            r.base,
            if r.header_marker { "yes" } else { "no" }
        )?;
    }
    if let Some(a) = i.abs {
        writeln!(
            out,
            "abs: text {} data {} bss {} at ${:06X}",
            a.text, a.data, a.bss, a.text_start
        )?;
    }
    if let Some(c) = &i.coff {
        for s in &c.sections {
            writeln!(
                out,
                "section {}: {} bytes at ${:06X}",
                s.name, s.size, s.address
            )?;
        }
    }
    if let Some(l) = i.raw_load {
        writeln!(out, "raw: load ${l:06X}")?;
    }
    Ok(())
}
