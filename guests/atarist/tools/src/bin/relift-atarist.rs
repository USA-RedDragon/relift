//! `relift-atarist`: describe Atari ST inputs and get files off FAT12 volumes.

use std::path::{Path, PathBuf};
use std::process::ExitCode;

use clap::{Parser, Subcommand, ValueEnum};
use relift_atarist_formats::boot::BootSector;
use relift_atarist_formats::rom::{CartKind, Cartridge, TosHeader};
use relift_atarist_formats::{Fat, Image, Kind, Program, Volume, detect};
use relift_atarist_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect Atari ST volumes, executables, cartridges and TOS ROMs.
#[derive(Parser, Debug)]
#[command(name = "relift-atarist", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Clone, Copy, Debug, ValueEnum)]
enum KindArg {
    Volume,
    Prg,
    Cartridge,
    Tos,
}

impl From<KindArg> for Kind {
    fn from(k: KindArg) -> Self {
        match k {
            KindArg::Volume => Kind::Volume,
            KindArg::Prg => Kind::Program,
            KindArg::Cartridge => Kind::Cartridge,
            KindArg::Tos => Kind::Tos,
        }
    }
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Describe an input: its kind and what its headers say.
    Info {
        /// The input, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
        /// Read the input as this kind instead of detecting it.
        #[arg(long, value_enum)]
        kind: Option<KindArg>,
    },
    /// List the files on a FAT12 volume (a floppy's sectors in order).
    Files {
        /// The volume, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// Write one file of a FAT12 volume to stdout or to `--out`.
    Extract {
        /// The volume.
        file: PathBuf,
        /// The path on the disk (`AUTO/START.PRG`).
        path: String,
        /// Write here instead of stdout.
        #[arg(long)]
        out: Option<PathBuf>,
    },
}

fn write(path: &Path, bytes: &[u8]) -> Result<(), BoxError> {
    relift_cache::write_if_changed(path, bytes)
        .map(|_| ())
        .map_err(|e| format!("{}: {e}", path.display()).into())
}

fn with_fat<T>(
    file: &Path,
    body: impl FnOnce(&Fat<'_>) -> Result<T, BoxError>,
) -> Result<T, BoxError> {
    let b = input(file)?;
    let v = Volume::new(&b).map_err(|e| format!("{}: {e}", file.display()))?;
    let fs = Fat::open(&v, v.geometry.tracks).map_err(|e| format!("{}: {e}", file.display()))?;
    body(&fs)
}

fn main() -> ExitCode {
    run::<Cli>("relift-atarist", |cli| match cli.command {
        Command::Info { file, json, kind } => {
            let b = input(&file)?;
            let img = detect::parse(&b, kind.map(Kind::from))
                .map_err(|e| format!("{}: {e}", file.display()))?;
            let v = to_json(&img, &b);
            if json {
                print_json(&v)
            } else {
                print_text(&v);
                Ok(())
            }
        }
        Command::Files { file, json } => with_fat(&file, |fs| {
            let files = fs.walk()?;
            if json {
                let v: Vec<Value> = files
                    .iter()
                    .map(|(p, e)| {
                        json!({"path": p, "size": e.size, "dir": e.is_dir(), "attributes": e.attributes})
                    })
                    .collect();
                print_json(&Value::Array(v))
            } else {
                for (p, e) in files {
                    if e.is_dir() {
                        println!("{:>8}  {p}/", "dir");
                    } else {
                        println!("{:>8}  {p}", e.size);
                    }
                }
                Ok(())
            }
        }),
        Command::Extract { file, path, out } => {
            let bytes = with_fat(&file, |fs| Ok(fs.read(&path)?))?;
            match out {
                Some(o) => write(&o, &bytes),
                None => {
                    use std::io::Write;
                    std::io::stdout().lock().write_all(&bytes)?;
                    Ok(())
                }
            }
        }
    })
}

fn volume_json(v: &Volume<'_>, bytes: &[u8]) -> Value {
    let boot = BootSector::parse(bytes).ok();
    let files = Fat::open(v, v.geometry.tracks)
        .ok()
        .and_then(|f| f.walk().ok())
        .map(|f| f.len());
    json!({
        "kind": "volume",
        "tracks": v.geometry.tracks,
        "sides": v.geometry.sides,
        "sectors": v.geometry.sectors,
        "boot_executable": boot.as_ref().map(|b| b.executable),
        "boot_checksum": boot.as_ref().map(|b| format!("{:#06x}", b.checksum)),
        "serial": boot.as_ref().map(|b| format!("{:06x}", b.serial)),
        "files": files,
    })
}

fn program_json(p: &Program) -> Value {
    json!({
        "kind": "prg",
        "text": p.text_len,
        "data": p.data_len,
        "bss": p.bss_len,
        "symbols": p.symbols_len,
        "flags": format!("{:#x}", p.flags),
        "absolute": p.absolute,
        "relocations": p.relocations.len(),
    })
}

fn cart_json(c: &Cartridge) -> Value {
    let (kind, programs) = match &c.kind {
        CartKind::Application(p) => ("application", p.iter().map(|p| p.name.clone()).collect()),
        CartKind::Diagnostic => ("diagnostic", Vec::new()),
        CartKind::Raw => ("raw", Vec::new()),
    };
    json!({"kind": "cartridge", "cartridge": kind, "programs": programs})
}

fn tos_json(h: &TosHeader) -> Value {
    json!({
        "kind": "tos",
        "version": format!("{}.{:02x}", h.version >> 8, h.version & 0xFF),
        "base": format!("{:#x}", h.base),
        "reset": format!("{:#x}", h.reset),
        "pal": h.pal(),
        "country": h.country(),
    })
}

fn to_json(img: &Image<'_>, bytes: &[u8]) -> Value {
    match img {
        Image::Volume(v) => volume_json(v, bytes),
        Image::Program(p) => program_json(p),
        Image::Cartridge(c) => cart_json(c),
        Image::Tos(h) => tos_json(h),
    }
}

fn print_text(v: &Value) {
    if let Value::Object(m) = v {
        for (k, val) in m {
            match val {
                Value::Null => {}
                Value::String(s) => println!("{k}: {s}"),
                Value::Array(a) => {
                    let s: Vec<String> = a
                        .iter()
                        .map(|x| x.as_str().map_or_else(|| x.to_string(), str::to_string))
                        .collect();
                    println!("{k}: {}", s.join(", "));
                }
                other => println!("{k}: {other}"),
            }
        }
    }
}
