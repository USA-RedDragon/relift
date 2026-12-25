//! `relift-bbcimg`: describe BBC Micro disc (SSD, DSD), tape (UEF) and
//! sideways ROM images, list their files and extract one.

use std::path::{Path, PathBuf};
use std::process::ExitCode;

use clap::{Parser, Subcommand, ValueEnum};
use relift_bbc_formats::{Catalogue, Disc, Entry, RomHeader, Sides, TapeFile, Uef};
use relift_bbc_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect BBC Micro disc, tape and sideways ROM images.
#[derive(Parser, Debug)]
#[command(name = "relift-bbcimg", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, ValueEnum)]
enum Kind {
    Ssd,
    Dsd,
    Uef,
    Rom,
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
    /// List the files of a disc or tape image, one per line.
    Cat {
        /// The image, or - for stdin.
        file: PathBuf,
        /// The image kind, instead of the one the extension and bytes give.
        #[arg(long, value_enum)]
        kind: Option<Kind>,
    },
    /// Write one file of a disc or tape image to `out`.
    Extract {
        /// The image, or - for stdin.
        file: PathBuf,
        /// The file: `D.NAME` (or `NAME` in `$`) on a disc, the name on a tape.
        name: String,
        /// Where to write it.
        out: PathBuf,
        /// The disc side.
        #[arg(long, default_value_t = 0)]
        side: u8,
        /// The image kind, instead of the one the extension and bytes give.
        #[arg(long, value_enum)]
        kind: Option<Kind>,
    },
}

enum Image {
    Disc(Disc),
    Tape(Uef),
    Rom(RomHeader),
}

fn open(path: &Path, kind: Option<Kind>) -> Result<Image, BoxError> {
    let bytes = input(path)?;
    let ext = path
        .extension()
        .and_then(|e| e.to_str())
        .map(str::to_ascii_lowercase);
    let kind = kind.or(match ext.as_deref() {
        Some("ssd") => Some(Kind::Ssd),
        Some("dsd") => Some(Kind::Dsd),
        Some("uef") => Some(Kind::Uef),
        Some("rom") => Some(Kind::Rom),
        _ => None,
    });
    let kind = kind.unwrap_or(
        if bytes.starts_with(b"UEF File!") || bytes.starts_with(&[0x1F, 0x8B]) {
            Kind::Uef
        } else {
            Kind::Ssd
        },
    );
    let at = |e: relift_bbc_formats::Error| format!("{}: {e}", path.display());
    Ok(match kind {
        Kind::Uef => Image::Tape(Uef::parse(&bytes).map_err(at)?),
        Kind::Rom => Image::Rom(RomHeader::parse(&bytes).map_err(at)?),
        Kind::Ssd | Kind::Dsd => {
            let sides = if ext.is_some() || kind == Kind::Dsd {
                Some(if kind == Kind::Dsd {
                    Sides::Double
                } else {
                    Sides::Single
                })
            } else {
                None
            };
            Image::Disc(Disc::parse(&bytes, sides).map_err(at)?)
        }
    })
}

fn main() -> ExitCode {
    run::<Cli>("relift-bbcimg", |cli| match cli.command {
        Command::Info { file, json, kind } => {
            let img = open(&file, kind)?;
            if json {
                print_json(&to_json(&img)?)
            } else {
                print_text(&img)
            }
        }
        Command::Cat { file, kind } => {
            match open(&file, kind)? {
                Image::Disc(d) => {
                    for s in 0..d.side_count() {
                        if let Ok(c) = &d.catalogues[usize::from(s)] {
                            for e in &c.entries {
                                println!("{s} {}", entry_line(e));
                            }
                        }
                    }
                }
                Image::Tape(u) => {
                    for f in u.files()? {
                        println!("{}", tape_line(&f));
                    }
                }
                Image::Rom(_) => return Err("a sideways ROM has no files".into()),
            }
            Ok(())
        }
        Command::Extract {
            file,
            name,
            out,
            side,
            kind,
        } => {
            let data = match open(&file, kind)? {
                Image::Disc(d) => {
                    let bytes = d.side(side)?;
                    let cat = d.catalogues[usize::from(side)]
                        .as_ref()
                        .map_err(|e| format!("side {side}: {e}"))?;
                    let e = cat
                        .find(&name)
                        .ok_or_else(|| format!("no file {name} on side {side}"))?;
                    e.data(bytes)
                        .ok_or_else(|| format!("{} is past the image's end", e.full_name()))?
                        .to_vec()
                }
                Image::Tape(u) => {
                    u.files()?
                        .into_iter()
                        .find(|f| f.name.eq_ignore_ascii_case(&name))
                        .ok_or_else(|| format!("no file {name} on the tape"))?
                        .data
                }
                Image::Rom(_) => return Err("a sideways ROM has no files".into()),
            };
            relift_cache::write_if_changed(&out, &data)
                .map_err(|e| format!("{}: {e}", out.display()))?;
            Ok(())
        }
    })
}

