//! `relift-snesrom`: print the header, chip, layout and address map of a
//! SNES / Super Famicom cartridge image.

use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand, ValueEnum};
use relift_snes_formats::{Cart, Layout, Options};
use relift_snes_tools::{input, print_json, run};
use serde_json::{Value, json};

/// Inspect SNES cartridges.
#[derive(Parser, Debug)]
#[command(name = "relift-snesrom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Clone, Copy, Debug, ValueEnum)]
enum LayoutArg {
    Lorom,
    Hirom,
    Exhirom,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the header, chip, layout and map of an image.
    Info {
        /// The image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
        /// Force where the header is read.
        #[arg(long, value_enum)]
        layout: Option<LayoutArg>,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-snesrom", |cli| match cli.command {
        Command::Info { file, json, layout } => {
            let bytes = input(&file)?;
            let layout = layout.map(|l| match l {
                LayoutArg::Lorom => Layout::LoRom,
                LayoutArg::Hirom => Layout::HiRom,
                LayoutArg::Exhirom => Layout::ExHiRom,
            });
            let cart = Cart::parse(&bytes, Options { layout })
                .map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&to_json(&cart))
            } else {
                print_text(&cart);
                Ok(())
            }
        }
    })
}

fn to_json(c: &Cart) -> Value {
    let h = &c.header;
    json!({
        "file_len": c.file_len,
        "copier_header": c.copier_header,
        "rom_len": c.rom_len,
        "layout": c.layout.name(),
        "map": c.map().kind.name(),
        "title": h.title,
        "map_mode": h.map_mode,
        "fast": h.fast,
        "chipset": h.chipset,
        "chip": c.chip.name(),
        "battery": c.battery,
        "sram_len": c.sram_len,
        "region": h.region.name(),
        "pal": h.region.pal(),
        "version": h.version,
        "checksum": h.checksum,
        "complement": h.complement,
        "computed_checksum": c.computed_checksum,
        "reset": h.vectors.reset,
        "nmi": h.vectors.nmi,
        "irq": h.vectors.irq,
        "game_code": h.extended.as_ref().map(|e| e.game_code.clone()),
        "scores": c.scores.iter().map(|(l, s)| json!({"layout": l.name(), "score": s})).collect::<Vec<_>>(),
        "ambiguous": c.ambiguous,
        "reasons": c.reasons,
    })
}

fn print_text(c: &Cart) {
    let h = &c.header;
    println!("size: {} bytes, ROM {} bytes", c.file_len, c.rom_len);
    println!("title: {}", h.title);
    println!("layout: {}, map: {}", c.layout.name(), c.map().kind.name());
    println!("speed: {}", if h.fast { "fastrom" } else { "slowrom" });
    println!("chip: {} (chipset ${:02X})", c.chip.name(), h.chipset);
    println!(
        "save ram: {} bytes{}",
        c.sram_len,
        if c.battery { ", battery" } else { "" }
    );
    println!(
        "region: {} ({})",
        h.region.name(),
        if h.region.pal() { "50 Hz" } else { "60 Hz" }
    );
    println!(
        "checksum: ${:04X}, computed ${:04X}",
        h.checksum, c.computed_checksum
    );
    println!(
        "vectors: reset ${:04X} nmi ${:04X} irq ${:04X}",
        h.vectors.reset, h.vectors.nmi, h.vectors.irq
    );
    println!(
        "copier header: {}",
        if c.copier_header { "yes" } else { "no" }
    );
    println!("ambiguous: {}", if c.ambiguous { "yes" } else { "no" });
    for r in &c.reasons {
        println!("reason: {r}");
    }
}
