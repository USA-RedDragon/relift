//! `relift-diskimg`: print the format, geometry and sectors of a floppy or
//! hard disk image, or check that it writes back to the same bytes.

use std::path::{Path, PathBuf};
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_diskimg::{Image, Tracks, load_image};
use serde_json::{Value, json};

#[derive(Parser, Debug)]
#[command(name = "relift-diskimg", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the format and geometry.
    Info {
        /// The image file.
        file: PathBuf,
        /// Extension that decides between formats; defaults to the file's.
        #[arg(long)]
        ext: Option<String>,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// List the sectors of a floppy image with their IDs and flags.
    Sectors {
        /// The image file.
        file: PathBuf,
        /// Extension that decides between formats; defaults to the file's.
        #[arg(long)]
        ext: Option<String>,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// Check that the image writes back to the bytes it was read from.
    Roundtrip {
        /// The image file.
        file: PathBuf,
        /// Extension that decides between formats; defaults to the file's.
        #[arg(long)]
        ext: Option<String>,
    },
    /// Write a floppy image as the runtime's RLFLOPPY track file to
    /// standard output.
    Tracks {
        /// The image file.
        file: PathBuf,
        /// Extension that decides between formats; defaults to the file's.
        #[arg(long)]
        ext: Option<String>,
    },
}

type BoxError = Box<dyn std::error::Error + Send + Sync>;

fn load(file: &Path, ext: Option<&str>) -> Result<(Vec<u8>, Image), BoxError> {
    let data = std::fs::read(file).map_err(|e| format!("{}: {e}", file.display()))?;
    let own = file.extension().and_then(|e| e.to_str());
    let image = load_image(&data, ext.or(own)).map_err(|e| format!("{}: {e}", file.display()))?;
    Ok((data, image))
}

fn info(image: &Image, size: usize) -> Value {
    match image {
        Image::Floppy(image) => {
            let disk = image.disk();
            let geometry = image.physical_geometry().map(|g| {
                json!({
                    "cylinders": g.cylinders,
                    "heads": g.heads,
                    "sectors_per_track": g.sectors_per_track,
                    "sector_size": g.sector_size,
                })
            });
            json!({
                "kind": "floppy",
                "format": image.format_name(),
                "bytes": size,
                "name": disk.name,
                "write_protected": disk.write_protected,
                "media": format!("{:?}", disk.media_type),
                "track_slots": disk.track_slot_count(),
                "geometry": geometry,
            })
        }
        Image::Hdd(image) => json!({
            "kind": "hdd",
            "format": image.format_name(),
            "bytes": size,
            "geometry": {
                "cylinders": image.geometry.cylinders,
                "heads": image.geometry.heads,
                "sectors_per_track": image.geometry.sectors_per_track,
                "sector_size": image.geometry.sector_size,
            },
            "sectors": image.geometry.total_sectors(),
        }),
    }
}

fn sectors(image: &Image) -> Result<Vec<Value>, BoxError> {
    let Image::Floppy(image) = image else {
        return Err("a hard disk image has no sector IDs; use info".into());
    };
    let disk = image.disk();
    let mut out = Vec::new();
    for track in 0..disk.track_slot_count() {
        for (slot, sector) in disk.track_sectors(track).iter().enumerate() {
            out.push(json!({
                "track": track,
                "slot": slot,
                "c": sector.cylinder,
                "h": sector.head,
                "r": sector.record,
                "n": sector.size_code,
                "mfm": sector.recorded_in_mfm(),
                "deleted": sector.has_deleted_mark(),
                "status": sector.status,
                "bytes": sector.data.len(),
            }));
        }
    }
    Ok(out)
}

fn print_json(value: &Value) -> Result<(), BoxError> {
    println!("{}", serde_json::to_string_pretty(value)?);
    Ok(())
}

fn run(cli: Cli) -> Result<ExitCode, BoxError> {
    match cli.command {
        Command::Info { file, ext, json } => {
            let (data, image) = load(&file, ext.as_deref())?;
            let value = info(&image, data.len());
            if json {
                print_json(&value)?;
            } else if let Value::Object(map) = &value {
                for (key, value) in map {
                    println!("{key}: {value}");
                }
            }
        }
        Command::Sectors { file, ext, json } => {
            let (_, image) = load(&file, ext.as_deref())?;
            let list = sectors(&image)?;
            if json {
                print_json(&Value::Array(list))?;
            } else {
                for s in &list {
                    println!(
                        "track {} slot {} C={} H={} R={} N={} mfm={} deleted={} status={:#04x} bytes={}",
                        s["track"],
                        s["slot"],
                        s["c"],
                        s["h"],
                        s["r"],
                        s["n"],
                        s["mfm"],
                        s["deleted"],
                        s["status"].as_u64().unwrap_or(0),
                        s["bytes"]
                    );
                }
            }
        }
        Command::Roundtrip { file, ext } => {
            let (data, image) = load(&file, ext.as_deref())?;
            let bytes = image.to_bytes();
            if bytes == data {
                println!("identical: {} bytes", data.len());
            } else {
                println!(
                    "differs: read {} bytes, wrote {} bytes",
                    data.len(),
                    bytes.len()
                );
                return Ok(ExitCode::FAILURE);
            }
        }
        Command::Tracks { file, ext } => write_tracks(&file, ext.as_deref())?,
    }
    Ok(ExitCode::SUCCESS)
}

fn write_tracks(file: &Path, ext: Option<&str>) -> Result<(), BoxError> {
    use std::io::Write;
    let (_, image) = load(file, ext)?;
    let Image::Floppy(image) = image else {
        return Err("a hard disk image has no floppy tracks".into());
    };
    let tracks = Tracks::from_floppy(&image).map_err(|e| format!("{}: {e}", file.display()))?;
    let bytes = tracks.to_bytes()?;
    std::io::stdout().lock().write_all(&bytes)?;
    eprintln!(
        "{} cylinders x {} heads at {} rpm, {} bytes",
        tracks.cylinders,
        tracks.heads,
        tracks.rpm,
        bytes.len()
    );
    Ok(())
}

fn main() -> ExitCode {
    match run(Cli::parse()) {
        Ok(code) => code,
        Err(e) => {
            eprintln!("relift-diskimg: {e}");
            ExitCode::FAILURE
        }
    }
}
