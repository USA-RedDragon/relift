//! `relift-mdrom`: print the container, header, checksum, system, region
//! and mapper guess of a Genesis or Mega Drive ROM.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_genesis_analyze::{Code, Config, Report, analyze};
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
    /// Discover the 68000 code from the vectors and the Z80 driver images
    /// the 68000 uploads, with no trace; print the functions, blocks,
    /// images, unresolved transfers and stops.
    Functions {
        /// The ROM image (.bin, .md, .gen or .smd), or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
        /// Skip the Z80 upload recovery.
        #[arg(long)]
        no_z80: bool,
        /// Write each Z80 image as `<sha256>.bin` into this directory.
        #[arg(long)]
        images: Option<PathBuf>,
        /// The most abstract block runs per walk.
        #[arg(long, default_value_t = 20_000_000)]
        steps: u64,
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
        Command::Functions {
            file,
            json,
            no_z80,
            images,
            steps,
        } => {
            let image = input(&file)?;
            let ext = file.extension().and_then(|e| e.to_str());
            let cart =
                Cartridge::parse(&image, ext).map_err(|e| format!("{}: {e}", file.display()))?;
            let config = Config {
                z80: !no_z80,
                steps,
                ..Config::default()
            };
            let rep = analyze(&cart.rom, config);
            if let Some(dir) = images {
                std::fs::create_dir_all(&dir)?;
                for i in &rep.images {
                    relift_cache::write_if_changed(
                        &dir.join(format!("{}.bin", i.sha256)),
                        &i.bytes,
                    )?;
                }
            }
            if json {
                print_json(&report_json(&rep))
            } else {
                print_report(&rep)
            }
        }
    })
}

fn code_json(c: &Code) -> Value {
    let sites: Vec<Value> = c
        .indirect
        .iter()
        .map(|(pc, s)| {
            json!({
                "site": pc,
                "kind": s.kind,
                "how": s.how,
                "targets": s.proven,
                "seeds": s.targets.difference(&s.proven).collect::<Vec<_>>(),
            })
        })
        .collect();
    let unresolved: Vec<Value> = c
        .unresolved
        .iter()
        .map(|(pc, o)| {
            json!({
                "site": pc,
                "why": o.iter().map(relift_genesis_analyze::Open::name).collect::<Vec<_>>(),
            })
        })
        .collect();
    let stops: Vec<Value> = c
        .stops
        .iter()
        .map(|(pc, s)| json!({ "site": pc, "stop": s.name() }))
        .collect();
    json!({
        "instructions": c.instructions.len(),
        "instruction_bytes": c.instruction_bytes(),
        "instruction_starts": c.instructions.keys().collect::<Vec<_>>(),
        "functions": c
            .functions
            .iter()
            .map(|(a, k)| json!({ "entry": a, "kind": k }))
            .collect::<Vec<_>>(),
        "blocks": c.blocks.iter().map(|(s, e)| json!([s, e])).collect::<Vec<_>>(),
        "indirect": sites,
        "unresolved": unresolved,
        "stops": stops,
        "assumed_returns": c.assumed_returns,
        "steps": c.steps,
        "truncated": c.truncated,
    })
}

fn report_json(r: &Report) -> Value {
    json!({
        "m68k": code_json(&r.m68k),
        "rounds": r.rounds,
        "upload_sites": r.upload_sites,
        "runs": r
            .runs
            .iter()
            .map(|x| {
                json!({
                    "entry": x.entry,
                    "args": x.args.iter().map(|(k, v)| json!([k, v])).collect::<Vec<_>>(),
                    "callers": x.callers,
                    "ram_zero": x.ram_zero,
                    "result": x.result,
                    "steps": x.steps,
                    "written": x.written,
                    "reads_back": x.reads_back,
                    "rom_reads": x.rom_reads.iter().map(|(a, b)| json!([a, b])).collect::<Vec<_>>(),
                })
            })
            .collect::<Vec<_>>(),
        "z80_images": r
            .images
            .iter()
            .map(|i| {
                json!({
                    "sha256": i.sha256,
                    "written": i.written,
                    "extent": i.extent.map(|(a, b)| json!([a, b])),
                    "moment": i.moment.name(),
                    "run": i.run,
                    "self_modified": i.self_modified,
                    "code": code_json(&i.code),
                })
            })
            .collect::<Vec<_>>(),
    })
}

fn print_code(out: &mut dyn Write, name: &str, c: &Code) -> Result<(), BoxError> {
    writeln!(
        out,
        "{name}: {} instructions ({} bytes), {} functions, {} blocks, {} indirect sites, {} unresolved, {} stops{}",
        c.instructions.len(),
        c.instruction_bytes(),
        c.functions.len(),
        c.blocks.len(),
        c.indirect.len(),
        c.unresolved.len(),
        c.stops.len(),
        if c.truncated { ", TRUNCATED" } else { "" }
    )?;
    for (pc, s) in &c.indirect {
        if s.targets != s.proven {
            writeln!(
                out,
                "  indirect {}: {} proven, {} heuristic seeds",
                hex(*pc),
                s.proven.len(),
                s.targets.difference(&s.proven).count()
            )?;
        }
    }
    for (pc, o) in &c.unresolved {
        let why: Vec<String> = o.iter().map(relift_genesis_analyze::Open::name).collect();
        writeln!(out, "  unresolved {}: {}", hex(*pc), why.join("; "))?;
    }
    Ok(())
}

fn print_report(r: &Report) -> Result<(), BoxError> {
    let mut out = std::io::stdout().lock();
    print_code(&mut out, "68000", &r.m68k)?;
    let sites: Vec<String> = r.upload_sites.iter().map(|a| hex(*a)).collect();
    writeln!(out, "z80 upload sites: {}", sites.join(" "))?;
    for x in &r.runs {
        writeln!(
            out,
            "  run {}: {} after {} steps, {} bytes written, {} read back",
            hex(x.entry),
            x.result,
            x.steps,
            x.written,
            x.reads_back
        )?;
    }
    for i in &r.images {
        writeln!(
            out,
            "z80 image {} ({}, {} bytes written)",
            i.sha256,
            i.moment.name(),
            i.written
        )?;
        print_code(&mut out, "  z80", &i.code)?;
    }
    Ok(())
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
