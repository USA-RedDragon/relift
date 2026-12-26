//! `relift-macppcrom`: print the layout of a PowerPC Macintosh file: a PEF
//! container, a `cfrg` resource, an Old World ROM image or a New World
//! `Mac OS ROM` file.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_macppc_formats::cfrg::Cfrg;
use relift_macppc_formats::newworld::{BootInfo, Parcels, PayloadKind};
use relift_macppc_formats::oldworld::OldWorldRom;
use relift_macppc_formats::pef::loader::Loader;
use relift_macppc_formats::pef::reloc::{self, Context, Target};
use relift_macppc_formats::pef::{Container, SectionKind};
use relift_macppc_formats::{Error, Kind};
use relift_macppc_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect PowerPC Macintosh files.
#[derive(Parser, Debug)]
#[command(name = "relift-macppcrom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the layout: sections, loader, imports, exports and relocation
    /// counts of a PEF container; the checksums of an Old World ROM; the
    /// script, payload and parcels of a New World ROM file.
    Info {
        /// The file, or - for stdin.
        file: PathBuf,
        /// Read the bytes as a `cfrg` resource.
        #[arg(long)]
        cfrg: bool,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-macppcrom", |cli| match cli.command {
        Command::Info { file, cfrg, json } => {
            let bytes = input(&file)?;
            let v = describe(&bytes, cfrg).map_err(|e| format!("{}: {e}", file.display()))?;
            if json { print_json(&v) } else { print_text(&v) }
        }
    })
}

fn hex(v: u32) -> String {
    format!("{v:#010x}")
}

fn describe(b: &[u8], cfrg: bool) -> Result<Value, Error> {
    if cfrg {
        return Ok(cfrg_json(&Cfrg::parse(b)?));
    }
    match Kind::detect(b) {
        Some(Kind::Pef) => pef_json(b),
        Some(Kind::OldWorldRom) => Ok(oldworld_json(&OldWorldRom::parse(b)?)),
        Some(Kind::NewWorldRom) => newworld_json(b),
        None if b.is_empty() => Err(Error::Empty),
        None => Err(Error::Unsupported(
            "not a PEF container, Old World ROM or New World ROM file (use --cfrg for a cfrg resource)"
                .into(),
        )),
    }
}

fn entry(section: i32, offset: u32) -> Value {
    if section < 0 {
        Value::Null
    } else {
        json!({ "section": section, "offset": offset })
    }
}

fn loader_json(c: &Container, l: &Loader) -> Result<Value, Error> {
    let h = &l.header;
    let mut relocs = Vec::new();
    for (i, r) in l.reloc_headers.iter().enumerate() {
        let ins = l.relocations(i)?;
        let size = c.section(usize::from(r.section))?.total_size;
        let fixups = reloc::run(
            &ins,
            &Context {
                section_size: size,
                section_count: u32::from(c.header.section_count),
                inst_section_count: u32::from(c.header.inst_section_count),
                import_count: h.total_imported_symbol_count,
            },
        )?;
        let imports = fixups
            .iter()
            .filter(|f| matches!(f.target, Target::Import(_)))
            .count();
        relocs.push(json!({
            "section": r.section,
            "blocks": r.reloc_count,
            "instructions": ins.len(),
            "fixups": fixups.len(),
            "import_fixups": imports,
        }));
    }
    Ok(json!({
        "main": entry(h.main_section, h.main_offset),
        "init": entry(h.init_section, h.init_offset),
        "term": entry(h.term_section, h.term_offset),
        "libraries": l.libraries.iter().map(|lib| json!({
            "name": lib.name,
            "old_imp_version": hex(lib.old_imp_version),
            "current_version": hex(lib.current_version),
            "first_symbol": lib.first_symbol,
            "symbols": lib.symbol_count,
            "weak": lib.weak,
            "init_before": lib.init_before,
        })).collect::<Vec<_>>(),
        "imports": l.imports.iter().map(|s| json!({
            "name": s.name,
            "class": s.class.name(),
            "weak": s.weak,
        })).collect::<Vec<_>>(),
        "relocations": relocs,
        "hash_table_power": h.export_hash_table_power,
        "hash_consistent": l.hash_consistent(),
        "exports": l.exports.iter().map(|e| json!({
            "name": e.name,
            "class": e.class.name(),
            "section": e.section,
            "value": hex(e.value),
        })).collect::<Vec<_>>(),
    }))
}

