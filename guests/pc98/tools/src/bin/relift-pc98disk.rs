//! `relift-pc98disk`: print a PC-98 disk image's format, geometry, boot
//! sector, partitions and BPB, list and extract files of its FAT volume, and
//! show MZ, COM and font ROM headers.

use std::io::Write;
use std::path::{Path, PathBuf};

use clap::{Parser, Subcommand};
use relift_diskimg::Image;
use relift_pc98_formats::boot::Bpb;
use relift_pc98_formats::disk::floppy_class;
use relift_pc98_formats::exe::{MzHeader, Program};
use relift_pc98_formats::font::{self, FontInfo};
use relift_pc98_formats::{DirEntry, Disk, Fat, Partition, PartitionTable};
use relift_pc98_tools::{BoxError, extension, input, print_json, run};
use serde_json::{Value, json};

/// Inspect PC-98 disk images, programs and font files.
#[derive(Parser, Debug)]
#[command(name = "relift-pc98disk", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the image format, geometry, boot sector, partitions and BPB.
    Info {
        /// The image, or - for stdin.
        file: PathBuf,
        /// The format extension when the file name has none, such as hdi.
        #[arg(long)]
        ext: Option<String>,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// List a directory of the FAT volume.
    Ls {
        /// The image, or - for stdin.
        file: PathBuf,
        /// The directory, `/` by default.
        #[arg(default_value = "/")]
        path: String,
        /// The partition of a hard disk, the first FAT one by default.
        #[arg(long)]
        partition: Option<usize>,
        /// The format extension when the file name has none.
        #[arg(long)]
        ext: Option<String>,
        /// List every directory below the path too.
        #[arg(short, long)]
        recursive: bool,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// Write a file of the FAT volume to stdout.
    Cat {
        /// The image, or - for stdin.
        file: PathBuf,
        /// The file.
        path: String,
        /// The partition of a hard disk.
        #[arg(long)]
        partition: Option<usize>,
        /// The format extension when the file name has none.
        #[arg(long)]
        ext: Option<String>,
    },
    /// Print the header of an MZ executable or a COM file.
    Exe {
        /// The program, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// Check a user supplied font file and print its layout and regions.
    Font {
        /// The font file, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> std::process::ExitCode {
    run("relift-pc98disk", |cli: Cli| match cli.command {
        Command::Info { file, ext, json } => info(&file, ext.as_deref(), json),
        Command::Ls {
            file,
            path,
            partition,
            ext,
            recursive,
            json,
        } => ls(&file, &path, partition, ext.as_deref(), recursive, json),
        Command::Cat {
            file,
            path,
            partition,
            ext,
        } => cat(&file, &path, partition, ext.as_deref()),
        Command::Exe { file, json } => exe(&file, json),
        Command::Font { file, json } => font_cmd(&file, json),
    })
}

fn load(file: &Path, ext: Option<&str>) -> Result<Disk, BoxError> {
    let bytes = input(file)?;
    let ext = ext.map(str::to_owned).or_else(|| extension(file));
    Ok(Disk::load(&bytes, ext.as_deref())?)
}

fn bpb_json(b: &Bpb) -> Value {
    json!({
        "bytes_per_sector": b.bytes_per_sector,
        "sectors_per_cluster": b.sectors_per_cluster,
        "reserved_sectors": b.reserved_sectors,
        "fats": b.fats,
        "root_entries": b.root_entries,
        "total_sectors": b.total_sectors,
        "media": format!("0x{:02X}", b.media),
        "sectors_per_fat": b.sectors_per_fat,
        "sectors_per_track": b.sectors_per_track,
        "heads": b.heads,
        "hidden_sectors": b.hidden_sectors,
    })
}

fn partition_json(p: &Partition, disk: &Disk) -> Value {
    let span = disk
        .hdd_geometry()
        .and_then(|g| p.span(&g).ok())
        .map(|(a, b)| json!({"first_lba": a, "last_lba": b}));
    json!({
        "index": p.index,
        "name": p.name,
        "mid": format!("0x{:02X}", p.mid),
        "sid": format!("0x{:02X}", p.sid),
        "bootable": p.bootable(),
        "active": p.active(),
        "system_id": p.system_id(),
        "system": p.system(),
        "start": {"cylinder": p.start.cylinder, "head": p.start.head, "sector": p.start.sector},
        "end": {"cylinder": p.end.cylinder, "head": p.end.head, "sector": p.end.sector},
        "ipl": {"cylinder": p.ipl.cylinder, "head": p.ipl.head, "sector": p.ipl.sector},
        "span": span,
    })
}

fn volume_json(fat: &Fat<'_>) -> Value {
    json!({
        "kind": fat.kind().name(),
        "clusters": fat.clusters(),
        "bpb_from_geometry": fat.used_fallback(),
        "label": fat.volume_label().ok().flatten(),
        "bpb": bpb_json(fat.bpb()),
    })
}

fn info_value(disk: &Disk) -> Result<Value, BoxError> {
    let mut v = serde_json::Map::new();
    v.insert("format".into(), json!(disk.format_name()));
    match disk.image() {
        Image::Floppy(_) => {
            v.insert("kind".into(), json!("floppy"));
            if let Some(g) = disk.floppy_geometry() {
                v.insert(
                    "geometry".into(),
                    json!({
                        "cylinders": g.cylinders,
                        "heads": g.heads,
                        "sectors_per_track": g.sectors_per_track,
                        "sector_size": g.sector_size,
                        "class": floppy_class(&g),
                    }),
                );
            }
        }
        Image::Hdd(h) => {
            v.insert("kind".into(), json!("hard disk"));
            v.insert(
                "geometry".into(),
                json!({
                    "cylinders": h.geometry.cylinders,
                    "heads": h.geometry.heads,
                    "sectors_per_track": h.geometry.sectors_per_track,
                    "sector_size": h.geometry.sector_size,
                    "bytes": h.geometry.total_bytes(),
                }),
            );
        }
    }
    match disk.boot_sector() {
        Ok(b) => {
            v.insert(
                "boot".into(),
                json!({
                    "ipl1": b.ipl1,
                    "signature_55aa": b.signature_55aa,
                    "oem": b.oem,
                    "jump": b.jump.iter().map(|x| format!("{x:02X}")).collect::<Vec<_>>().join(" "),
                    "has_bpb": b.bpb.is_some(),
                }),
            );
        }
        Err(e) => {
            v.insert("boot_error".into(), json!(e.to_string()));
        }
    }
    let src = disk.source()?;
    if let Image::Hdd(_) = disk.image() {
        match disk.partitions() {
            Ok(PartitionTable { partitions }) => {
                let mut list = Vec::new();
                for p in &partitions {
                    let mut pj = partition_json(p, disk);
                    match disk.open_volume(&src, Some(p.index)) {
                        Ok(f) => pj["volume"] = volume_json(&f),
                        Err(e) => pj["volume_error"] = json!(e.to_string()),
                    }
                    list.push(pj);
                }
                v.insert("partitions".into(), Value::Array(list));
            }
            Err(e) => {
                v.insert("partitions_error".into(), json!(e.to_string()));
            }
        }
    } else {
        match disk.open_volume(&src, None) {
            Ok(f) => {
                v.insert("volume".into(), volume_json(&f));
            }
            Err(e) => {
                v.insert("volume_error".into(), json!(e.to_string()));
            }
        }
    }
    Ok(Value::Object(v))
}

fn info(file: &Path, ext: Option<&str>, as_json: bool) -> Result<(), BoxError> {
    let disk = load(file, ext)?;
    let v = info_value(&disk)?;
    if as_json {
        return print_json(&v);
    }
    let mut out = std::io::stdout().lock();
    writeln!(
        out,
        "format: {} ({})",
        v["format"].as_str().unwrap_or(""),
        v["kind"].as_str().unwrap_or("")
    )?;
    if let Some(g) = v.get("geometry") {
        write!(
            out,
            "geometry: {} cylinders, {} heads, {} sectors of {} bytes",
            g["cylinders"], g["heads"], g["sectors_per_track"], g["sector_size"]
        )?;
        if let Some(c) = g["class"].as_str() {
            write!(out, " ({c})")?;
        }
        writeln!(out)?;
    }
    if let Some(b) = v.get("boot") {
        writeln!(
            out,
            "boot sector: IPL1 {}, 55AA {}, oem '{}', jump {}, BPB {}",
            yes(&b["ipl1"]),
            yes(&b["signature_55aa"]),
            b["oem"].as_str().unwrap_or(""),
            b["jump"].as_str().unwrap_or(""),
            yes(&b["has_bpb"])
        )?;
    }
    if let Some(e) = v.get("partitions_error") {
        writeln!(out, "partitions: {}", e.as_str().unwrap_or(""))?;
    }
    if let Some(list) = v.get("partitions").and_then(Value::as_array) {
        for p in list {
            writeln!(
                out,
                "partition {}: '{}' mid {} sid {} ({}) cylinders {}-{}{}{}",
                p["index"],
                p["name"].as_str().unwrap_or(""),
                p["mid"].as_str().unwrap_or(""),
                p["sid"].as_str().unwrap_or(""),
                p["system"].as_str().unwrap_or(""),
                p["start"]["cylinder"],
                p["end"]["cylinder"],
                if p["bootable"] == true {
                    ", bootable"
                } else {
                    ""
                },
                if p["active"] == true { ", active" } else { "" },
            )?;
            if p.get("volume").is_some() {
                volume_text(&mut out, &p["volume"], "  ")?;
            }
            if let Some(e) = p.get("volume_error") {
                writeln!(out, "  volume: {}", e.as_str().unwrap_or(""))?;
            }
        }
    }
    if v.get("volume").is_some() {
        volume_text(&mut out, &v["volume"], "")?;
    }
    if let Some(e) = v.get("volume_error") {
        writeln!(out, "volume: {}", e.as_str().unwrap_or(""))?;
    }
    Ok(())
}

fn yes(v: &Value) -> &'static str {
    if *v == true { "yes" } else { "no" }
}

fn volume_text(out: &mut impl Write, v: &Value, indent: &str) -> Result<(), BoxError> {
    let b = &v["bpb"];
    writeln!(
        out,
        "{indent}volume: {} {} clusters{}, label {}",
        v["kind"].as_str().unwrap_or(""),
        v["clusters"],
        if v["bpb_from_geometry"] == true {
            ", BPB from the geometry"
        } else {
            ""
        },
        v["label"]
            .as_str()
            .map_or("none".to_owned(), |s| format!("'{s}'")),
    )?;
    writeln!(
        out,
        "{indent}bpb: {} bytes/sector, {} sectors/cluster, {} reserved, {} FATs, {} root entries, {} sectors, media {}, {} sectors/FAT",
        b["bytes_per_sector"],
        b["sectors_per_cluster"],
        b["reserved_sectors"],
        b["fats"],
        b["root_entries"],
        b["total_sectors"],
        b["media"].as_str().unwrap_or(""),
        b["sectors_per_fat"],
    )?;
    Ok(())
}

fn entry_json(path: &str, e: &DirEntry) -> Value {
    let (h, m, s) = e.hms();
    json!({
        "path": path,
        "name": e.display_name(),
        "directory": e.is_dir(),
        "attributes": e.attr,
        "size": e.size,
        "cluster": e.cluster,
        "date": e.ymd().map(|(y, m, d)| format!("{y:04}-{m:02}-{d:02}")),
        "time": format!("{h:02}:{m:02}:{s:02}"),
    })
}

fn ls(
    file: &Path,
    path: &str,
    partition: Option<usize>,
    ext: Option<&str>,
    recursive: bool,
    as_json: bool,
) -> Result<(), BoxError> {
    let disk = load(file, ext)?;
    let src = disk.source()?;
    let fat = disk.open_volume(&src, partition)?;
    let base = path.trim_end_matches(['/', '\\']);
    let mut rows: Vec<(String, DirEntry)> = Vec::new();
    if recursive {
        let all = fat.walk()?;
        let prefix = format!("{base}/");
        rows.extend(
            all.into_iter()
                .filter(|(p, _)| base.is_empty() || p.starts_with(&prefix)),
        );
    } else {
        for e in fat.read_dir(path)? {
            rows.push((format!("{base}/{}", e.display_name()), e));
        }
    }
    if as_json {
        let list: Vec<Value> = rows.iter().map(|(p, e)| entry_json(p, e)).collect();
        return print_json(&Value::Array(list));
    }
    let mut out = std::io::stdout().lock();
    for (p, e) in &rows {
        let (y, m, d) = e.ymd().unwrap_or((1980, 0, 0));
        let (hh, mm, _) = e.hms();
        let shown = if recursive {
            p.as_str()
        } else {
            &e.display_name()
        };
        if e.is_dir() {
            writeln!(
                out,
                "{:>10}  {y:04}-{m:02}-{d:02} {hh:02}:{mm:02}  {shown}/",
                "<DIR>"
            )?;
        } else {
            writeln!(
                out,
                "{:>10}  {y:04}-{m:02}-{d:02} {hh:02}:{mm:02}  {shown}",
                e.size
            )?;
        }
    }
    Ok(())
}

fn cat(
    file: &Path,
    path: &str,
    partition: Option<usize>,
    ext: Option<&str>,
) -> Result<(), BoxError> {
    let disk = load(file, ext)?;
    let src = disk.source()?;
    let fat = disk.open_volume(&src, partition)?;
    let data = fat.read_file(path)?;
    let mut out = std::io::stdout().lock();
    out.write_all(&data)?;
    Ok(())
}

fn exe(file: &Path, as_json: bool) -> Result<(), BoxError> {
    let bytes = input(file)?;
    let program = Program::parse(&bytes)?;
    match program {
        Program::Com(c) => {
            if as_json {
                return print_json(
                    &json!({"type": "COM", "size": c.size, "entry": "0100", "entry_offset": c.entry()}),
                );
            }
            println!("COM: {} bytes, entry at offset 0100 of its segment", c.size);
        }
        Program::Mz(h) => {
            let relocs = h.relocations(&bytes)?;
            if as_json {
                return print_json(&mz_json(&h, &relocs));
            }
            println!(
                "MZ: {} bytes declared, header {} paragraphs, load module {} bytes",
                h.declared_size, h.header_paragraphs, h.image_size
            );
            println!(
                "entry: {:04X}:{:04X} (module offset 0x{:X})",
                h.cs,
                h.ip,
                h.entry_offset().unwrap_or(0)
            );
            println!("stack: {:04X}:{:04X}", h.ss, h.sp);
            println!(
                "alloc: min {} max {} paragraphs, checksum {:04X}, overlay {}",
                h.min_alloc, h.max_alloc, h.checksum, h.overlay
            );
            println!(
                "relocations: {} at 0x{:X}",
                h.relocation_count, h.relocation_offset
            );
            for (seg, off) in relocs {
                println!("  {seg:04X}:{off:04X}");
            }
        }
    }
    Ok(())
}

fn mz_json(h: &MzHeader, relocs: &[(u16, u16)]) -> Value {
    json!({
        "type": "MZ",
        "signature": if h.zm { "ZM" } else { "MZ" },
        "declared_size": h.declared_size,
        "header_paragraphs": h.header_paragraphs,
        "image_size": h.image_size,
        "entry": {"cs": h.cs, "ip": h.ip, "module_offset": h.entry_offset()},
        "stack": {"ss": h.ss, "sp": h.sp},
        "min_alloc": h.min_alloc,
        "max_alloc": h.max_alloc,
        "checksum": h.checksum,
        "overlay": h.overlay,
        "relocation_offset": h.relocation_offset,
        "relocations": relocs.iter().map(|(s, o)| json!({"segment": s, "offset": o})).collect::<Vec<_>>(),
    })
}

fn font_json(i: &FontInfo) -> Value {
    json!({
        "layout": i.layout.name(),
        "size": i.size,
        "extra_bytes": i.extra,
        "bitmap": i.bitmap.map(|b| json!({
            "data_offset": b.data_offset,
            "bottom_up": b.bottom_up,
            "ink_is_zero": b.ink_is_zero,
        })),
        "regions": i.regions.iter().map(|r| json!({
            "kind": r.kind.name(),
            "offset": r.offset,
            "len": r.len,
            "glyphs": r.glyphs,
            "populated": r.populated,
        })).collect::<Vec<_>>(),
    })
}

fn font_cmd(file: &Path, as_json: bool) -> Result<(), BoxError> {
    let bytes = input(file)?;
    let info = font::check(&bytes)?;
    if as_json {
        return print_json(&font_json(&info));
    }
    println!(
        "layout: {}, {} bytes, {} extra",
        info.layout.name(),
        info.size,
        info.extra
    );
    if let Some(b) = info.bitmap {
        println!(
            "bitmap: pixel data at 0x{:X}, rows {}, ink is {}",
            b.data_offset,
            if b.bottom_up { "bottom up" } else { "top down" },
            if b.ink_is_zero { "0" } else { "1" }
        );
    }
    for r in &info.regions {
        println!(
            "{}: offset 0x{:X}, {} bytes, {} glyphs, {}",
            r.kind.name(),
            r.offset,
            r.len,
            r.glyphs,
            if r.populated { "has ink" } else { "empty" }
        );
    }
    Ok(())
}
