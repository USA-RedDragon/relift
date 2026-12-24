//! `relift-a7800rom`: print the header, layout, mapper and peripherals of an
//! Atari 7800 cartridge image.

use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_a7800_formats::{Cartridge, Mapper};
use relift_a7800_tools::{input, print_json, run};
use serde_json::{Value, json};

/// Inspect Atari 7800 cartridge images.
#[derive(Parser, Debug)]
#[command(name = "relift-a7800rom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the header, mapper and layout of an image.
    Info {
        /// The cartridge image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
        /// Use this mapper instead of the header's or the size's.
        #[arg(long)]
        mapper: Option<String>,
    },
    /// List the mapper names.
    Mappers,
}

fn main() -> ExitCode {
    run::<Cli>("relift-a7800rom", |cli| match cli.command {
        Command::Info { file, json, mapper } => {
            let rom = input(&file)?;
            let cart = Cartridge::parse(&rom, mapper.as_deref())
                .map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&to_json(&cart))
            } else {
                print_text(&cart);
                Ok(())
            }
        }
        Command::Mappers => {
            for m in Mapper::ALL {
                println!("{}", m.name());
            }
            Ok(())
        }
    })
}

fn to_json(c: &Cartridge) -> Value {
    let l = &c.layout;
    let header = c.header.as_ref().map(|h| {
        json!({
            "version": h.version,
            "title": h.title,
            "rom_size": h.rom_size,
            "controllers": h.controllers,
            "pal": h.pal,
            "save_device": h.save_device,
            "expansion": h.expansion,
            "pokey": h.flags.pokey_4000 || h.flags.pokey_450 || h.flags.pokey_800,
            "ym2151": h.flags.ym2151,
            "ram_6000": h.flags.ram_6000,
        })
    });
    json!({
        "len": c.len,
        "rom_offset": c.rom_offset,
        "rom_len": c.rom_len,
        "header": header,
        "mapper": l.mapper.name(),
        "source": l.source.name(),
        "banks": l.banks,
        "bank_size": l.bank_size,
        "load_addr": l.load_addr,
        "ambiguous": l.ambiguous,
        "alternatives": l.alternatives.iter().map(|m| m.name()).collect::<Vec<_>>(),
        "reasons": l.reasons,
    })
}

fn print_text(c: &Cartridge) {
    let l = &c.layout;
    println!(
        "size: {} bytes (rom {} at {})",
        c.len, c.rom_len, c.rom_offset
    );
    match &c.header {
        Some(h) => {
            println!("header: version {}, title {:?}", h.version, h.title);
            println!("tv: {}", if h.pal { "pal" } else { "ntsc" });
        }
        None => println!("header: none"),
    }
    println!("mapper: {} ({})", l.mapper.name(), l.source.name());
    println!("banks: {} x {} bytes", l.banks, l.bank_size);
    if let Some(a) = l.load_addr {
        println!("load: ${a:04X}");
    }
    if l.ambiguous {
        let alt: Vec<_> = l.alternatives.iter().map(|m| m.name()).collect();
        println!("ambiguous: yes, also fits {}", alt.join(", "));
    } else {
        println!("ambiguous: no");
    }
    for r in &l.reasons {
        println!("reason: {r}");
    }
}
