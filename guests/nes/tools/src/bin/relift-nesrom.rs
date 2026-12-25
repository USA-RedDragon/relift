//! `relift-nesrom`: print the header or disk layout of a NES, Famicom or
//! Famicom Disk System image, and list the mapper table.

use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_nes_formats::fds::{Container, Fds};
use relift_nes_formats::mapper::{MAPPERS, resolve};
use relift_nes_formats::unif::Unif;
use relift_nes_formats::{Image, Ines};
use relift_nes_tools::{input, print_json, run};
use serde_json::{Value, json};

/// Inspect NES, Famicom and Famicom Disk System images.
#[derive(Parser, Debug)]
#[command(name = "relift-nesrom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the header, mapper and sizes of an image, or the sides and
    /// files of a disk.
    Info {
        /// The image (iNES, NES 2.0, UNIF, FDS or QD), or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// List the mapper table.
    Mappers {
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-nesrom", |cli| match cli.command {
        Command::Info { file, json } => {
            let bytes = input(&file)?;
            let image = Image::parse(&bytes).map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&to_json(&image, bytes.len()))
            } else {
                print_text(&image, bytes.len());
                Ok(())
            }
        }
        Command::Mappers { json } => {
            if json {
                let rows: Vec<Value> = MAPPERS
                    .iter()
                    .map(|m| {
                        json!({
                            "number": m.number,
                            "name": m.name,
                            "boards": m.boards,
                            "description": m.description,
                            "support": m.support.name(),
                        })
                    })
                    .collect();
                print_json(&Value::Array(rows))
            } else {
                for m in MAPPERS {
                    println!(
                        "{:>3}  {}  [{}]  {} ({})",
                        m.number,
                        m.name,
                        m.support.name(),
                        m.description,
                        m.boards
                    );
                }
                Ok(())
            }
        }
    })
}

fn slice_json(s: relift_nes_formats::Slice) -> Value {
    json!({ "offset": s.offset, "len": s.len })
}

fn ines_json(c: &Ines) -> Value {
    let mapper = resolve(c.mapper, c.submapper).map(|r| r.name);
    json!({
        "variant": c.variant.name(),
        "mapper": c.mapper,
        "submapper": c.submapper,
        "mapper_name": mapper,
        "prg_rom": c.prg_rom,
        "chr_rom": c.chr_rom,
        "prg_ram": c.prg_ram,
        "prg_nvram": c.prg_nvram,
        "chr_ram": c.chr_ram,
        "chr_nvram": c.chr_nvram,
        "prg_ram_inferred": c.prg_ram_inferred,
        "battery": c.battery,
        "mirroring": c.mirroring.name(),
        "console": c.console.name(),
        "vs_ppu": c.vs_ppu,
        "vs_hardware": c.vs_hardware,
        "extended_console": c.extended_console,
        "timing": c.timing.name(),
        "misc_roms": c.misc_roms,
        "expansion_device": c.expansion_device,
        "trainer": c.trainer.map(slice_json),
        "prg": slice_json(c.prg),
        "chr": slice_json(c.chr),
        "trailing": slice_json(c.trailing),
    })
}

fn unif_json(u: &Unif) -> Value {
    let list = |a: &[Option<relift_nes_formats::Slice>; 16]| -> Vec<Value> {
        a.iter()
            .enumerate()
            .filter_map(|(i, s)| s.map(|s| json!({ "index": i, "offset": s.offset, "len": s.len })))
            .collect()
    };
    json!({
        "revision": u.revision,
        "board": u.board,
        "name": u.name,
        "mirroring": u.mirroring.map(|m| m.name()),
        "battery": u.battery,
        "timing": u.timing.map(|t| t.name()),
        "prg": list(&u.prg),
        "chr": list(&u.chr),
        "chunks": u.chunks.iter().map(|c| json!({
            "id": c.id, "offset": c.data.offset, "len": c.data.len
        })).collect::<Vec<_>>(),
    })
}

fn disk_json(d: &Fds) -> Value {
    let sides: Vec<Value> = d
        .sides
        .iter()
        .map(|s| {
            let info = s.info.as_ref().map(|i| {
                json!({
                    "verified": i.verified,
                    "manufacturer": i.manufacturer,
                    "game_name": i.game_name,
                    "game_type": i.game_type,
                    "revision": i.revision,
                    "side_number": i.side_number,
                    "disk_number": i.disk_number,
                    "boot_file": i.boot_file,
                    "manufacturing_date": i.manufacturing_date,
                    "country": i.country,
                    "rewrite_date": i.rewrite_date,
                    "rewrite_count": i.rewrite_count,
                })
            });
            json!({
                "offset": s.offset,
                "info": info,
                "file_count": s.file_count,
                "files": s.files.iter().map(|f| json!({
                    "number": f.number,
                    "id": f.id,
                    "name": f.name,
                    "load_addr": f.load_addr,
                    "size": f.size,
                    "kind": f.kind.name(),
                    "hidden": f.hidden,
                    "offset": f.offset,
                    "data": slice_json(f.data),
                })).collect::<Vec<_>>(),
                "problems": s.problems.iter().map(|p| json!({
                    "offset": p.offset, "reason": p.reason
                })).collect::<Vec<_>>(),
            })
        })
        .collect();
    json!({ "container": d.container.name(), "sides": sides })
}

