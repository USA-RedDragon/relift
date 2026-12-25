//! `relift-a8img`: print what an Atari 8-bit image holds: the geometry,
//! boot header, VTOC and directory of an ATR or XFD disk, the tracks and
//! special sectors of an ATX disk, the segments and vectors of a binary
//! load file, the chunks, records and boot file of a CAS tape, or the type
//! and checksum of a CAR cartridge or raw ROM.

use std::path::{Path, PathBuf};
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_a8_formats::atr::BootHeader;
use relift_a8_formats::{Atx, Car, Cas, Disk, Image, Kind, Rom, Xex, dos2};
use relift_a8_tools::altirraos;
use relift_a8_tools::{input, print_json, run};
use serde_json::{Value, json};

/// Inspect Atari 8-bit disk, tape, program and cartridge images.
#[derive(Parser, Debug)]
#[command(name = "relift-a8img", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the kind and contents of an image.
    Info {
        /// The image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
        /// Read the image as this kind instead of guessing.
        #[arg(long)]
        kind: Option<String>,
        /// For a raw ROM, use this CAR type number.
        #[arg(long = "cart-type")]
        cart_type: Option<u32>,
    },
    /// List the kind names.
    Kinds,
    /// Check the vendored AltirraOS and Altirra BASIC sources: pinned
    /// digests, the all-permissive notice in every file, no extra file.
    CheckOs {
        /// The source tree (default: the vendored one).
        #[arg(long)]
        src: Option<PathBuf>,
    },
    /// Assemble AltirraOS (XL/XE and 400/800) and Altirra BASIC with MADS
    /// and print the image paths.
    BuildOs {
        /// The output folder (default: the user cache).
        #[arg(long)]
        out: Option<PathBuf>,
        /// The MADS executable (default: RELIFT_MADS, then `mads` on PATH).
        #[arg(long)]
        mads: Option<PathBuf>,
        /// The source tree (default: the vendored one).
        #[arg(long)]
        src: Option<PathBuf>,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-a8img", |cli| match cli.command {
        Command::Info {
            file,
            json,
            kind,
            cart_type,
        } => {
            let kind = match kind {
                Some(k) => Some(Kind::from_name(&k).ok_or_else(|| format!("unknown kind {k:?}"))?),
                None => None,
            };
            let bytes = input(&file)?;
            let ext = extension(&file);
            let err = |e: relift_a8_formats::Error| format!("{}: {e}", file.display());
            let (kind, img) = Image::parse(&bytes, kind, ext.as_deref()).map_err(err)?;
            let img = match (img, cart_type) {
                (Image::Rom(_), Some(t)) => Image::Rom(Rom::guess(&bytes, Some(t)).map_err(err)?),
                (img, _) => img,
            };
            let v = to_json(kind, &img);
            if json {
                print_json(&v)
            } else {
                print_text(&v, "");
                Ok(())
            }
        }
        Command::CheckOs { src } => {
            let src = src.unwrap_or_else(altirraos::vendored);
            let n = altirraos::check(&src)?;
            println!(
                "{n} AltirraOS {} source files match their digests and notices",
                altirraos::VERSION
            );
            Ok(())
        }
        Command::BuildOs {
            out,
            mads,
            src,
            json,
        } => {
            let src = src.unwrap_or_else(altirraos::vendored);
            let out = out.unwrap_or_else(altirraos::default_out);
            let built = altirraos::build(&src, &out, mads.as_deref())?;
            if json {
                let images: Vec<Value> = built
                    .iter()
                    .map(|b| {
                        json!({
                            "name": b.image.name,
                            "what": b.image.what,
                            "path": b.path.display().to_string(),
                            "bytes": b.image.size,
                            "sha256": b.sha256,
                        })
                    })
                    .collect();
                print_json(&json!({
                    "version": altirraos::VERSION,
                    "images": images,
                }))
            } else {
                for b in &built {
                    println!("{}  {}  {}", b.sha256, b.path.display(), b.image.what);
                }
                Ok(())
            }
        }
        Command::Kinds => {
            for k in Kind::ALL {
                println!("{}", k.name());
            }
            Ok(())
        }
    })
}

fn extension(p: &Path) -> Option<String> {
    p.extension().map(|e| e.to_string_lossy().into_owned())
}

fn hex(v: u16) -> String {
    format!("${v:04X}")
}

fn boot(b: Option<BootHeader>) -> Value {
    b.map_or(Value::Null, |b| {
        json!({
            "flags": b.flags,
            "sectors": b.sector_count(),
            "load": hex(b.load),
            "init": hex(b.init),
            "run": hex(b.run()),
        })
    })
}

fn to_json(kind: Kind, img: &Image) -> Value {
    let mut v = match img {
        Image::Disk(d) => disk(d),
        Image::Atx(a) => atx(a),
        Image::Xex(x) => xex(x),
        Image::Cas(c) => cas(c),
        Image::Car(c) => car(c),
        Image::Rom(r) => rom(r),
    };
    v["kind"] = json!(kind.name());
    v
}

