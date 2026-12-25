//! `relift-qlimg`: describe Sinclair QL microdrive and floppy images, ROMs
//! and jobs, list a medium's files, extract one, and build a synthetic
//! medium from host files.

use std::path::{Path, PathBuf};
use std::process::ExitCode;

use clap::{Parser, Subcommand, ValueEnum};
use relift_ql_formats::synth::{self, Density, File};
use relift_ql_formats::{
    Entry, FileType, Floppy, Group, Job, Mdv, Rom, SystemRom, Variant, header, xtcc,
};
use relift_ql_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect Sinclair QL media, ROMs and jobs.
#[derive(Parser, Debug)]
#[command(name = "relift-qlimg", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, ValueEnum)]
enum Kind {
    Mdv,
    Flp,
    Rom,
    System,
    Job,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, ValueEnum)]
enum Medium {
    Mdv,
    Dd,
    Hd,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print what an image holds.
    Info {
        /// The image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
        /// The image kind, instead of the one the extension and bytes give.
        #[arg(long, value_enum)]
        kind: Option<Kind>,
    },
    /// List the files of a microdrive or floppy, one per line.
    Files {
        /// The image, or - for stdin.
        file: PathBuf,
    },
    /// Write one file of a microdrive or floppy to `out`; an executable
    /// job gets an `XTcc` trailer with its data space.
    Extract {
        /// The image, or - for stdin.
        file: PathBuf,
        /// The file name on the medium.
        name: String,
        /// Where to write it.
        out: PathBuf,
        /// Write the data alone, with no `XTcc` trailer.
        #[arg(long)]
        raw: bool,
    },
    /// Build a formatted medium holding host files. A file whose bytes end
    /// with an `XTcc` trailer becomes an executable job.
    Build {
        /// The medium.
        #[arg(long, value_enum, default_value_t = Medium::Mdv)]
        medium: Medium,
        /// The medium name.
        #[arg(long, default_value = "RELIFT")]
        name: String,
        /// Where to write the image.
        out: PathBuf,
        /// The host files; each is stored under its file name.
        files: Vec<PathBuf>,
    },
}

enum Image {
    Mdv(Box<Mdv>),
    Flp(Box<Floppy>),
    Rom(Rom),
    System(SystemRom),
    Job(Job),
}

fn open(path: &Path, kind: Option<Kind>) -> Result<Image, BoxError> {
    let bytes = input(path)?;
    let ext = path
        .extension()
        .and_then(|e| e.to_str())
        .map(str::to_ascii_lowercase);
    let kind = kind.or(match ext.as_deref() {
        Some("mdv") => Some(Kind::Mdv),
        Some("img" | "dsk" | "flp") => Some(Kind::Flp),
        _ => None,
    });
    let kind = kind.unwrap_or_else(|| {
        if bytes.len() == relift_ql_formats::mdv::IMAGE_LEN {
            Kind::Mdv
        } else if bytes.starts_with(b"QL5A") || bytes.starts_with(b"QL5B") {
            Kind::Flp
        } else if bytes.starts_with(&[0x4a, 0xfb, 0, 1]) {
            Kind::Rom
        } else if bytes.get(6..8) == Some(&[0x4a, 0xfb]) {
            Kind::Job
        } else {
            Kind::System
        }
    });
    let at = |e: relift_ql_formats::Error| format!("{}: {e}", path.display());
    Ok(match kind {
        Kind::Mdv => Image::Mdv(Box::new(Mdv::parse(&bytes).map_err(at)?)),
        Kind::Flp => Image::Flp(Box::new(Floppy::parse(&bytes).map_err(at)?)),
        Kind::Rom => Image::Rom(Rom::parse(&bytes).map_err(at)?),
        Kind::System => Image::System(SystemRom::parse(&bytes).map_err(at)?),
        Kind::Job => Image::Job(Job::parse(&bytes).map_err(at)?),
    })
}

fn entries(img: &Image) -> Result<Vec<Entry>, BoxError> {
    Ok(match img {
        Image::Mdv(m) => m.entries()?,
        Image::Flp(f) => f.entries()?,
        _ => return Err("only a microdrive or floppy has files".into()),
    })
}