fn pef_json(b: &[u8]) -> Result<Value, Error> {
    let c = Container::parse(b)?;
    let h = &c.header;
    let sections = c
        .sections
        .iter()
        .map(|s| {
            json!({
                "name": s.name,
                "kind": s.kind.name(),
                "share": s.share.name(),
                "alignment": s.alignment,
                "default_address": hex(s.default_address),
                "total_size": s.total_size,
                "unpacked_size": s.unpacked_size,
                "packed_size": s.packed_size,
                "container_offset": s.container_offset,
            })
        })
        .collect::<Vec<_>>();
    for (i, s) in c.sections.iter().enumerate() {
        if s.kind == SectionKind::PatternData {
            c.instantiate(b, i)?;
        }
    }
    let loader = match c.loader_index() {
        Some(_) => loader_json(&c, &c.loader(b)?)?,
        None => Value::Null,
    };
    Ok(json!({
        "kind": "pef",
        "bytes": b.len(),
        "architecture": String::from_utf8_lossy(&h.architecture.tag()),
        "format_version": h.format_version,
        "date_time_stamp": h.date_time_stamp,
        "old_def_version": hex(h.old_def_version),
        "old_imp_version": hex(h.old_imp_version),
        "current_version": hex(h.current_version),
        "section_count": h.section_count,
        "inst_section_count": h.inst_section_count,
        "sections": sections,
        "loader": loader,
    }))
}

fn cfrg_json(c: &Cfrg) -> Value {
    json!({
        "kind": "cfrg",
        "version": c.version,
        "members": c.members.iter().map(|m| json!({
            "name": m.name,
            "architecture": String::from_utf8_lossy(&m.architecture.tag()),
            "update_level": m.update_level,
            "current_version": hex(m.current_version),
            "old_def_version": hex(m.old_def_version),
            "app_stack_size": m.app_stack_size,
            "app_subfolder_id": m.app_subfolder_id,
            "usage": m.usage.name(),
            "where": m.location.name(),
            "offset": m.offset,
            "length": m.length,
            "extension_count": m.extension_count,
            "member_size": m.member_size,
        })).collect::<Vec<_>>(),
    })
}

fn oldworld_json(r: &OldWorldRom) -> Value {
    json!({
        "kind": "oldworld-rom",
        "bytes": r.size,
        "size_ok": r.size_ok,
        "version": format!("{:#06x}", r.version),
        "release": format!("{:#06x}", r.release),
        "reset_pc": hex(r.reset_pc),
        "checksum": hex(r.checksum),
        "computed_checksum": hex(r.computed_checksum),
        "lane_checksums": r.lane_checksums.iter().map(|&v| hex(v)).collect::<Vec<_>>(),
        "computed_lanes": r.computed_lanes.iter().map(|&v| hex(v)).collect::<Vec<_>>(),
        "checksum_ok": r.checksum_ok(),
        "mac68k_size": r.mac68k_size,
        "configinfo": r.configinfo.iter().map(|c| json!({
            "offset": c.offset,
            "rom_image_size": c.rom_image_size,
            "rom_image_version": c.rom_image_version,
            "kernel_code": [c.kernel_code.0, c.kernel_code.1],
            "emulator_code": [c.emulator_code.0, c.emulator_code.1],
            "bootstrap_version": c.bootstrap_version,
        })).collect::<Vec<_>>(),
    })
}

fn newworld_json(b: &[u8]) -> Result<Value, Error> {
    let i = BootInfo::parse(b)?;
    let mut parcels = Value::Null;
    let payload = i.payload.map(|(o, s, k)| {
        json!({
            "offset": o,
            "size": s,
            "kind": match k { PayloadKind::Parcels => "parcels", PayloadKind::Lzss => "lzss" },
        })
    });
    if let Some((o, s, PayloadKind::Parcels)) = i.payload {
        let blob = &b[o..o + s];
        let p = Parcels::parse(blob)?;
        parcels = Value::Array(
            p.parcels
                .iter()
                .map(|n| {
                    json!({
                        "type": String::from_utf8_lossy(&n.ostype),
                        "flags": format!("{:#07x}", n.flags),
                        "a": n.a,
                        "b": n.b,
                        "children": n.children.iter().map(|c| json!({
                            "type": String::from_utf8_lossy(&c.ostype),
                            "name": c.name,
                            "flags": format!("{:#07x}", c.flags),
                            "lzss": c.lzss(),
                            "packed": c.packed_len,
                            "unpacked": c.unpacked_len,
                            "checksum_ok": c.checksum_ok(blob).ok().flatten(),
                        })).collect::<Vec<_>>(),
                    })
                })
                .collect(),
        );
    }
    Ok(json!({
        "kind": "newworld-rom",
        "bytes": b.len(),
        "script_bytes": i.script_len,
        "compatible": i.compatible,
        "description": i.description,
        "badge_icons_bytes": i.badge_icons_len,
        "constants": i.constants.iter().map(|c| json!({ "name": c.name, "value": c.value })).collect::<Vec<_>>(),
        "elf": i.elf.map(|(o, s)| json!({ "offset": o, "size": s })),
        "payload": payload,
        "parcels": parcels,
    }))
}

