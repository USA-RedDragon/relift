//! `relift-x68k`: describe Sharp X68000 images, list and read Human68k files,
//! and print the header of an HU executable.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_x68k_formats::human68k::display;
use relift_x68k_formats::{Boot, Floppy, HardDisk, RomRole, Volume, XFile};
use relift_x68k_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect X68000 floppy and hard disk images, Human68k files and executables.
#[derive(Parser, Debug)]
#[command(name = "relift-x68k", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Describe an image: format, geometry, partitions, BPB, volume and boot record.
    Info {
        /// The image (XDF, HDM, DIM, D88, HDF, HDS, .X, ROM), or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// List a directory of the Human68k volume of an image.
    Ls {
        /// The disk image.
        image: PathBuf,
        /// The directory, `/` or `\` separated; the root by default.
        path: Option<String>,
    },
    /// Write a file of the Human68k volume of an image to stdout.
    Cat {
        /// The disk image.
        image: PathBuf,
        /// The file path; `\xNN` stands for a raw byte of a Shift-JIS name.
        path: String,
    },
    /// Print the header and relocation count of an HU executable.
    X {
        /// The `.X` file.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-x68k", |cli| match cli.command {
        Command::Info { file, json } => {
            let bytes = input(&file)?;
            let v = describe(&bytes).map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&v)
            } else {
                print_text(&v);
                Ok(())
            }
        }
        Command::Ls { image, path } => {
            let bytes = input(&image)?;
            with_volume(&bytes, |v| {
                let entries = v.list(path.as_deref().unwrap_or(""))?;
                for e in entries {
                    let (y, mo, d) = e.ymd();
                    let (h, mi, s) = e.hms();
                    let kind = if e.is_dir() { 'd' } else { '-' };
                    println!(
                        "{kind} {:02x} {:>10} {y:04}-{mo:02}-{d:02} {h:02}:{mi:02}:{s:02} {}",
                        e.attr,
                        e.size,
                        e.display_name()
                    );
                }
                Ok(())
            })
            .map_err(|e| format!("{}: {e}", image.display()).into())
        }
        Command::Cat { image, path } => {
            let bytes = input(&image)?;
            let data = with_volume(&bytes, |v| Ok(v.read(&path)?))
                .map_err(|e| format!("{}: {e}", image.display()))?;
            let mut out = std::io::stdout().lock();
            out.write_all(&data)?;
            Ok(())
        }
        Command::X { file, json } => {
            let bytes = input(&file)?;
            let x = XFile::parse(&bytes).map_err(|e| format!("{}: {e}", file.display()))?;
            let fixups = x.fixups().map_err(|e| format!("{}: {e}", file.display()))?;
            let h = x.header;
            let v = json!({
                "base": h.base, "entry": h.entry, "text": h.text, "data": h.data,
                "bss": h.bss, "reloc_bytes": h.reloc, "symbol_bytes": h.symbols,
                "relocations": fixups.len(), "trailing": x.trailing,
            });
            if json {
                print_json(&v)
            } else {
                print_text(&json!({"format": "hu-x", "exe": v}));
                Ok(())
            }
        }
    })
}