fn disk(d: &Disk) -> Value {
    let mut v = json!({
        "sector_size": d.sector_size,
        "sectors": d.count,
        "density": d.density().name(),
        "boot_layout": format!("{:?}", d.layout),
        "write_protected": d.write_protected(),
        "trailing_bytes": d.trailing,
        "boot": boot(d.boot()),
    });
    if let Some(h) = &d.header {
        v["header"] = json!({
            "paragraphs": h.paragraphs,
            "flags": h.flags,
            "bad_sector": h.bad_sector,
        });
    }
    if let (Ok(t), Ok(dir)) = (dos2::vtoc(d), dos2::directory(d))
        && t.dos == 2
    {
        let files: Vec<Value> = dir
            .iter()
            .map(|e| {
                let read = dos2::read(d, e);
                json!({
                    "index": e.index,
                    "name": e.file_name(),
                    "flags": e.flags,
                    "in_use": e.in_use(),
                    "locked": e.locked(),
                    "sectors": e.sectors,
                    "start": e.start,
                    "bytes": read.as_ref().ok().map(|f| f.data.len()),
                    "error": read.err().map(|x| x.to_string()),
                })
            })
            .collect();
        v["dos2"] = json!({
            "total": t.total,
            "free": t.free,
            "free_in_map": t.free_in_map(),
            "free_high": t.free_high,
            "files": files,
        });
    }
    v
}

fn atx(a: &Atx) -> Value {
    let h = &a.header;
    let special: Vec<Value> = a
        .tracks
        .iter()
        .flat_map(|t| {
            t.sectors
                .iter()
                .filter(|s| s.status != 0 || s.weak_offset.is_some() || s.size_code.is_some())
                .map(move |s| {
                    json!({
                        "track": t.number,
                        "sector": s.number,
                        "status": s.status,
                        "position": s.position,
                        "weak_offset": s.weak_offset,
                        "size_code": s.size_code,
                    })
                })
        })
        .collect();
    let dups: Vec<Value> = a
        .duplicates()
        .into_iter()
        .map(|(t, s, c)| json!({"track": t, "sector": s, "copies": c}))
        .collect();
    json!({
        "version": h.version,
        "creator": h.creator,
        "creator_version": h.creator_version,
        "density": h.density_name(),
        "tracks": a.tracks.len(),
        "sectors": a.tracks.iter().map(|t| t.sectors.len()).sum::<usize>(),
        "special_sectors": special,
        "duplicates": dups,
        "other_records": a.other_records,
    })
}

fn xex(x: &Xex) -> Value {
    let segs: Vec<Value> = x
        .segments
        .iter()
        .map(|s| {
            json!({
                "start": hex(s.start),
                "end": hex(s.end),
                "bytes": s.data.len(),
                "marker": s.marker,
                "init": s.init.map(hex),
            })
        })
        .collect();
    json!({
        "segments": segs,
        "run": x.run.map(hex),
        "entry": hex(x.entry()),
        "truncated": x.truncated.map(|t| json!({
            "segment": t.segment,
            "declared": t.declared,
            "present": t.present,
        })),
        "trailing_bytes": x.trailing,
    })
}

fn cas(c: &Cas) -> Value {
    let chunks: Vec<Value> = c
        .chunks
        .iter()
        .map(|k| json!({"type": k.tag_text(), "aux": k.aux, "bytes": k.data.len()}))
        .collect();
    let recs = c.records();
    let boot_file = c.boot_file();
    json!({
        "description": c.description(),
        "chunks": chunks,
        "records": recs.len(),
        "bad_checksums": recs.iter().filter(|r| !r.checksum_ok).count(),
        "boot": boot_file.as_ref().ok().map(|b| json!({
            "header": boot(Some(b.header)),
            "bytes": b.data.len(),
            "records": b.records,
        })),
        "boot_error": boot_file.err().map(|e| e.to_string()),
    })
}

fn car(c: &Car) -> Value {
    let t = c.cart_type();
    json!({
        "type": c.kind,
        "type_name": t.map(|t| t.name),
        "machine": t.map(|t| t.machine.name()),
        "type_kib": t.map(|t| t.kib),
        "bytes": c.data.len(),
        "size_ok": c.size_ok(),
        "checksum": format!("{:#010x}", c.stored),
        "checksum_ok": c.checksum_ok(),
        "verify": c.verify().err().map_or_else(|| "ok".to_string(), |e| e.to_string()),
    })
}

fn rom(r: &Rom) -> Value {
    json!({
        "bytes": r.len,
        "type": r.chosen.map(|t| t.id),
        "type_name": r.chosen.map(|t| t.name),
        "candidates": r.candidates.iter().map(|t| t.id).collect::<Vec<_>>(),
        "ambiguous": r.ambiguous,
        "source": r.source.name(),
        "reasons": r.reasons,
    })
}

fn scalar(v: &Value) -> String {
    match v {
        Value::String(s) => s.clone(),
        Value::Null => "-".into(),
        x => x.to_string(),
    }
}

fn print_text(v: &Value, indent: &str) {
    let Value::Object(m) = v else {
        println!("{indent}{}", scalar(v));
        return;
    };
    for (k, x) in m {
        match x {
            Value::Object(_) => {
                println!("{indent}{k}:");
                print_text(x, &format!("{indent}  "));
            }
            Value::Array(a) if a.iter().any(Value::is_object) => {
                println!("{indent}{k}: {}", a.len());
                for e in a {
                    let line: Vec<String> = e
                        .as_object()
                        .map(|o| {
                            o.iter()
                                .map(|(k, x)| format!("{k}={}", scalar(x)))
                                .collect()
                        })
                        .unwrap_or_default();
                    println!("{indent}  {}", line.join(" "));
                }
            }
            Value::Array(a) => {
                let items: Vec<String> = a.iter().map(scalar).collect();
                println!("{indent}{k}: {}", items.join(", "));
            }
            x => println!("{indent}{k}: {}", scalar(x)),
        }
    }
}