fn main() -> ExitCode {
    run::<Cli>("relift-qlimg", |cli| match cli.command {
        Command::Info { file, json, kind } => {
            let img = open(&file, kind)?;
            if json {
                print_json(&to_json(&img))
            } else {
                print_text(&img);
                Ok(())
            }
        }
        Command::Files { file } => {
            for e in entries(&open(&file, None)?)? {
                println!("{}", entry_line(&e));
            }
            Ok(())
        }
        Command::Extract {
            file,
            name,
            out,
            raw,
        } => {
            let (e, data) = match open(&file, None)? {
                Image::Mdv(m) => m.read(&name)?,
                Image::Flp(f) => f.read(&name)?,
                _ => return Err("only a microdrive or floppy has files".into()),
            };
            let data = if !raw && e.header.kind == FileType::Exec {
                header::with_xtcc(&data, e.header.data_space)
            } else {
                data
            };
            relift_cache::write_if_changed(&out, &data)
                .map_err(|e| format!("{}: {e}", out.display()))?;
            Ok(())
        }
        Command::Build {
            medium,
            name,
            out,
            files,
        } => {
            let mut held = Vec::new();
            for p in &files {
                let b = input(p)?;
                let n = p
                    .file_name()
                    .and_then(|n| n.to_str())
                    .ok_or_else(|| format!("{}: not a file name", p.display()))?
                    .to_string();
                if n.len() > header::NAME_MAX {
                    return Err(format!("{n}: longer than 36 characters").into());
                }
                held.push((n, b));
            }
            let list: Vec<File<'_>> = held
                .iter()
                .map(|(n, b)| match xtcc(b) {
                    Some(ds) => File {
                        name: n,
                        kind: FileType::Exec,
                        data_space: ds,
                        data: &b[..b.len() - 8],
                    },
                    None => File {
                        name: n,
                        kind: FileType::Data,
                        data_space: 0,
                        data: b,
                    },
                })
                .collect();
            let img = match medium {
                Medium::Mdv => synth::mdv(&name, 0x5ee5, &list),
                Medium::Dd => synth::floppy(Density::Double, &name, 0x5ee5, &list),
                Medium::Hd => synth::floppy(Density::High, &name, 0x5ee5, &list),
            };
            relift_cache::write_if_changed(&out, &img)
                .map_err(|e| format!("{}: {e}", out.display()))?;
            Ok(())
        }
    })
}

fn entry_line(e: &Entry) -> String {
    format!(
        "{:<36} {:>8} {:<11} {:08X}",
        e.header.name_text(),
        e.header.data_len(),
        e.header.kind.name(),
        e.header.data_space
    )
}

fn entry_json(e: &Entry) -> Value {
    json!({
        "file": e.file,
        "name": e.header.name_text(),
        "length": e.header.data_len(),
        "type": e.header.kind.name(),
        "type_byte": e.header.kind.byte(),
        "data_space": e.header.data_space,
        "access": e.header.access,
        "update": e.header.update,
        "version": e.header.version,
    })
}

fn files_json(img: &Image) -> Value {
    match entries(img) {
        Ok(es) => Value::Array(es.iter().map(entry_json).collect()),
        Err(e) => json!({ "error": e.to_string() }),
    }
}

fn to_json(img: &Image) -> Value {
    match img {
        Image::Mdv(m) => json!({
            "kind": "mdv",
            "name": m.name_text(),
            "random": m.random,
            "sectors": m.sectors.len(),
            "unformatted": m.unformatted,
            "bad_headers": m.bad_headers,
            "used": m.used_sectors(),
            "free": m.free_sectors(),
            "files": files_json(img),
        }),
        Image::Flp(f) => json!({
            "kind": match f.variant { Variant::Ql5a => "QL5A", Variant::Ql5b => "QL5B" },
            "name": f.name_text(),
            "random": f.random,
            "updates": f.updates,
            "sectors_per_track": f.per_track,
            "sectors_per_cylinder": f.per_cylinder,
            "cylinders": f.cylinders,
            "sectors_per_group": f.per_group,
            "total": f.total,
            "good": f.good,
            "free": f.free,
            "free_groups": f.groups.iter().filter(|g| **g == Group::Free).count(),
            "files": files_json(img),
        }),
        Image::Rom(r) => json!({
            "kind": "rom",
            "name": r.name,
            "init": r.init_at,
            "procedures": r.procs.iter().map(|p| json!({"name": p.name, "entry": p.entry})).collect::<Vec<_>>(),
            "functions": r.functions.iter().map(|p| json!({"name": p.name, "entry": p.entry})).collect::<Vec<_>>(),
        }),
        Image::System(s) => json!({
            "kind": "system",
            "len": s.len,
            "ssp": s.ssp,
            "pc": s.pc,
        }),
        Image::Job(j) => json!({ "kind": "job", "name": j.name }),
    }
}

fn print_text(img: &Image) {
    match img {
        Image::Mdv(m) => {
            println!("microdrive {:?}", m.name_text());
            println!(
                "sectors {} (unformatted {}, bad headers {}), used {}, free {}",
                m.sectors.len(),
                m.unformatted,
                m.bad_headers,
                m.used_sectors(),
                m.free_sectors()
            );
        }
        Image::Flp(f) => {
            println!(
                "{} floppy {:?}",
                match f.variant {
                    Variant::Ql5a => "QL5A",
                    Variant::Ql5b => "QL5B",
                },
                f.name_text()
            );
            println!(
                "{} cylinders, {} sectors per track, {} per group, {} of {} free",
                f.cylinders, f.per_track, f.per_group, f.free, f.good
            );
        }
        Image::Rom(r) => {
            println!("ROM {:?}", r.name);
            for p in &r.procs {
                println!("PROC {} {:#06x}", p.name, p.entry);
            }
            for p in &r.functions {
                println!("FN {} {:#06x}", p.name, p.entry);
            }
        }
        Image::System(s) => {
            println!(
                "system ROM {} bytes, SSP {:#x}, PC {:#x}",
                s.len, s.ssp, s.pc
            );
        }
        Image::Job(j) => println!("job {:?}", j.name),
    }
    if let Ok(es) = entries(img) {
        for e in es {
            println!("{}", entry_line(&e));
        }
    }
}
