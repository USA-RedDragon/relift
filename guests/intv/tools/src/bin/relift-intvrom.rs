//! `relift-intvrom`: print the format, memory map, Mattel pages,
//! bankswitched windows, RAM and features of an Intellivision cartridge.

use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_intv_formats::map::Range;
use relift_intv_formats::{Cartridge, Features};
use relift_intv_tools::{input, print_json, run};
use serde_json::{Value, json};

/// Inspect Intellivision cartridge images.
#[derive(Parser, Debug)]
#[command(name = "relift-intvrom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the format, map, pages, RAM and features of an image.
    Info {
        /// The image (.bin, .int, .itv, .rom, .luigi), or - for stdin.
        file: PathBuf,
        /// The CFG of a BIN image; by default the file beside it with the
        /// extension .cfg, if there is one.
        #[arg(long)]
        cfg: Option<PathBuf>,
        /// Read a BIN with relift's default map even if a CFG is beside it.
        #[arg(long)]
        no_cfg: bool,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-intvrom", |cli| match cli.command {
        Command::Info {
            file,
            cfg,
            no_cfg,
            json,
        } => {
            let rom = input(&file)?;
            let cfg_path = if no_cfg {
                None
            } else {
                cfg.or_else(|| {
                    let p = file.with_extension("cfg");
                    (file.as_os_str() != "-" && p != file && p.is_file()).then_some(p)
                })
            };
            let text = match &cfg_path {
                Some(p) => Some(
                    String::from_utf8(input(p)?)
                        .map_err(|_| format!("{}: the CFG is not UTF-8", p.display()))?,
                ),
                None => None,
            };
            let cart = Cartridge::parse(&rom, text.as_deref())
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

fn hex(r: &Range) -> String {
    format!("${:04X}-${:04X}", r.lo, r.hi)
}

fn features_json(f: &Features) -> Value {
    json!({
        "ecs": f.ecs.name(),
        "voice": f.voice.name(),
        "intv2": f.intv2.name(),
        "kc": f.kc.name(),
        "tv": f.tv.name(),
        "jlp_accel": f.jlp_accel,
        "jlp_flash": f.jlp_flash,
        "lto_mapper": f.lto_mapper,
    })
}

fn to_json(c: &Cartridge) -> Value {
    let l = &c.layout;
    json!({
        "format": c.format.name(),
        "len": c.len,
        "title": c.title,
        "readable": l.readable().iter().map(hex).collect::<Vec<_>>(),
        "writable": l.writable().iter().map(|(r, w)| json!({"range": hex(r), "width": w})).collect::<Vec<_>>(),
        "bankswitched": l.bankswitched().iter().map(hex).collect::<Vec<_>>(),
        "paged": l.paged().iter().map(|(ch, p)| json!({"chapter": format!("${:X}000", ch), "pages": p})).collect::<Vec<_>>(),
        "segments": c.segments.iter().map(|s| json!({"range": hex(&s.range), "page": s.page, "at": s.at})).collect::<Vec<_>>(),
        "hunks": c.hunks.iter().map(|(a, n)| json!({"at": a, "words": n})).collect::<Vec<_>>(),
        "preloads": c.preloads.iter().map(|p| json!({"at": p.at, "words": p.words.len()})).collect::<Vec<_>>(),
        "features": features_json(&c.features),
        "notes": c.notes,
    })
}

fn print_text(c: &Cartridge) {
    let l = &c.layout;
    println!("format: {} ({} bytes)", c.format.name(), c.len);
    if let Some(t) = &c.title {
        println!("title: {t}");
    }
    for r in l.readable() {
        println!("rom: {}", hex(&r));
    }
    for (r, w) in l.writable() {
        println!("ram: {} ({w}-bit)", hex(&r));
    }
    for r in l.bankswitched() {
        println!("bankswitched: {}", hex(&r));
    }
    for (ch, pages) in l.paged() {
        let p: Vec<_> = pages.iter().map(u8::to_string).collect();
        println!("paged: ${ch:X}000 pages {}", p.join(" "));
    }
    let f = &c.features;
    println!(
        "features: ecs {}, voice {}, intv2 {}, kc {}, tv {}, jlp {} ({} flash sectors), lto mapper {}",
        f.ecs.name(),
        f.voice.name(),
        f.intv2.name(),
        f.kc.name(),
        f.tv.name(),
        f.jlp_accel,
        f.jlp_flash,
        if f.lto_mapper { "on" } else { "off" }
    );
    for n in &c.notes {
        println!("note: {n}");
    }
}
