//! `relift-samfile`: print the layout, DOS, directory and boot sector of a SAM
//! Coupé disk image, or the facts of an SBT file.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_samcoupe_formats::dir::{self, DiskInfo, Entry};
use relift_samcoupe_formats::sbt::Sbt;
use relift_samcoupe_formats::{Image, Layout};
use relift_samcoupe_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect SAM Coupé disk images and SBT files.
#[derive(Parser, Debug)]
#[command(name = "relift-samfile", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the layout, geometry, DOS, directory and boot signature.
    Info {
        /// The image (`.mgt`, `.img`, `.dsk`, `.sad`) or `.sbt`, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-samfile", |cli| match cli.command {
        Command::Info { file, json } => {
            let bytes = input(&file)?;
            let ext = file
                .extension()
                .and_then(|e| e.to_str())
                .map(str::to_ascii_lowercase);
            let named = |e: relift_samcoupe_formats::Error| format!("{}: {e}", file.display());
            if ext.as_deref() == Some("sbt") {
                let s = Sbt::parse(&bytes).map_err(named)?;
                let v = json!({
                    "kind": "sbt",
                    "length": s.length,
                    "boot_signature": s.signed,
                    "load": s.load,
                    "execute": s.load,
                });
                return if json {
                    print_json(&v)
                } else {
                    let mut out = std::io::stdout().lock();
                    writeln!(
                        out,
                        "kind: sbt ({} bytes), load and execute {:#X}, BOOT signature: {}",
                        s.length,
                        s.load,
                        if s.signed { "yes" } else { "no" }
                    )?;
                    Ok(())
                };
            }
            let image = Image::parse(&bytes, ext.as_deref()).map_err(named)?;
            let (info, entries) = dir::read(&image).map_err(named)?;
            if json {
                print_json(&to_json(&image, &info, &entries))
            } else {
                print_text(&image, &info, &entries)
            }
        }
    })
}

fn entry_json(e: &Entry) -> Value {
    json!({
        "slot": e.slot,
        "type": e.file_type.name(),
        "name": e.name,
        "hidden": e.hidden,
        "protected": e.protected,
        "sectors": e.sectors,
        "first_track": e.first.0,
        "first_sector": e.first.1,
        "start": e.start,
        "length": e.length,
        "execute": e.execute,
        "autorun_line": e.autorun_line,
    })
}

fn to_json(image: &Image<'_>, info: &DiskInfo, entries: &[Entry]) -> Value {
    let g = &image.geometry;
    json!({
        "kind": image.layout.name(),
        "sides": g.sides,
        "tracks": g.tracks,
        "sectors": g.sectors,
        "sector_size": g.sector_size,
        "dos": info.dos.name(),
        "dir_tracks": info.dir_tracks,
        "label": info.label,
        "bootable": image.bootable(),
        "files": entries.iter().map(entry_json).collect::<Vec<_>>(),
    })
}

fn print_text(image: &Image<'_>, info: &DiskInfo, entries: &[Entry]) -> Result<(), BoxError> {
    let mut out = std::io::stdout().lock();
    let g = &image.geometry;
    let order = match image.layout {
        Layout::Mgt => "sides interleaved",
        Layout::Img | Layout::Sad => "side 0 then side 1",
    };
    writeln!(
        out,
        "kind: {} ({} sides, {} tracks, {} x {} byte sectors, {order})",
        image.layout.name(),
        g.sides,
        g.tracks,
        g.sectors,
        g.sector_size
    )?;
    writeln!(
        out,
        "dos: {}, {} directory tracks",
        info.dos.name(),
        info.dir_tracks
    )?;
    if let Some(l) = &info.label {
        writeln!(out, "label: {l}")?;
    }
    writeln!(
        out,
        "bootable: {}",
        if image.bootable() { "yes" } else { "no" }
    )?;
    for e in entries {
        write!(
            out,
            "{:3} {:10} {:16} {:6}",
            e.slot,
            e.name,
            e.file_type.name(),
            e.length
        )?;
        if let Some(s) = e.start {
            write!(out, " start {s:#X}")?;
        }
        if let Some(x) = e.execute {
            write!(out, " execute {x:#X}")?;
        }
        if let Some(l) = e.autorun_line {
            write!(out, " line {l}")?;
        }
        writeln!(out)?;
    }
    Ok(())
}
