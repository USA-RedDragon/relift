//! `relift-lynxrom`: print the layout, header and regions of an Atari Lynx
//! image.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_lynx_formats::{Cartridge, Region};
use relift_lynx_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect Atari Lynx images.
#[derive(Parser, Debug)]
#[command(name = "relift-lynxrom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the kind, header, banks, loader block and BLL program.
    Info {
        /// The image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-lynxrom", |cli| match cli.command {
        Command::Info { file, json } => {
            let bytes = input(&file)?;
            let ext = file
                .extension()
                .and_then(|e| e.to_str())
                .map(str::to_ascii_lowercase);
            let cart = Cartridge::parse(&bytes, ext.as_deref())
                .map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&to_json(&bytes, &cart))
            } else {
                print_text(&bytes, &cart)
            }
        }
    })
}

fn region(r: &Region) -> Value {
    json!({ "offset": r.offset, "len": r.len })
}

fn to_json(bytes: &[u8], c: &Cartridge) -> Value {
    let header = c.header.as_ref().map(|h| {
        json!({
            "bank0": h.bank0,
            "bank1": h.bank1,
            "version": h.version,
            "name": h.name,
            "manufacturer": h.manufacturer,
            "rotation": h.rotation.name(),
            "audin": h.audin,
            "eeprom_raw": h.eeprom.raw,
            "eeprom": h.eeprom.kind(),
        })
    });
    let bll = c.bll.as_ref().map(|b| {
        json!({
            "load_address": b.load_address,
            "length": b.length,
            "payload": b.payload,
            "length_ok": b.length_ok,
        })
    });
    json!({
        "image_bytes": bytes.len(),
        "kind": c.kind.name(),
        "header": header,
        "bll": bll,
        "banks": [region(&c.banks[0]), region(&c.banks[1])],
        "encrypted_loader": c.encrypted_loader.as_ref().map(region),
        "program": c.program.as_ref().map(region),
    })
}

fn print_text(bytes: &[u8], c: &Cartridge) -> Result<(), BoxError> {
    let mut out = std::io::stdout().lock();
    writeln!(out, "kind: {} ({} bytes)", c.kind.name(), bytes.len())?;
    if let Some(h) = &c.header {
        writeln!(out, "name: {}", h.name)?;
        writeln!(out, "manufacturer: {}", h.manufacturer)?;
        writeln!(out, "version: {}", h.version)?;
        writeln!(out, "rotation: {}", h.rotation.name())?;
        writeln!(
            out,
            "eeprom: {} (byte ${:02X})",
            h.eeprom.kind().unwrap_or("none"),
            h.eeprom.raw
        )?;
    }
    if let Some(b) = &c.bll {
        writeln!(
            out,
            "bll: load ${:04X}, length {} ({}), {} bytes of program",
            b.load_address,
            b.length,
            if b.length_ok { "ok" } else { "MISMATCH" },
            b.payload
        )?;
    } else {
        for (i, r) in c.banks.iter().enumerate() {
            writeln!(out, "bank {i}: {} bytes at ${:X}", r.len, r.offset)?;
        }
        if let Some(l) = &c.encrypted_loader {
            writeln!(
                out,
                "encrypted loader block: {} bytes at ${:X} (located only, never decrypted)",
                l.len, l.offset
            )?;
        }
    }
    Ok(())
}
