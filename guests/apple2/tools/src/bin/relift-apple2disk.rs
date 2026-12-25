//! `relift-apple2disk`: describe an Apple II disk image (container, sector
//! order, tracks, catalog) or check a user-supplied ROM image.

use std::path::{Path, PathBuf};
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_apple2_formats::dos33::DosCatalog;
use relift_apple2_formats::prodos::ProCatalog;
use relift_apple2_formats::track::DataError;
use relift_apple2_formats::{Catalog, Image, Order, RomInfo, rom};
use relift_apple2_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect Apple II disk and ROM images.
#[derive(Parser, Debug)]
#[command(name = "relift-apple2disk", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the container, sector order, tracks and WOZ details of an image.
    Info {
        /// The disk image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
        /// Read the sectors in this order (`dos` or `prodos`).
        #[arg(long)]
        order: Option<String>,
    },
    /// List the files of the DOS 3.3 or ProDOS volume.
    Catalog {
        /// The disk image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
        /// Read the sectors in this order (`dos` or `prodos`).
        #[arg(long)]
        order: Option<String>,
    },
    /// Report each quarter track: bits, sectors found and checksum errors.
    Tracks {
        /// The disk image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
        /// Read the sectors in this order (`dos` or `prodos`).
        #[arg(long)]
        order: Option<String>,
    },
    /// Classify a ROM image by size and reset vector.
    Rom {
        /// The ROM image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-apple2disk", |cli| match cli.command {
        Command::Info { file, json, order } => {
            let img = open(&file, order.as_deref())?;
            if json {
                print_json(&info_json(&img))
            } else {
                info_text(&img);
                Ok(())
            }
        }
        Command::Catalog { file, json, order } => {
            let img = open(&file, order.as_deref())?;
            let cat = img
                .catalog()
                .map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&catalog_json(&cat))
            } else {
                catalog_text(&cat);
                Ok(())
            }
        }
        Command::Tracks { file, json, order } => {
            let img = open(&file, order.as_deref())?;
            if json {
                print_json(&tracks_json(&img))
            } else {
                tracks_text(&img);
                Ok(())
            }
        }
        Command::Rom { file, json } => {
            let bytes = input(&file)?;
            let info = rom::check(&bytes).map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&rom_json(&info))
            } else {
                rom_text(&info);
                Ok(())
            }
        }
    })
}

fn open(file: &Path, order: Option<&str>) -> Result<Image, BoxError> {
    let bytes = input(file)?;
    let forced = order.map(Order::parse).transpose()?;
    let ext = file.extension().and_then(|e| e.to_str());
    Image::parse(&bytes, ext, forced).map_err(|e| format!("{}: {e}", file.display()).into())
}

