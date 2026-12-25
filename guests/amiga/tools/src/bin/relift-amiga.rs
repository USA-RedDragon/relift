//! `relift-amiga`: inspect Amiga and CD32 inputs: floppies, hard disk
//! images, hunk executables and ROM dumps.

use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_amiga_formats::bootblock::Bootblock;
use relift_amiga_formats::fs::{Entry, EntryKind, Volume};
use relift_amiga_formats::image::{self, Image};
use relift_amiga_formats::{ExtAdf, HardDisk, HunkFile, Kickstart, TrackKind};
use relift_amiga_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect Amiga and CD32 inputs.
#[derive(Parser, Debug)]
#[command(name = "relift-amiga", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print what the input is: floppy (bootblock, tracks, volume), hard
    /// disk (partitions), hunk executable or ROM.
    Info {
        /// The input (.adf, extended .adf, .hdf, an executable, .rom), or -
        /// for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// List the files of a floppy's or a hard disk partition's volume.
    Files {
        /// The floppy or hard disk image.
        file: PathBuf,
        /// The partition of a hard disk image.
        #[arg(long, default_value_t = 0)]
        partition: usize,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// Write one file of a volume to stdout.
    Cat {
        /// The floppy or hard disk image.
        file: PathBuf,
        /// The path on the volume.
        path: String,
        /// The partition of a hard disk image.
        #[arg(long, default_value_t = 0)]
        partition: usize,
    },
    /// List the hunks of a load file, given directly or as a path on a
    /// floppy (`image.adf:c/prog`).
    Hunks {
        /// The load file, or `image:path`.
        file: String,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn ext(p: &Path) -> Option<&str> {
    p.extension().and_then(|e| e.to_str())
}

fn open(p: &Path) -> Result<(Vec<u8>, Image), BoxError> {
    let b = input(p)?;
    let i = image::open(&b, ext(p)).map_err(|e| format!("{}: {e}", p.display()))?;
    Ok((b, i))
}

fn volume_bytes(b: &[u8], img: &Image, partition: usize) -> Result<(Vec<u8>, usize), BoxError> {
    match img {
        Image::Floppy(x) => Ok((x.to_adf()?.data, 512)),
        Image::HardDisk(hd) => {
            let p = hd
                .partitions
                .get(partition)
                .ok_or_else(|| format!("no partition {partition}"))?;
            Ok((
                hd.partition_bytes(b, partition)?.to_vec(),
                p.block_bytes as usize,
            ))
        }
        _ => Err("the input has no filesystem".into()),
    }
}

fn kind(e: &Entry) -> Value {
    match &e.kind {
        EntryKind::File => json!("file"),
        EntryKind::Dir => json!("dir"),
        EntryKind::SoftLink(t) => json!({"softlink": t}),
        EntryKind::HardLinkFile(b) => json!({"hardlink-file": b}),
        EntryKind::HardLinkDir(b) => json!({"hardlink-dir": b}),
    }
}

fn floppy_json(x: &ExtAdf) -> Value {
    let raw = x.tracks.iter().filter(|t| t.kind != TrackKind::Dos).count();
    let adf = x.to_adf();
    let boot = adf
        .as_ref()
        .ok()
        .and_then(|a| Bootblock::parse(&a.data).ok());
    let first = x
        .tracks
        .first()
        .and_then(|t| t.dos_data(x.density().sectors()).ok());
    let boot = boot.or_else(|| first.and_then(|d| Bootblock::parse(&d).ok()));
    let vol = adf.as_ref().ok().and_then(|a| {
        Volume::mount(&a.data, 512).ok().map(|v| {
            json!({
                "name": v.name,
                "dos_type": v.dos.name(),
                "created": v.created.iso(),
                "free_blocks": v.free_blocks(),
                "blocks": v.blocks,
            })
        })
    });
    json!({
        "kind": if x.tracks.iter().all(|t| t.kind == TrackKind::Dos) { "adf" } else { "extended-adf" },
        "density": x.density().name(),
        "tracks": x.tracks.len(),
        "raw_tracks": raw,
        "amigados_readable": adf.is_ok(),
        "bootblock": boot.map(|b| json!({
            "dos_type": b.dos.map(|d| d.name()),
            "magic": format!("{:#010x}", b.magic),
            "checksum_ok": b.checksum_ok,
            "bootable": b.bootable,
            "root": b.root,
        })),
        "volume": vol,
    })
}

fn hd_json(hd: &HardDisk) -> Value {
    json!({
        "kind": "hard-disk",
        "rdb_block": hd.rdb_block,
        "geometry": {"cylinders": hd.geometry.0, "heads": hd.geometry.1, "sectors": hd.geometry.2},
        "partitions": hd.partitions.iter().map(|p| json!({
            "name": p.name,
            "start": p.start,
            "blocks": p.blocks,
            "block_bytes": p.block_bytes,
            "dos_type": p.dos().map_or_else(|| format!("{:#010x}", p.dos_type), |d| d.name()),
            "bootable": p.bootable,
            "boot_pri": p.boot_pri,
        })).collect::<Vec<_>>(),
    })
}

fn hunks_json(h: &HunkFile) -> Value {
    json!({
        "kind": "hunk",
        "first": h.first,
        "libraries": h.libraries,
        "hunks": h.hunks.iter().enumerate().map(|(i, x)| json!({
            "index": i,
            "type": x.kind.name(),
            "memory": x.mem.name(),
            "alloc": x.alloc,
            "stored": x.data.len(),
            "relocs": x.relocs.iter().map(|(t, o)| json!({"target": t, "count": o.len()})).collect::<Vec<_>>(),
            "symbols": x.symbols.len(),
            "name": x.name,
        })).collect::<Vec<_>>(),
    })
}

fn rom_json(k: &Kickstart) -> Value {
    json!({
        "kind": "rom",
        "size": k.size,
        "slot": k.slot.name(),
        "base": format!("{:#08x}", k.base),
        "reset_pc": format!("{:#010x}", k.reset.1),
        "version": format!("{}.{}", k.version.0, k.version.1),
        "checksum_ok": k.checksum_ok,
        "aros": k.aros,
    })
}

fn info_json(img: &Image) -> Value {
    match img {
        Image::Floppy(x) => floppy_json(x),
        Image::HardDisk(hd) => hd_json(hd),
        Image::Hunk(h) => hunks_json(h),
        Image::Rom(k) => rom_json(k),
    }
}

fn print_text(v: &Value, indent: usize) -> Result<(), BoxError> {
    let mut out = std::io::stdout().lock();
    text(&mut out, v, indent)?;
    Ok(())
}

fn text(out: &mut impl Write, v: &Value, indent: usize) -> std::io::Result<()> {
    let pad = "  ".repeat(indent);
    match v {
        Value::Object(m) => {
            for (k, x) in m {
                match x {
                    Value::Object(_) | Value::Array(_) => {
                        writeln!(out, "{pad}{k}:")?;
                        text(out, x, indent + 1)?;
                    }
                    Value::String(s) => writeln!(out, "{pad}{k}: {s}")?,
                    other => writeln!(out, "{pad}{k}: {other}")?,
                }
            }
        }
        Value::Array(a) => {
            for (i, x) in a.iter().enumerate() {
                writeln!(out, "{pad}[{i}]")?;
                text(out, x, indent + 1)?;
            }
        }
        Value::String(s) => writeln!(out, "{pad}{s}")?,
        other => writeln!(out, "{pad}{other}")?,
    }
    Ok(())
}

fn load_hunks(spec: &str) -> Result<HunkFile, BoxError> {
    let direct = Path::new(spec);
    if direct.exists() || spec == "-" {
        return Ok(HunkFile::parse(&input(direct)?)?);
    }
    let (img, path) = spec
        .rsplit_once(':')
        .ok_or_else(|| format!("{spec}: no such file"))?;
    let (b, i) = open(Path::new(img))?;
    let (data, bsize) = volume_bytes(&b, &i, 0)?;
    let vol = Volume::mount(&data, bsize)?;
    let e = vol.lookup(path)?;
    Ok(HunkFile::parse(&vol.read(&e)?)?)
}

fn main() -> ExitCode {
    run::<Cli>("relift-amiga", |cli| match cli.command {
        Command::Info { file, json } => {
            let (_, img) = open(&file)?;
            let v = info_json(&img);
            if json {
                print_json(&v)
            } else {
                print_text(&v, 0)
            }
        }
        Command::Files {
            file,
            partition,
            json,
        } => {
            let (b, img) = open(&file)?;
            let (data, bsize) = volume_bytes(&b, &img, partition)?;
            let vol = Volume::mount(&data, bsize)?;
            let list = vol.walk()?;
            if json {
                print_json(&Value::Array(
                    list.iter()
                        .map(|(p, e)| {
                            json!({
                                "path": p,
                                "kind": kind(e),
                                "size": e.size,
                                "protect": format!("{:#010x}", e.protect),
                                "date": e.date.iso(),
                                "comment": e.comment,
                            })
                        })
                        .collect(),
                ))
            } else {
                let mut out = std::io::stdout().lock();
                for (p, e) in &list {
                    let k = if e.kind == EntryKind::Dir { "dir" } else { "" };
                    writeln!(out, "{:>8} {k:3} {} {p}", e.size, e.date.iso())?;
                }
                Ok(())
            }
        }
        Command::Cat {
            file,
            path,
            partition,
        } => {
            let (b, img) = open(&file)?;
            let (data, bsize) = volume_bytes(&b, &img, partition)?;
            let vol = Volume::mount(&data, bsize)?;
            let e = vol.lookup(&path)?;
            let bytes = vol.read(&e)?;
            std::io::stdout().lock().write_all(&bytes)?;
            Ok(())
        }
        Command::Hunks { file, json } => {
            let h = load_hunks(&file)?;
            let v = hunks_json(&h);
            if json {
                print_json(&v)
            } else {
                print_text(&v, 0)
            }
        }
    })
}