fn with_volume<T>(
    bytes: &[u8],
    f: impl FnOnce(&Volume<'_>) -> Result<T, BoxError>,
) -> Result<T, BoxError> {
    if bytes.starts_with(b"X68SCSI1") || bytes.get(0x800..0x804) == Some(b"X68K") {
        let d = HardDisk::parse(bytes)?;
        let p = d
            .first_human68k()
            .ok_or("no Human68k partition in the partition table")?;
        let v = Volume::mount(d.partition_bytes(p)?, false)?;
        return f(&v);
    }
    let fl = Floppy::parse(bytes)?;
    let v = Volume::mount_floppy(&fl)?;
    f(&v)
}

fn volume_json(bytes: &[u8]) -> Value {
    match volume_of(bytes) {
        Ok(v) => v,
        Err(e) => json!({"error": e.to_string()}),
    }
}

fn volume_of(bytes: &[u8]) -> Result<Value, BoxError> {
    let mut label = None;
    let v = with_volume(bytes, |v| {
        label = v.label()?;
        let b = v.bpb;
        Ok(json!({
            "dialect": b.dialect.name(),
            "fat": v.fat_kind.name(),
            "bytes_per_sector": b.bytes_per_sector,
            "sectors_per_cluster": b.sectors_per_cluster,
            "fats": b.fats,
            "reserved": b.reserved,
            "root_entries": b.root_entries,
            "total_sectors": b.total_sectors,
            "media": b.media,
            "fat_sectors": b.fat_sectors,
            "clusters": b.clusters(),
            "label": label.as_deref().map(display),
        }))
    })?;
    Ok(v)
}

fn boot_json(boot: &[u8]) -> Value {
    match Boot::parse(boot) {
        Ok(b) => json!({
            "load_address": b.load_address,
            "branch_target": b.branch_target,
            "first_bytes": b.bytes[..16].iter().map(|x| format!("{x:02x}")).collect::<String>(),
            "nonzero": b.bytes.iter().filter(|&&x| x != 0).count(),
        }),
        Err(e) => json!({"error": e.to_string()}),
    }
}

fn describe(bytes: &[u8]) -> Result<Value, BoxError> {
    if bytes.is_empty() {
        return Err(relift_x68k_formats::Error::Empty.into());
    }
    if bytes.starts_with(b"HU") {
        let x = XFile::parse(bytes)?;
        let h = x.header;
        return Ok(json!({
            "format": "hu-x", "len": bytes.len(),
            "exe": {"base": h.base, "entry": h.entry, "text": h.text, "data": h.data,
                    "bss": h.bss, "reloc_bytes": h.reloc, "symbol_bytes": h.symbols,
                    "relocations": x.fixups()?.len(), "trailing": x.trailing},
        }));
    }
    if bytes.starts_with(b"X68SCSI1") {
        return hard(bytes, "hds");
    }
    if let Ok(f) = Floppy::parse(bytes) {
        let g = f.geometry();
        let boot = f.logical(0).map(|first| {
            let mut v = first.to_vec();
            let mut i = 1;
            while v.len() < 1024 {
                match f.logical(i) {
                    Some(s) => v.extend_from_slice(s),
                    None => break,
                }
                i += 1;
            }
            v
        });
        return Ok(json!({
            "format": "floppy", "len": bytes.len(),
            "container": f.container.name(),
            "media": f.media.map(|m| m.name()),
            "dim_type": f.dim_type,
            "label": display(&f.label),
            "write_protect": f.write_protect,
            "geometry": {"cylinders": g.cylinders, "heads": g.heads,
                         "sectors_per_track": g.sectors_per_track, "sector_size": g.sector_size},
            "boot": boot.as_deref().map_or(Value::Null, boot_json),
            "volume": volume_json(bytes),
        }));
    }
    if let Ok(role) = RomRole::identify(bytes.len()) {
        return Ok(json!({
            "format": "rom", "len": bytes.len(), "role": role.name(),
            "address": role.address(),
        }));
    }
    if bytes.get(0x800..0x804) == Some(b"X68K") {
        return hard(bytes, "hdf");
    }
    Err(relift_x68k_formats::Error::UnknownSize(bytes.len()).into())
}

fn hard(bytes: &[u8], format: &str) -> Result<Value, BoxError> {
    let d = HardDisk::parse(bytes)?;
    let parts: Vec<Value> = d
        .partitions
        .iter()
        .map(|p| {
            json!({"name": display(&p.name), "status": p.status, "start": p.start,
                   "records": p.records, "human68k": p.is_human68k()})
        })
        .collect();
    let vol = d
        .first_human68k()
        .map_or(Value::Null, |_| volume_json(bytes));
    Ok(json!({
        "format": format, "len": bytes.len(), "kind": d.kind.name(),
        "sector_size": d.sector_size, "sectors": d.sectors,
        "description": display(&d.description),
        "partitions": parts, "volume": vol,
    }))
}

fn print_text(v: &Value) {
    fn walk(prefix: &str, v: &Value) {
        match v {
            Value::Object(m) => {
                for (k, x) in m {
                    let key = if prefix.is_empty() {
                        k.clone()
                    } else {
                        format!("{prefix}.{k}")
                    };
                    walk(&key, x);
                }
            }
            Value::Array(a) => {
                for (i, x) in a.iter().enumerate() {
                    walk(&format!("{prefix}[{i}]"), x);
                }
            }
            Value::String(s) => println!("{prefix}: {s}"),
            Value::Null => println!("{prefix}: -"),
            other => println!("{prefix}: {other}"),
        }
    }
    walk("", v);
}