fn info_json(img: &Image) -> Value {
    let order = img.order.as_ref().map(|o| {
        json!({
            "order": o.order.name(),
            "source": o.source,
            "ambiguous": o.ambiguous,
            "dos_score": o.dos_score,
            "prodos_score": o.prodos_score,
            "reasons": o.reasons,
        })
    });
    let quarter: Vec<usize> = img.disk.mapped().map(|(q, _)| q).collect();
    let woz = img.woz.as_ref().map(|w| {
        let i = &w.info;
        json!({
            "container_version": w.container,
            "info_version": i.version,
            "crc": match w.crc {
                relift_apple2_formats::woz::CrcStatus::Ok => "ok".to_string(),
                relift_apple2_formats::woz::CrcStatus::Unset => "unset".to_string(),
                relift_apple2_formats::woz::CrcStatus::Mismatch { stored, computed } =>
                    format!("mismatch: header {stored:08X}, file {computed:08X}"),
            },
            "media": format!("{:?}", i.media),
            "write_protected": i.write_protected,
            "synchronized": i.synchronized,
            "cleaned": i.cleaned,
            "creator": i.creator,
            "sides": i.sides,
            "boot_sector_format": i.boot_sector_format,
            "optimal_bit_timing": i.optimal_bit_timing,
            "compatible_hardware": i.hardware_names(),
            "compatible_hardware_bits": i.compatible_hardware,
            "required_ram_kib": i.required_ram,
            "largest_track_blocks": i.largest_track,
            "flux": w.flux_map.is_some(),
            "tmap_mapped": w.tmap.iter().filter(|&&m| m != 0xFF).count(),
            "tracks": w.tracks.len(),
            "chunks": w.chunks.iter().map(|c| json!({"id": c.id, "size": c.size})).collect::<Vec<_>>(),
            "skipped_chunks": w.skipped_chunks(),
            "meta": w.meta.iter().map(|(k, v)| json!({"key": k, "value": v})).collect::<Vec<_>>(),
        })
    });
    let twoimg = img.twoimg.as_ref().map(|h| {
        json!({
            "creator": h.creator,
            "version": h.version,
            "format": h.format.name(),
            "locked": h.locked,
            "dos_volume": h.dos_volume,
            "blocks": h.blocks,
            "data_offset": h.data_offset,
            "data_len": h.data_len,
            "comment": h.comment,
        })
    });
    json!({
        "container": img.container.name(),
        "sectors_per_track": img.sectors.as_ref().map(|s| s.per_track),
        "order": order,
        "quarter_tracks": quarter.len(),
        "tracks": img.disk.tracks.len(),
        "woz": woz,
        "twoimg": twoimg,
        "warnings": img.warnings,
    })
}

fn info_text(img: &Image) {
    println!("container: {}", img.container.name());
    if let Some(s) = &img.sectors {
        println!("sectors per track: {}", s.per_track);
    }
    if let Some(o) = &img.order {
        println!("order: {} ({})", o.order.name(), o.source);
        println!("ambiguous: {}", if o.ambiguous { "yes" } else { "no" });
        for r in &o.reasons {
            println!("reason: {r}");
        }
    }
    println!(
        "tracks: {} ({} quarter-track positions)",
        img.disk.tracks.len(),
        img.disk.mapped().count()
    );
    if let Some(h) = &img.twoimg {
        println!(
            "2IMG: creator {}, version {}, format {}, locked {}, {} bytes at {}",
            h.creator,
            h.version,
            h.format.name(),
            h.locked,
            h.data_len,
            h.data_offset
        );
        if let Some(v) = h.dos_volume {
            println!("2IMG DOS volume: {v}");
        }
        if let Some(c) = &h.comment {
            println!("2IMG comment: {c}");
        }
    }
    if let Some(w) = &img.woz {
        let i = &w.info;
        println!("WOZ: container {}, INFO version {}", w.container, i.version);
        println!("crc: {:?}", w.crc);
        println!("media: {:?}", i.media);
        println!("write protected: {}", i.write_protected);
        println!("synchronized: {}, cleaned: {}", i.synchronized, i.cleaned);
        println!("creator: {}", i.creator);
        println!(
            "sides: {}, boot sector format: {}, bit timing: {} x 125 ns",
            i.sides, i.boot_sector_format, i.optimal_bit_timing
        );
        println!("hardware: {}", i.hardware_names().join(", "));
        println!(
            "required RAM: {} KiB, largest track: {} blocks",
            i.required_ram, i.largest_track
        );
        for (k, v) in &w.meta {
            println!("meta {k}: {v}");
        }
        let skipped = w.skipped_chunks();
        if !skipped.is_empty() {
            println!("other chunks: {}", skipped.join(", "));
        }
    }
    for w in &img.warnings {
        println!("warning: {w}");
    }
}

