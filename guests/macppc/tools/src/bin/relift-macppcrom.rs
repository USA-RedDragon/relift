//! `relift-macppcrom`: print the layout of a PowerPC Macintosh file: a PEF
//! container, a `cfrg` resource, an Old World ROM image or a New World
//! `Mac OS ROM` file; list and read HFS+ and HFSX volumes.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_macppc_formats::cfrg::Cfrg;
use relift_macppc_formats::hfsplus::fork::ForkType;
use relift_macppc_formats::hfsplus::{self, Entry, Item, Volume};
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
    /// Read an HFS+ or HFSX volume (bare, in a partition, or in an HFS
    /// wrapper).
    Hfsplus {
        #[command(subcommand)]
        command: HfsCommand,
    },
}

#[derive(Subcommand, Debug)]
enum HfsCommand {
    /// Print the volume header, the special files' B-trees, the journal and
    /// the attributes.
    Info {
        /// The image, or - for stdin.
        image: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// List a folder, or describe a file.
    Ls {
        /// The path in the volume: `/`-separated, `:` for a `/` in a name.
        path: String,
        /// The image, or - for stdin.
        image: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// Write a file's data fork, or its resource fork, to stdout.
    Cat {
        /// The path in the volume.
        path: String,
        /// The image, or - for stdin.
        image: PathBuf,
        /// Write the resource fork.
        #[arg(long)]
        rsrc: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-macppcrom", |cli| match cli.command {
        Command::Info { file, cfrg, json } => {
            let bytes = input(&file)?;
            let v = describe(&bytes, cfrg).map_err(|e| format!("{}: {e}", file.display()))?;
            if json { print_json(&v) } else { print_text(&v) }
        }
        Command::Hfsplus { command } => hfs(command),
    })
}

fn hfs(command: HfsCommand) -> Result<(), BoxError> {
    let image = match &command {
        HfsCommand::Info { image, .. }
        | HfsCommand::Ls { image, .. }
        | HfsCommand::Cat { image, .. } => image.clone(),
    };
    let bytes = input(&image)?;
    let at = |e: Error| format!("{}: {e}", image.display());
    let v = Volume::open(&bytes).map_err(at)?;
    match command {
        HfsCommand::Info { json, .. } => {
            let j = hfs_info(&v).map_err(at)?;
            if json {
                print_json(&j)
            } else {
                print_hfs_info(&j)
            }
        }
        HfsCommand::Ls { path, json, .. } => {
            let e = v.resolve(&path).map_err(at)?;
            let items = match &e.item {
                Item::Folder(f) => v.list(f.folder_id).map_err(at)?,
                Item::File { .. } => vec![e.clone()],
            };
            let rows: Vec<Value> = items.iter().map(entry_json).collect();
            if json {
                print_json(&json!({ "path": path, "entries": rows }))
            } else {
                let mut out = std::io::stdout().lock();
                for r in &rows {
                    writeln!(
                        out,
                        "{:<6} {:>10} {:>10} {}",
                        r["kind"].as_str().unwrap_or(""),
                        r["data_size"],
                        r["rsrc_size"],
                        r["name"].as_str().unwrap_or("")
                    )?;
                }
                Ok(())
            }
        }
        HfsCommand::Cat { path, rsrc, .. } => {
            let e = v.resolve(&path).map_err(at)?;
            let fork = if rsrc {
                ForkType::Resource
            } else {
                ForkType::Data
            };
            let data = v.read(&e, fork).map_err(at)?;
            let mut out = std::io::stdout().lock();
            out.write_all(&data)?;
            out.flush()?;
            Ok(())
        }
    }
}

fn entry_json(e: &Entry) -> Value {
    let mut j = json!({
        "name": hfsplus::path_component(&e.name),
        "id": e.id(),
        "parent_id": e.parent_id,
    });
    match &e.item {
        Item::Folder(f) => {
            j["kind"] = json!("folder");
            j["valence"] = json!(f.valence);
            j["data_size"] = json!(0);
            j["rsrc_size"] = json!(0);
        }
        Item::File { file, target } => {
            let c = target.as_deref().unwrap_or(file);
            j["kind"] = json!(if file.link_reference().is_some() {
                "link"
            } else {
                "file"
            });
            j["type"] = json!(String::from_utf8_lossy(&c.file_type));
            j["creator"] = json!(String::from_utf8_lossy(&c.creator));
            j["data_size"] = json!(c.data_fork.logical_size);
            j["rsrc_size"] = json!(c.resource_fork.logical_size);
            j["mode"] = json!(format!("{:o}", c.bsd.file_mode));
            if let Some(r) = file.link_reference() {
                j["link_reference"] = json!(r);
                j["link_target"] = json!(target.as_ref().map(|t| t.file_id));
            }
        }
    }
    j
}

fn fork_json(f: &hfsplus::fork::ForkData) -> Value {
    json!({
        "logical_size": f.logical_size,
        "total_blocks": f.total_blocks,
        "extents": f.extents.len(),
    })
}

fn tree_json(t: &hfsplus::btree::BTree) -> Value {
    let h = &t.header;
    json!({
        "depth": h.tree_depth,
        "root": h.root_node,
        "leaf_records": h.leaf_records,
        "node_size": h.node_size,
        "total_nodes": h.total_nodes,
        "free_nodes": h.free_nodes,
        "max_key_length": h.max_key_length,
        "key_compare_type": format!("{:#04x}", h.key_compare_type),
        "attributes": hex(h.attributes),
    })
}

fn hfs_info(v: &Volume<'_>) -> Result<Value, Error> {
    let h = &v.header;
    let journal = v.journal()?.map(|j| {
        json!({
            "info_block": j.info_block,
            "flags": hex(j.flags),
            "offset": j.offset,
            "size": j.size,
            "header": j.header.map(|jh| json!({
                "big_endian": jh.big_endian,
                "start": jh.start,
                "end": jh.end,
                "size": jh.size,
                "empty": jh.is_empty(),
            })),
            "replayed": false,
        })
    });
    let attrs = v
        .attributes()?
        .iter()
        .map(|a| json!({ "file_id": a.file_id, "name": a.name, "kind": a.kind.name() }))
        .collect::<Vec<_>>();
    Ok(json!({
        "kind": h.flavor.name(),
        "bytes": v.bytes().len(),
        "wrapper": v.wrapper.map(|w| json!({ "offset": w.offset, "bytes": w.len, "block_size": w.block_size })),
        "name": v.volume_name()?,
        "version": h.version,
        "attributes": h.attribute_names(),
        "last_mounted_version": String::from_utf8_lossy(&h.last_mounted_version),
        "block_size": h.block_size,
        "total_blocks": h.total_blocks,
        "free_blocks": h.free_blocks,
        "file_count": h.file_count,
        "folder_count": h.folder_count,
        "next_catalog_id": h.next_catalog_id,
        "name_order": v.order.name(),
        "allocation_file": fork_json(&h.allocation_file),
        "extents_file": fork_json(&h.extents_file),
        "catalog_file": fork_json(&h.catalog_file),
        "attributes_file": fork_json(&h.attributes_file),
        "startup_file": fork_json(&h.startup_file),
        "catalog": tree_json(v.catalog_tree()),
        "extents": tree_json(v.extents_tree()),
        "journal": journal,
        "hard_links_folder": v.metadata_folder_id()?,
        "attribute_records": attrs,
    }))
}

fn print_hfs_info(v: &Value) -> Result<(), BoxError> {
    let mut out = std::io::stdout().lock();
    writeln!(
        out,
        "kind: {} \"{}\" ({} bytes)",
        v["kind"].as_str().unwrap_or(""),
        v["name"].as_str().unwrap_or(""),
        v["bytes"]
    )?;
    if let Some(w) = v["wrapper"].as_object() {
        writeln!(out, "in an HFS wrapper at byte {}", w["offset"])?;
    }
    writeln!(
        out,
        "blocks: {} of {} bytes, {} free; {} files, {} folders; names {}",
        v["total_blocks"],
        v["block_size"],
        v["free_blocks"],
        v["file_count"],
        v["folder_count"],
        v["name_order"].as_str().unwrap_or("")
    )?;
    let attrs: Vec<&str> = v["attributes"]
        .as_array()
        .into_iter()
        .flatten()
        .filter_map(Value::as_str)
        .collect();
    writeln!(out, "attributes: {}", attrs.join(", "))?;
    for t in ["catalog", "extents"] {
        let b = &v[t];
        writeln!(
            out,
            "{t} B-tree: depth {}, {} leaf records, {} nodes of {}",
            b["depth"], b["leaf_records"], b["total_nodes"], b["node_size"]
        )?;
    }
    match v["journal"].as_object() {
        Some(j) => writeln!(
            out,
            "journal: {} bytes at {} (detected only, not replayed)",
            j["size"], j["offset"]
        )?,
        None => writeln!(out, "journal: none")?,
    }
    let n = v["attribute_records"].as_array().map_or(0, Vec::len);
    writeln!(out, "attribute records: {n}")?;
    Ok(())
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
