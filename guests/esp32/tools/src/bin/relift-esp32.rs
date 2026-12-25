//! `relift-esp32`: tell what an ESP32 firmware file is and print its
//! parsed fields: image segments with class and flash offset, the app
//! description, the partition table and the otadata choice.

use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_esp32_formats::flash::App;
use relift_esp32_formats::{Error, Flash, Image, Kind, OtaData, Partition, Table, detect};
use relift_esp32_tools::{input, print_json, run};
use serde_json::{Value, json};

/// Inspect ESP32 firmware files.
#[derive(Parser, Debug)]
#[command(name = "relift-esp32", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the detected kind and the parsed fields.
    Info {
        /// The file, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-esp32", |cli| match cli.command {
        Command::Info { file, json } => {
            let d = input(&file)?;
            let v = info(&d).map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&v)
            } else {
                let mut s = String::new();
                text(&v, &mut s);
                print!("{s}");
                Ok(())
            }
        }
    })
}

fn info(d: &[u8]) -> Result<Value, Error> {
    let kind = detect(d);
    let mut v = json!({ "kind": kind.name(), "bytes": d.len() });
    match kind {
        Kind::App | Kind::Bootloader => v["image"] = image_json(&Image::parse(d, 0)?),
        Kind::PartitionTable => v["partitions"] = table_json(&Table::parse(d)?),
        Kind::Flash => v["flash"] = flash_json(&Flash::parse(d)?),
        Kind::Elf(m) => v["e_machine"] = json!(m),
        Kind::Unknown => return Err(Error::Unknown),
    }
    Ok(v)
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn image_json(i: &Image) -> Value {
    let h = &i.header;
    json!({
        "segment_count": h.segment_count,
        "entry": h.entry_addr,
        "spi_mode": h.spi_mode_name(),
        "spi_speed": h.spi_speed,
        "spi_size": h.spi_size,
        "flash_size": h.flash_size(),
        "wp_pin": h.wp_pin,
        "spi_pin_drv": h.spi_pin_drv,
        "chip_id": h.chip_id,
        "min_chip_rev": h.min_chip_rev,
        "min_chip_rev_full": h.min_chip_rev_full,
        "max_chip_rev_full": h.max_chip_rev_full,
        "hash_appended": h.hash_appended,
        "checksum": i.checksum,
        "sha256": i.sha256.map(|s| hex(&s)),
        "len": i.len,
        "segments": i.segments.iter().map(|s| json!({
            "load_addr": s.load_addr,
            "len": s.len,
            "class": s.class.name(),
            "flash_offset": s.flash_offset,
            "flash_mapped": s.class.flash_mapped(),
        })).collect::<Vec<_>>(),
        "app_desc": i.app_desc.as_ref().map(|a| json!({
            "secure_version": a.secure_version,
            "version": a.version,
            "project_name": a.project_name,
            "time": a.time,
            "date": a.date,
            "idf_ver": a.idf_ver,
            "app_elf_sha256": hex(&a.app_elf_sha256),
        })),
    })
}

fn part_json(p: &Partition) -> Value {
    json!({
        "label": p.label,
        "type": p.type_name(),
        "subtype": p.subtype_name(),
        "offset": p.offset,
        "size": p.size,
        "flags": p.flags,
    })
}

fn table_json(t: &Table) -> Value {
    json!({
        "md5_checked": t.md5_checked,
        "entries": t.partitions.iter().map(part_json).collect::<Vec<_>>(),
    })
}

fn ota_json(o: &OtaData) -> Value {
    json!(
        o.entries
            .iter()
            .map(|e| json!({
                "seq": e.ota_seq,
                "state": e.state_name(),
                "crc": e.crc,
                "valid": e.valid(),
            }))
            .collect::<Vec<_>>()
    )
}

fn app_json(f: &Flash, a: &App) -> Value {
    let p = &f.table.partitions[a.partition];
    let image = match &a.image {
        None => json!("erased"),
        Some(Ok(i)) => image_json(i),
        Some(Err(e)) => json!(e.to_string()),
    };
    json!({ "label": p.label, "offset": p.offset, "image": image })
}

fn flash_json(f: &Flash) -> Value {
    json!({
        "size": f.size,
        "bootloader": f.bootloader.as_ref().map(image_json),
        "partitions": table_json(&f.table),
        "otadata": f.otadata.as_ref().map(ota_json),
        "apps": f.apps.iter().map(|a| app_json(f, a)).collect::<Vec<_>>(),
        "boot": f.boot.describe(),
        "boot_partition": f.boot_app.map(|i| f.table.partitions[f.apps[i].partition].label.clone()),
    })
}

fn num(v: &Value) -> u64 {
    v.as_u64().unwrap_or(0)
}

fn image_text(v: &Value, pad: &str, o: &mut String) {
    use std::fmt::Write;
    let _ = writeln!(
        o,
        "{pad}entry 0x{:08x}, {} segments, SPI {} speed {} size code {} ({}), chip id {}",
        num(&v["entry"]),
        num(&v["segment_count"]),
        v["spi_mode"].as_str().unwrap_or("?"),
        num(&v["spi_speed"]),
        num(&v["spi_size"]),
        v["flash_size"]
            .as_u64()
            .map_or("unknown".to_string(), |n| format!("{}MB", n >> 20)),
        num(&v["chip_id"]),
    );
    let _ = writeln!(
        o,
        "{pad}chip rev min {} (full {}), max full {}, wp pin 0x{:02x}",
        num(&v["min_chip_rev"]),
        num(&v["min_chip_rev_full"]),
        num(&v["max_chip_rev_full"]),
        num(&v["wp_pin"]),
    );
    for (n, s) in v["segments"].as_array().into_iter().flatten().enumerate() {
        let _ = writeln!(
            o,
            "{pad}segment {n}: load 0x{:08x} len 0x{:05x} {:<8} flash 0x{:06x}{}",
            num(&s["load_addr"]),
            num(&s["len"]),
            s["class"].as_str().unwrap_or("?"),
            num(&s["flash_offset"]),
            if s["flash_mapped"] == true {
                " (mapped)"
            } else {
                ""
            },
        );
    }
    let _ = writeln!(
        o,
        "{pad}checksum 0x{:02x} (valid), length {}",
        num(&v["checksum"]),
        num(&v["len"])
    );
    if let Some(h) = v["sha256"].as_str() {
        let _ = writeln!(o, "{pad}sha256 {h} (valid)");
    }
    if let Some(a) = v["app_desc"].as_object() {
        let s = |k: &str| a[k].as_str().unwrap_or("").to_string();
        let _ = writeln!(
            o,
            "{pad}app: {} {} (secure version {}), built {} {}, IDF {}",
            s("project_name"),
            s("version"),
            num(&a["secure_version"]),
            s("date"),
            s("time"),
            s("idf_ver")
        );
        let _ = writeln!(o, "{pad}app ELF sha256 {}", s("app_elf_sha256"));
    }
}

fn table_text(v: &Value, o: &mut String) {
    use std::fmt::Write;
    let _ = writeln!(
        o,
        "partitions (md5 {}):",
        if v["md5_checked"] == true {
            "valid"
        } else {
            "absent"
        }
    );
    for p in v["entries"].as_array().into_iter().flatten() {
        let _ = writeln!(
            o,
            "  {:<16} {:<15} {:<9} 0x{:06x} 0x{:06x} flags 0x{:x}",
            p["label"].as_str().unwrap_or(""),
            p["type"].as_str().unwrap_or(""),
            p["subtype"].as_str().unwrap_or(""),
            num(&p["offset"]),
            num(&p["size"]),
            num(&p["flags"]),
        );
    }
}

fn text(v: &Value, o: &mut String) {
    use std::fmt::Write;
    let _ = writeln!(
        o,
        "kind: {} ({} bytes)",
        v["kind"].as_str().unwrap_or("?"),
        num(&v["bytes"])
    );
    if v["image"].is_object() {
        image_text(&v["image"], "", o);
    }
    if v["partitions"].is_object() {
        table_text(&v["partitions"], o);
    }
    if let Some(m) = v["e_machine"].as_u64() {
        let _ = writeln!(o, "e_machine {m}; ELF files are identified only");
    }
    let f = &v["flash"];
    if !f.is_object() {
        return;
    }
    match f["bootloader"].as_object() {
        Some(_) => {
            let _ = writeln!(o, "bootloader at 0x1000:");
            image_text(&f["bootloader"], "  ", o);
        }
        None => {
            let _ = writeln!(o, "bootloader at 0x1000: erased");
        }
    }
    table_text(&f["partitions"], o);
    if let Some(es) = f["otadata"].as_array() {
        for (i, e) in es.iter().enumerate() {
            let _ = writeln!(
                o,
                "otadata {i}: seq {} state {} crc 0x{:08x} {}",
                num(&e["seq"]),
                e["state"].as_str().unwrap_or(""),
                num(&e["crc"]),
                if e["valid"] == true {
                    "valid"
                } else {
                    "invalid"
                },
            );
        }
    }
    for a in f["apps"].as_array().into_iter().flatten() {
        let label = a["label"].as_str().unwrap_or("");
        match &a["image"] {
            Value::String(s) => {
                let _ = writeln!(o, "app {label} at 0x{:06x}: {s}", num(&a["offset"]));
            }
            i => {
                let _ = writeln!(o, "app {label} at 0x{:06x}:", num(&a["offset"]));
                image_text(i, "  ", o);
            }
        }
    }
    let _ = writeln!(
        o,
        "boot: {} -> {}",
        f["boot"].as_str().unwrap_or(""),
        f["boot_partition"].as_str().unwrap_or("no loadable app")
    );
}
