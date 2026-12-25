//! `relift-c64img`: print what a Commodore 64 image holds: the program of a
//! PRG or P00, the files of a T64, the directory of a D64, the tracks of a
//! G64, the packets of a CRT or the pulses of a TAP.

use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_c64_formats::petscii::display;
use relift_c64_formats::{Image, Kind, gcr};
use relift_c64_tools::{input, print_json, run};
use serde_json::{Value, json};

/// Inspect Commodore 64 images.
#[derive(Parser, Debug)]
#[command(name = "relift-c64img", version)]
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
    },
    /// List the kind names.
    Kinds,
}

fn main() -> ExitCode {
    run::<Cli>("relift-c64img", |cli| match cli.command {
        Command::Info { file, json, kind } => {
            let kind = match kind {
                Some(k) => Some(Kind::from_name(&k).ok_or_else(|| format!("unknown kind {k:?}"))?),
                None => None,
            };
            let bytes = input(&file)?;
            let img = Image::parse(&bytes, kind).map_err(|e| format!("{}: {e}", file.display()))?;
            let v = to_json(&img).map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&v)
            } else {
                print_text(&v);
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

fn to_json(img: &Image) -> relift_c64_formats::Result<Value> {
    let mut v = match img {
        Image::Prg(p) => json!({
            "load": p.load,
            "len": p.data.len(),
            "sys": p.sys_address(),
        }),
        Image::P00(p) => json!({
            "name": display(&p.name),
            "record_len": p.record_len,
            "load": p.prg()?.load,
            "len": p.data.len().saturating_sub(2),
        }),
        Image::T64(t) => json!({
            "version": t.version,
            "description": display(&t.description),
            "files": t.entries.iter().map(|e| json!({
                "name": display(&e.name),
                "load": e.start,
                "len": e.data.len(),
                "fixed_len": e.fixed_len,
            })).collect::<Vec<_>>(),
        }),
        Image::Tap(t) => json!({
            "version": t.version,
            "machine": t.machine,
            "video": t.video,
            "clock": t.clock(),
            "pulses": t.pulses()?.len(),
            "seconds": (t.seconds()? * 1000.0).round() / 1000.0,
            "length_mismatch": t.length_mismatch,
        }),
        Image::D64(d) => {
            let dir = d.directory()?;
            json!({
                "tracks": d.geometry.tracks,
                "error_bytes": d.geometry.errors,
                "name": display(&d.name()),
                "id": display(&d.id()),
                "blocks_free": d.blocks_free(),
                "files": dir.iter().map(|e| json!({
                    "name": display(&e.name),
                    "type": e.file_type.name(),
                    "closed": e.closed,
                    "locked": e.locked,
                    "blocks": e.blocks,
                    "start": [e.start.0, e.start.1],
                })).collect::<Vec<_>>(),
            })
        }
        Image::G64(g) => json!({
            "version": g.version,
            "half_tracks": g.half_tracks,
            "max_track": g.max_track,
            "tracks": g.tracks.iter().map(|t| {
                let found = gcr::decode_track(&t.data);
                json!({
                    "half": t.half,
                    "len": t.data.len(),
                    "sectors": found.len(),
                    "bad": found.iter().filter(|f| !(f.header_ok && f.data_ok)).count(),
                })
            }).collect::<Vec<_>>(),
        }),
        Image::Crt(c) => json!({
            "version": [c.version.0, c.version.1],
            "hardware": c.hardware.0,
            "hardware_name": c.hardware.name(),
            "subtype": c.subtype,
            "mode": c.mode().name(),
            "name": display(&c.name),
            "banks": c.banks().len(),
            "rom_len": c.rom_len(),
            "chips": c.chips.iter().map(|p| json!({
                "kind": p.kind.name(),
                "bank": p.bank,
                "load": p.load,
                "len": p.data.len(),
            })).collect::<Vec<_>>(),
        }),
    };
    v["kind"] = json!(img.kind().name());
    Ok(v)
}

fn print_text(v: &Value) {
    let Some(map) = v.as_object() else {
        return;
    };
    println!("kind: {}", v["kind"].as_str().unwrap_or("?"));
    for (k, x) in map {
        if k == "kind" {
            continue;
        }
        match x {
            Value::Array(items) if items.iter().all(Value::is_object) => {
                println!("{k}: {}", items.len());
                for i in items {
                    let line: Vec<String> = i
                        .as_object()
                        .into_iter()
                        .flatten()
                        .map(|(a, b)| format!("{a}={}", plain(b)))
                        .collect();
                    println!("  {}", line.join(" "));
                }
            }
            _ => println!("{k}: {}", plain(x)),
        }
    }
}

fn plain(v: &Value) -> String {
    match v {
        Value::String(s) => s.clone(),
        Value::Null => "-".to_string(),
        other => other.to_string(),
    }
}
