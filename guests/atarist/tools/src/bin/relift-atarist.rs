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
    /// Discover the 68000 code of a program or volume and report its functions.
    Functions {
        /// The program or volume, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
        /// The address of the base page a program loads at.
        #[arg(long, default_value_t = 0x1_0000)]
        basepage: u32,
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
        Command::Functions {
            file,
            json,
            basepage,
        } => {
            let b = input(&file)?;
            let config = relift_atarist_analyze::Config {
                basepage,
                boot_base: basepage,
                ..relift_atarist_analyze::Config::default()
            };
            let r = relift_atarist_analyze::analyze(&b, config)
                .map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&functions_json(&r))
            } else {
                print_functions(&r);
                Ok(())
            }
        }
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

fn hex(v: u32) -> String {
    format!("{v:#08x}")
}

fn functions_json(r: &relift_atarist_analyze::Report) -> Value {
    let units: Vec<Value> = r
        .units
        .iter()
        .map(|u| {
            json!({
                "name": u.name,
                "kind": u.kind.name(),
                "base": hex(u.base),
                "entry": hex(u.entry),
                "text_bytes": u.text_len,
                "covered_bytes": u.covered,
                "instructions": u.instructions.len(),
                "blocks": u.blocks.len(),
                "rounds": u.rounds,
                "functions": u.functions.iter().map(|f| json!({
                    "entry": hex(f.entry),
                    "how": f.how,
                    "instructions": f.instructions,
                    "bytes": f.bytes,
                })).collect::<Vec<_>>(),
                "unresolved": u.open.iter().map(|o| json!({
                    "pc": hex(o.pc),
                    "kind": o.kind,
                    "why": o.why,
                })).collect::<Vec<_>>(),
                "os_calls": u.os_calls.iter().map(|c| json!({
                    "trap": c.trap,
                    "function": c.function,
                    "sites": c.sites.iter().map(|s| hex(*s)).collect::<Vec<_>>(),
                })).collect::<Vec<_>>(),
                "installs": u.installs.iter().map(|i| json!({
                    "site": hex(i.site),
                    "slot": i.slot.map(relift_atarist_analyze::slot_name),
                    "handler": hex(i.handler),
                    "via": i.via,
                })).collect::<Vec<_>>(),
                "needs_concrete_run": u.findings.iter().map(|f| json!({
                    "site": hex(f.site),
                    "what": f.what,
                })).collect::<Vec<_>>(),
            })
        })
        .collect();
    json!({ "units": units })
}

fn print_functions(r: &relift_atarist_analyze::Report) {
    for u in &r.units {
        println!(
            "{} ({}) base {} entry {}",
            u.name,
            u.kind.name(),
            hex(u.base),
            hex(u.entry)
        );
        println!(
            "  {} functions, {} blocks, {} instructions, {} of {} text bytes ({:.1}%)",
            u.functions.len(),
            u.blocks.len(),
            u.instructions.len(),
            u.covered,
            u.text_len,
            u.coverage() * 100.0
        );
        for f in &u.functions {
            println!(
                "  {} {:<16} {:>5} insns {:>6} bytes",
                hex(f.entry),
                f.how,
                f.instructions,
                f.bytes
            );
        }
        for o in &u.open {
            println!("  unresolved {} at {}: {}", o.kind, hex(o.pc), o.why);
        }
        for c in &u.os_calls {
            let n = c.function.map_or("?".to_string(), |f| format!("{f:#x}"));
            println!("  trap #{} function {n}: {} sites", c.trap, c.sites.len());
        }
        for i in &u.installs {
            let s = i
                .slot
                .map_or("?".to_string(), relift_atarist_analyze::slot_name);
            println!(
                "  installs {} at {} by {} at {}",
                hex(i.handler),
                s,
                i.via,
                hex(i.site)
            );
        }
        for f in &u.findings {
            println!("  needs a concrete run at {}: {}", hex(f.site), f.what);
        }
    }
}
