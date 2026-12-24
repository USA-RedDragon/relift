//! `relift-mdrom`: print the container, header, checksum, system, region
//! and mapper guess of a Genesis or Mega Drive ROM.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_genesis_formats::header::device_name;
use relift_genesis_formats::{Cartridge, ExtraMemory, Header};
use relift_genesis_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect Genesis and Mega Drive ROM images.
#[derive(Parser, Debug)]
#[command(name = "relift-mdrom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the container, header, checksum, system, region and mapper guess.
    Info {
        /// The ROM image (.bin, .md, .gen or .smd), or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-mdrom", |cli| match cli.command {
        Command::Info { file, json } => {
            let image = input(&file)?;
            let ext = file.extension().and_then(|e| e.to_str());
            let cart =
                Cartridge::parse(&image, ext).map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&to_json(&cart))
            } else {
                print_text(&cart)
            }
        }
    })
}

fn hex(v: u32) -> String {
    format!("${v:06X}")
}

fn extra_json(h: &Header) -> Value {
    match &h.extra_memory {
        ExtraMemory::None => json!({ "kind": "none" }),
        ExtraMemory::Unknown(t) => json!({ "kind": "unknown", "text": t }),
        ExtraMemory::Ram(d) => json!({
            "kind": if d.eeprom { "eeprom" } else { "sram" },
            "type": d.type_byte,
            "saves": d.saves,
            "width": d.width.name(),
            "start": d.start,
            "end": d.end,
            "size_bytes": d.size_bytes,
            "in_sram_window": d.in_sram_window(),
        }),
    }
}

fn to_json(c: &Cartridge) -> Value {
    let h = &c.header;
    let r = &h.region;
    json!({
        "container": c.container.name(),
        "image_bytes": c.image_bytes,
        "rom_bytes": c.rom.len(),
        "system": c.system.name(),
        "system_reason": c.system_reason,
        "header": {
            "system_type": h.system_type,
            "system_string": h.system_string.name(),
            "copyright": h.copyright,
            "publisher": h.publisher,
            "year": h.year,
            "month": h.month,
            "domestic_title": h.domestic_title,
            "overseas_title": h.overseas_title,
            "serial": h.serial,
            "software_type": h.software_type,
            "serial_number": h.serial_number,
            "revision": h.revision,
            "checksum": {
                "stored": h.checksum,
                "computed": h.computed_checksum,
                "ok": h.checksum_ok,
            },
            "devices": h.devices,
            "rom_range": [h.rom_start, h.rom_end],
            "ram_range": [h.ram_start, h.ram_end],
            "extra_memory": extra_json(h),
            "modem": h.modem,
            "region": {
                "text": r.text(),
                "style": format!("{:?}", r.style).to_lowercase(),
                "supported": r.supported().iter().map(|v| v.name()).collect::<Vec<_>>(),
                "preferred": r.preferred().name(),
                "pal": r.preferred().pal(),
            },
        },
        "mapper": {
            "kind": c.mapper.kind.name(),
            "reason": c.mapper.reason,
            "sram_window": c.mapper.sram_window,
            "toggle_needed": c.mapper.toggle_needed,
            "eeprom": c.mapper.eeprom,
        },
    })
}

fn print_text(c: &Cartridge) -> Result<(), BoxError> {
    let h = &c.header;
    let mut out = std::io::stdout().lock();
    writeln!(
        out,
        "container: {} ({} bytes in the file, {} bytes of ROM)",
        c.container.name(),
        c.image_bytes,
        c.rom.len()
    )?;
    writeln!(out, "system: {} ({})", c.system.name(), c.system_reason)?;
    writeln!(
        out,
        "system type: {:?} ({})",
        h.system_type,
        h.system_string.name()
    )?;
    writeln!(out, "copyright: {:?}", h.copyright)?;
    writeln!(out, "domestic title: {:?}", h.domestic_title)?;
    writeln!(out, "overseas title: {:?}", h.overseas_title)?;
    writeln!(out, "serial: {:?}", h.serial)?;
    writeln!(
        out,
        "checksum: ${:04X} computed ${:04X} {}",
        h.checksum,
        h.computed_checksum,
        if h.checksum_ok { "ok" } else { "MISMATCH" }
    )?;
    let devices: Vec<String> = h
        .devices
        .chars()
        .map(|d| format!("{d} ({})", device_name(d)))
        .collect();
    writeln!(out, "devices: {}", devices.join(", "))?;
    writeln!(out, "rom range: {} - {}", hex(h.rom_start), hex(h.rom_end))?;
    writeln!(out, "ram range: {} - {}", hex(h.ram_start), hex(h.ram_end))?;
    match &h.extra_memory {
        ExtraMemory::None => writeln!(out, "extra memory: none")?,
        ExtraMemory::Unknown(t) => writeln!(out, "extra memory: unrecognized {t:?}")?,
        ExtraMemory::Ram(d) => {
            let kind = if d.eeprom { "EEPROM" } else { "SRAM or FRAM" };
            writeln!(
                out,
                "extra memory: {kind}, {}, {}, {} - {}",
                d.width.name(),
                if d.saves { "saved" } else { "not saved" },
                hex(d.start),
                hex(d.end)
            )?;
        }
    }
    match &h.modem {
        Some(m) => writeln!(out, "modem: {m:?}")?,
        None => writeln!(out, "modem: none")?,
    }
    let r = &h.region;
    let names: Vec<&str> = r.supported().iter().map(|v| v.name()).collect();
    writeln!(
        out,
        "region: {:?} ({} style), supports {}, preferred {}",
        r.text(),
        format!("{:?}", r.style).to_lowercase(),
        if names.is_empty() {
            "none".to_string()
        } else {
            names.join(", ")
        },
        r.preferred().name()
    )?;
    writeln!(
        out,
        "mapper: {} ({})",
        c.mapper.kind.name(),
        c.mapper.reason
    )?;
    if c.mapper.toggle_needed {
        writeln!(out, "  SRAM is visible only while $A130F1 is set")?;
    }
    if c.mapper.eeprom {
        writeln!(out, "  EEPROM: the header does not say how it is wired")?;
    }
    Ok(())
}