fn to_json(image: &Image, len: usize) -> Value {
    let (format, body) = match image {
        Image::Ines(c) => (c.variant.name(), ines_json(c)),
        Image::Unif(u) => ("unif", unif_json(u)),
        Image::Disk(d) => (
            if d.container == Container::Qd {
                "qd"
            } else {
                "fds"
            },
            disk_json(d),
        ),
    };
    json!({ "len": len, "format": format, "image": body })
}

fn print_text(image: &Image, len: usize) {
    println!("size: {len} bytes");
    match image {
        Image::Ines(c) => print_ines(c),
        Image::Unif(u) => print_unif(u),
        Image::Disk(d) => print_disk(d),
    }
}

fn print_ines(c: &Ines) {
    println!("format: {}", c.variant.name());
    match resolve(c.mapper, c.submapper) {
        Some(r) => println!(
            "mapper: {} submapper {} ({})",
            c.mapper, c.submapper, r.name
        ),
        None => println!("mapper: {} submapper {} (unknown)", c.mapper, c.submapper),
    }
    println!("prg rom: {} bytes at {}", c.prg_rom, c.prg.offset);
    println!("chr rom: {} bytes at {}", c.chr_rom, c.chr.offset);
    let inferred = if c.prg_ram_inferred {
        " (inferred)"
    } else {
        ""
    };
    println!(
        "ram: prg {}{inferred}, prg nvram {}, chr {}, chr nvram {}",
        c.prg_ram, c.prg_nvram, c.chr_ram, c.chr_nvram
    );
    println!("battery: {}", if c.battery { "yes" } else { "no" });
    println!("mirroring: {}", c.mirroring.name());
    println!("console: {}", c.console.name());
    if let (Some(p), Some(h)) = (c.vs_ppu, c.vs_hardware) {
        println!("vs: ppu {p}, hardware {h}");
    }
    if let Some(e) = c.extended_console {
        println!("extended console: {e}");
    }
    println!("timing: {}", c.timing.name());
    if let Some(t) = c.trainer {
        println!("trainer: {} bytes at {}", t.len, t.offset);
    }
    if c.is_nes2() {
        println!("misc roms: {}", c.misc_roms);
        if let Some(d) = c.expansion_device {
            println!("expansion device: {d}");
        }
    }
    println!(
        "trailing: {} bytes at {}",
        c.trailing.len, c.trailing.offset
    );
}

fn print_unif(u: &Unif) {
    println!("format: unif revision {}", u.revision);
    println!("board: {}", u.board);
    if let Some(n) = &u.name {
        println!("name: {n}");
    }
    if let Some(m) = u.mirroring {
        println!("mirroring: {}", m.name());
    }
    println!("battery: {}", if u.battery { "yes" } else { "no" });
    if let Some(t) = u.timing {
        println!("timing: {}", t.name());
    }
    println!("prg: {} bytes", u.prg_len());
    println!("chr: {} bytes", u.chr_len());
    for c in &u.chunks {
        println!("chunk: {} {} bytes at {}", c.id, c.data.len, c.data.offset);
    }
}

fn print_disk(d: &Fds) {
    println!("format: {}", d.container.name());
    println!("sides: {}", d.sides.len());
    for (i, s) in d.sides.iter().enumerate() {
        println!("side {i}: offset {}", s.offset);
        if let Some(n) = &s.info {
            println!(
                "  game {:?} type {:#04x} revision {} side {} disk {} boot file {}{}",
                n.game_name,
                n.game_type,
                n.revision,
                n.side_number,
                n.disk_number,
                n.boot_file,
                if n.verified { "" } else { " (unverified)" }
            );
            println!(
                "  manufacturer {:#04x} country {:#04x} made {:02x}-{:02x}-{:02x} rewritten {:02x}-{:02x}-{:02x} x{:02x}",
                n.manufacturer,
                n.country,
                n.manufacturing_date[0],
                n.manufacturing_date[1],
                n.manufacturing_date[2],
                n.rewrite_date[0],
                n.rewrite_date[1],
                n.rewrite_date[2],
                n.rewrite_count
            );
        }
        if let Some(c) = s.file_count {
            println!("  files: {} declared, {} found", c, s.files.len());
        }
        for f in &s.files {
            println!(
                "  file {} id {} {:?} {} load ${:04X} size {} data at {}{}",
                f.number,
                f.id,
                f.name,
                f.kind.name(),
                f.load_addr,
                f.size,
                f.data.offset,
                if f.hidden { " (hidden)" } else { "" }
            );
        }
        for p in &s.problems {
            println!("  problem at {}: {}", p.offset, p.reason);
        }
    }
}