fn print_text(v: &Value) -> Result<(), BoxError> {
    let mut out = std::io::stdout().lock();
    let s = |k: &str| v[k].as_str().unwrap_or("").to_string();
    writeln!(out, "kind: {} ({} bytes)", s("kind"), v["bytes"])?;
    match v["kind"].as_str() {
        Some("pef") => {
            writeln!(
                out,
                "architecture: {}, version {}, {} sections ({} instantiated)",
                s("architecture"),
                s("current_version"),
                v["section_count"],
                v["inst_section_count"]
            )?;
            for (i, sec) in v["sections"].as_array().into_iter().flatten().enumerate() {
                writeln!(
                    out,
                    "section {i}: {} {} {} bytes ({} packed) at {}",
                    sec["name"].as_str().unwrap_or("-"),
                    sec["kind"].as_str().unwrap_or(""),
                    sec["total_size"],
                    sec["packed_size"],
                    sec["container_offset"]
                )?;
            }
            let l = &v["loader"];
            if !l.is_null() {
                for lib in l["libraries"].as_array().into_iter().flatten() {
                    writeln!(
                        out,
                        "import library: {} ({} symbols{})",
                        lib["name"].as_str().unwrap_or(""),
                        lib["symbols"],
                        if lib["weak"] == true { ", weak" } else { "" }
                    )?;
                }
                for r in l["relocations"].as_array().into_iter().flatten() {
                    writeln!(
                        out,
                        "relocations of section {}: {} instructions, {} fixups ({} by import)",
                        r["section"], r["instructions"], r["fixups"], r["import_fixups"]
                    )?;
                }
                for e in l["exports"].as_array().into_iter().flatten() {
                    writeln!(
                        out,
                        "export: {} {} section {} value {}",
                        e["name"].as_str().unwrap_or(""),
                        e["class"].as_str().unwrap_or(""),
                        e["section"],
                        e["value"].as_str().unwrap_or("")
                    )?;
                }
            }
        }
        Some("cfrg") => {
            for m in v["members"].as_array().into_iter().flatten() {
                writeln!(
                    out,
                    "member: {} {} {} in {} at {} length {}",
                    m["name"].as_str().unwrap_or(""),
                    m["architecture"].as_str().unwrap_or(""),
                    m["usage"].as_str().unwrap_or(""),
                    m["where"].as_str().unwrap_or(""),
                    m["offset"],
                    m["length"]
                )?;
            }
        }
        Some("oldworld-rom") => {
            writeln!(out, "version: {}, release {}", s("version"), s("release"))?;
            writeln!(
                out,
                "checksum: stored {} computed {} ({})",
                s("checksum"),
                s("computed_checksum"),
                if v["checksum_ok"] == true {
                    "ok"
                } else {
                    "MISMATCH"
                }
            )?;
            for c in v["configinfo"].as_array().into_iter().flatten() {
                writeln!(
                    out,
                    "configinfo at {}: {}",
                    c["offset"],
                    c["bootstrap_version"].as_str().unwrap_or("")
                )?;
            }
            writeln!(out, "identified only: relift never ships or patches a ROM")?;
        }
        _ => {
            writeln!(out, "compatible: {}", s("compatible"))?;
            writeln!(out, "description: {}", s("description"))?;
            if let Some(p) = v["payload"].as_object() {
                writeln!(
                    out,
                    "payload: {} bytes of {} at {}",
                    p["size"],
                    p["kind"].as_str().unwrap_or(""),
                    p["offset"]
                )?;
            }
            for p in v["parcels"].as_array().into_iter().flatten() {
                writeln!(
                    out,
                    "parcel: {} {} ({} children)",
                    p["type"].as_str().unwrap_or(""),
                    p["a"].as_str().unwrap_or(""),
                    p["children"].as_array().map_or(0, Vec::len)
                )?;
            }
            writeln!(out, "identified only: relift never ships or patches a ROM")?;
        }
    }
    Ok(())
}
