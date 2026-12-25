//! `relift-epfile`: print the modules of an Enterprise EXOS file, or the
//! volume and root directory of an EXDOS disk image with the modules of each
//! file on it.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_enterprise_formats::exos::{self, Module};
use relift_enterprise_formats::fat::Volume;
use relift_enterprise_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect Enterprise files and disk images.
#[derive(Parser, Debug)]
#[command(name = "relift-epfile", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print an EXOS file's modules, or a disk's volume and files.
    Info {
        /// The EXOS file or the disk image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn module_json(m: &Module) -> Value {
    json!({
        "offset": m.offset,
        "type": m.module_type.name(),
        "size": m.size,
        "init": m.init,
        "body_offset": m.body.start,
        "body_len": m.body.len(),
        "load": m.load(),
        "relocations": m.relocatable.as_ref().map(|r| r.relocations.len()),
        "loaded_len": m.relocatable.as_ref().map(|r| r.image.len()),
    })
}

fn modules_text(out: &mut impl Write, indent: &str, ms: &[Module]) -> std::io::Result<()> {
    for m in ms {
        write!(
            out,
            "{indent}module at {:#x}: {} ({} bytes)",
            m.offset,
            m.module_type.name(),
            m.body.len()
        )?;
        if let Some(l) = m.load() {
            write!(out, ", load and start {l:#06X}")?;
        }
        if let Some(r) = &m.relocatable {
            write!(
                out,
                ", {} bytes loaded, {} relocations",
                r.image.len(),
                r.relocations.len()
            )?;
        }
        writeln!(out)?;
    }
    Ok(())
}

fn main() -> ExitCode {
    run::<Cli>("relift-epfile", |cli| match cli.command {
        Command::Info { file, json } => {
            let bytes = input(&file)?;
            let named = |e: relift_enterprise_formats::Error| format!("{}: {e}", file.display());
            if exos::is_module(&bytes) {
                let ms = exos::modules(&bytes).map_err(named)?;
                if json {
                    return print_json(&json!({
                        "kind": "exos",
                        "modules": ms.iter().map(module_json).collect::<Vec<_>>(),
                    }));
                }
                let mut out = std::io::stdout().lock();
                writeln!(out, "kind: exos ({} bytes)", bytes.len())?;
                modules_text(&mut out, "", &ms)?;
                return Ok(());
            }
            let vol = Volume::parse(&bytes).map_err(named)?;
            if json {
                print_json(&disk_json(&vol)?)
            } else {
                disk_text(&vol)
            }
        }
    })
}

fn disk_json(vol: &Volume<'_>) -> Result<Value, BoxError> {
    let b = &vol.bpb;
    let mut files = Vec::new();
    for e in vol.root() {
        let modules = if e.is_dir() {
            None
        } else {
            let data = vol.read(&e)?;
            exos::modules(&data)
                .ok()
                .map(|ms| ms.iter().map(module_json).collect::<Vec<_>>())
        };
        files.push(json!({
            "name": e.name,
            "attributes": e.attributes,
            "cluster": e.cluster,
            "size": e.size,
            "modules": modules,
        }));
    }
    Ok(json!({
        "kind": "fat12",
        "sector_size": b.sector_size,
        "sectors": b.sectors,
        "cluster_sectors": b.cluster_sectors,
        "track_sectors": b.track_sectors,
        "heads": b.heads,
        "media": b.media,
        "bpb_from_boot_sector": b.from_boot_sector,
        "boot_signature": vol.boot_signature,
        "label": vol.label,
        "files": files,
    }))
}

fn disk_text(vol: &Volume<'_>) -> Result<(), BoxError> {
    let mut out = std::io::stdout().lock();
    let b = &vol.bpb;
    writeln!(
        out,
        "kind: fat12 ({} sectors of {} bytes, {} per track, {} sides, media {:#04X}, geometry from {})",
        b.sectors,
        b.sector_size,
        b.track_sectors,
        b.heads,
        b.media,
        if b.from_boot_sector {
            "boot sector"
        } else {
            "size"
        }
    )?;
    if let Some(l) = &vol.label {
        writeln!(out, "label: {l}")?;
    }
    for e in vol.root() {
        writeln!(
            out,
            "{:12} {:8}{}",
            e.name,
            e.size,
            if e.is_dir() { " <dir>" } else { "" }
        )?;
        if !e.is_dir()
            && let Ok(ms) = exos::modules(&vol.read(&e)?)
        {
            modules_text(&mut out, "  ", &ms)?;
        }
    }
    Ok(())
}