fn entry_line(e: &Entry) -> String {
    format!(
        "{:<9} {:06X} {:06X} {:06X} {:03X}{}",
        e.full_name(),
        e.load,
        e.exec,
        e.length,
        e.start,
        if e.locked { " L" } else { "" }
    )
}

fn tape_line(f: &TapeFile) -> String {
    format!(
        "{:<10} {:08X} {:08X} {:06X} {}{}{}",
        f.name,
        f.load,
        f.exec,
        f.data.len(),
        f.blocks,
        if f.complete { "" } else { " incomplete" },
        if f.crc_ok { "" } else { " crc-error" }
    )
}

fn catalogue_json(c: &Catalogue) -> Value {
    json!({
        "title": c.title,
        "cycle": c.cycle,
        "boot": c.boot.name(),
        "sectors": c.sectors,
        "watford": c.watford,
        "files": c.entries.iter().map(|e| json!({
            "name": e.full_name(),
            "locked": e.locked,
            "load": e.load,
            "exec": e.exec,
            "length": e.length,
            "start": e.start,
        })).collect::<Vec<_>>(),
    })
}

fn to_json(img: &Image) -> Result<Value, BoxError> {
    Ok(match img {
        Image::Disc(d) => json!({
            "kind": d.sides.name(),
            "len": d.len,
            "tracks": d.tracks,
            "ambiguous": d.ambiguous,
            "sides": d.catalogues.iter().map(|c| match c {
                Ok(c) => catalogue_json(c),
                Err(e) => json!({ "error": e.to_string() }),
            }).collect::<Vec<_>>(),
        }),
        Image::Tape(u) => json!({
            "kind": "uef",
            "gzip": u.gzip,
            "version": format!("{}.{}", u.version.0, u.version.1),
            "machine": u.machine().map(|m| m.name()),
            "origin": u.text(0x0000),
            "chunks": u.chunks.len(),
            "uninterpreted": u.uninterpreted_data(),
            "files": u.files()?.iter().map(|f| json!({
                "name": f.name,
                "load": f.load,
                "exec": f.exec,
                "length": f.data.len(),
                "blocks": f.blocks,
                "complete": f.complete,
                "crc_ok": f.crc_ok,
                "locked": f.locked,
            })).collect::<Vec<_>>(),
        }),
        Image::Rom(h) => json!({
            "kind": "rom",
            "len": h.len,
            "type": h.rom_type,
            "cpu": h.cpu.name(),
            "service": h.service_entry,
            "language": h.language_entry,
            "relocation": h.relocation,
            "version": h.version,
            "title": h.title,
            "version_string": h.version_string,
            "copyright": h.copyright,
        }),
    })
}

fn print_text(img: &Image) -> Result<(), BoxError> {
    match img {
        Image::Disc(d) => {
            println!(
                "kind: {}{} ({} bytes, {} tracks)",
                d.sides.name(),
                if d.ambiguous { ", ambiguous" } else { "" },
                d.len,
                d.tracks
            );
            for (s, c) in d.catalogues.iter().enumerate() {
                match c {
                    Ok(c) => {
                        println!(
                            "side {s}: {:?}, boot {}, {} sectors, {} files{}",
                            c.title,
                            c.boot.name(),
                            c.sectors,
                            c.entries.len(),
                            if c.watford { ", watford" } else { "" }
                        );
                        for e in &c.entries {
                            println!("  {}", entry_line(e));
                        }
                    }
                    Err(e) => println!("side {s}: {e}"),
                }
            }
        }
        Image::Tape(u) => {
            println!(
                "kind: uef {}.{}{}, {} chunks",
                u.version.0,
                u.version.1,
                if u.gzip { " (gzip)" } else { "" },
                u.chunks.len()
            );
            if let Some(m) = u.machine() {
                println!("machine: {}", m.name());
            }
            for f in u.files()? {
                println!("  {}", tape_line(&f));
            }
        }
        Image::Rom(h) => {
            println!("kind: sideways rom ({} bytes)", h.len);
            println!("title: {:?} version {}", h.title, h.version);
            println!("cpu: {}", h.cpu.name());
            if let Some(a) = h.language_entry {
                println!("language: ${a:04X}");
            }
            if let Some(a) = h.service_entry {
                println!("service: ${a:04X}");
            }
            println!("copyright: {:?}", h.copyright);
        }
    }
    Ok(())
}