fn dos_json(c: &DosCatalog) -> Value {
    json!({
        "kind": "dos33",
        "volume": c.volume,
        "release": c.release,
        "tracks": c.tracks,
        "sectors_per_track": c.sectors_per_track,
        "free_sectors": c.free_sectors,
        "catalog_sectors": c.catalog_sectors,
        "entries": c.entries.iter().map(|e| json!({
            "name": e.name,
            "type": e.kind.to_string(),
            "locked": e.locked,
            "sectors": e.sectors,
        })).collect::<Vec<_>>(),
    })
}

fn pro_json(c: &ProCatalog) -> Value {
    json!({
        "kind": "prodos",
        "name": c.name,
        "total_blocks": c.total_blocks,
        "file_count": c.file_count,
        "entries": c.entries.iter().map(|e| json!({
            "path": e.path,
            "storage_type": e.storage,
            "file_type": e.file_type,
            "blocks": e.blocks,
            "eof": e.eof,
            "directory": e.is_dir,
        })).collect::<Vec<_>>(),
    })
}

fn catalog_json(c: &Catalog) -> Value {
    match c {
        Catalog::Dos(d) => dos_json(d),
        Catalog::Prodos(p) => pro_json(p),
    }
}

fn catalog_text(c: &Catalog) {
    match c {
        Catalog::Dos(d) => {
            println!("DOS 3.3 volume {}", d.volume);
            println!("free sectors: {}", d.free_sectors);
            for e in &d.entries {
                println!(
                    "{}{} {:03} {}",
                    if e.locked { '*' } else { ' ' },
                    e.kind,
                    e.sectors,
                    e.name
                );
            }
        }
        Catalog::Prodos(p) => {
            println!("ProDOS volume /{} ({} blocks)", p.name, p.total_blocks);
            for e in &p.entries {
                println!(
                    "${:02X} {:>5} blocks {:>8} bytes {}{}",
                    e.file_type,
                    e.blocks,
                    e.eof,
                    e.path,
                    if e.is_dir { "/" } else { "" }
                );
            }
        }
    }
}

fn tracks_json(img: &Image) -> Value {
    let lines: Vec<Value> = img
        .track_report()
        .iter()
        .map(|l| {
            json!({
                "quarter_track": l.quarter,
                "bits": l.scan.bit_count,
                "sectors": l.scan.sectors.len(),
                "sector_numbers": l.scan.sectors.iter().map(|s| s.sector).collect::<Vec<_>>(),
                "five_and_three": l.scan.sectors.iter().any(|s| s.five_and_three),
                "address_errors": l.scan.address_errors,
                "data_errors": l.scan.data_errors(),
                "checksum_errors": l.scan.checksum_errors(),
                "missing_data": l.scan.sectors.iter()
                    .filter(|s| s.data == Err(DataError::NoData)).count(),
            })
        })
        .collect();
    json!({ "container": img.container.name(), "tracks": lines })
}

fn tracks_text(img: &Image) {
    println!("quarter  bits   sectors  checksum-errors");
    for l in img.track_report() {
        println!(
            "{:>7}  {:>6}  {:>7}  {:>15}",
            l.quarter,
            l.scan.bit_count,
            l.scan.sectors.len(),
            l.scan.checksum_errors()
        );
    }
}

fn rom_json(r: &RomInfo) -> Value {
    json!({
        "len": r.len,
        "kind": r.kind.name(),
        "reset": r.reset,
        "reset_ok": r.reset_ok,
        "models": r.models.iter().map(|m| m.name()).collect::<Vec<_>>(),
        "reasons": r.reasons,
    })
}

fn rom_text(r: &RomInfo) {
    println!("size: {} bytes", r.len);
    println!("kind: {}", r.kind.name());
    if let Some(v) = r.reset {
        println!("reset: ${v:04X}");
    }
    let names: Vec<&str> = r.models.iter().map(|m| m.name()).collect();
    println!(
        "models: {}",
        if names.is_empty() {
            "none".to_string()
        } else {
            names.join(", ")
        }
    );
    for x in &r.reasons {
        println!("reason: {x}");
    }
}
