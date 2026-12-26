//! `relift-mac68k`: read classic Macintosh images, files, resources and code
//! segments.

use std::path::{Path, PathBuf};
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_mac68k_formats::code::{Entry, Header, JumpTable, Segment};
use relift_mac68k_formats::container::{self, Content, Image};
use relift_mac68k_formats::meta::{Size, Vers};
use relift_mac68k_formats::rom;
use relift_mac68k_formats::rsrc::Fork;
use relift_mac68k_formats::volume::{Item, Volume};
use relift_mac68k_formats::{Error, apm};
use relift_mac68k_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect classic Macintosh images, files, resources and code.
#[derive(Parser, Debug)]
#[command(name = "relift-mac68k", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the container, partitions, volume and ROM identity.
    Info {
        /// The image, file or ROM.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// List the files of a volume with type, creator and fork sizes.
    Files {
        /// The disk image.
        image: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// List the resources of a file's resource fork.
    Rsrc {
        /// A file, or `image:path` for a file inside a disk image.
        target: String,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// Print the jump table and the segments of an application.
    Code {
        /// A file, or `image:path` for a file inside a disk image.
        target: String,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-mac68k", |cli| match cli.command {
        Command::Info { file, json } => info(&file, json),
        Command::Files { image, json } => files(&image, json),
        Command::Rsrc { target, json } => rsrc(&target, json),
        Command::Code { target, json } => code(&target, json),
    })
}

fn code4(t: Option<[u8; 4]>) -> Value {
    t.map_or(Value::Null, |t| json!(relift_mac68k_formats::code_str(t)))
}

fn emit(json_out: bool, v: Value, text: impl FnOnce(&Value) -> String) -> Result<(), BoxError> {
    if json_out {
        print_json(&v)
    } else {
        print!("{}", text(&v));
        Ok(())
    }
}

fn kv(v: &Value, key: &str) -> String {
    match &v[key] {
        Value::String(s) => s.clone(),
        Value::Null => "-".into(),
        o => o.to_string(),
    }
}

fn info(file: &Path, json_out: bool) -> Result<(), BoxError> {
    let bytes = input(file)?;
    let r = rom::identify(&bytes);
    if r.model.is_some() {
        let v = json!({
            "kind": "rom", "size": r.size, "checksum": format!("{:08X}", r.checksum),
            "model": r.name(), "family": format!("{:?}", r.family()),
        });
        return emit(json_out, v, |v| {
            format!(
                "rom: {} ({} bytes, checksum {})\n",
                kv(v, "model"),
                kv(v, "size"),
                kv(v, "checksum")
            )
        });
    }
    let img = match container::open(&bytes) {
        Ok(i) => i,
        Err(e) => return Err(format!("{}: {e}", file.display()).into()),
    };
    let v = describe(&img);
    emit(json_out, v, render_info)
}

fn describe(img: &Image) -> Value {
    let mut v = json!({ "container": img.kind.name() });
    if let relift_mac68k_formats::Kind::DiskCopy42 {
        name,
        data_checksum_ok,
        tag_checksum_ok,
        tag_size,
    } = &img.kind
    {
        v["dc42"] = json!({"name": name, "data_checksum_ok": data_checksum_ok,
            "tag_checksum_ok": tag_checksum_ok, "tag_size": tag_size});
    }
    match &img.content {
        Content::File(f) => {
            v["file"] = json!({
                "name": f.name, "type": code4(f.file_type), "creator": code4(f.creator),
                "finder_flags": f.finder_flags,
                "data_fork": f.data_fork.len(), "resource_fork": f.resource_fork.len(),
            });
        }
        Content::Blocks(b) => {
            v["size"] = json!(b.len());
            if apm::has_driver_descriptor(b)
                && let Ok(m) = apm::read(b)
            {
                {
                    let parts: Vec<Value> = m
                        .partitions
                        .iter()
                        .map(|p| json!({"name": p.name, "type": p.kind, "start": p.start, "size": p.size}))
                        .collect();
                    v["partitions"] = json!({
                        "block_size": m.block_size, "block_count": m.block_count,
                        "drivers": m.driver_count, "entries": parts,
                    });
                }
            }
            match Volume::open_disk(b) {
                Ok(vol) => {
                    let boot = vol.boot_blocks().ok();
                    v["volume"] = json!({
                        "fs": vol.kind().name(), "name": vol.name(),
                        "total_size": vol.total_size(), "used_size": vol.used_size(),
                        "boot": boot.map(|b| json!({"version": b.version, "system": b.system_name, "shell": b.shell_name})),
                    });
                }
                Err(e) => v["volume_error"] = json!(e.to_string()),
            }
        }
    }
    v
}

fn render_info(v: &Value) -> String {
    let mut s = format!("container: {}\n", kv(v, "container"));
    if let Some(d) = v.get("dc42") {
        s += &format!(
            "disk copy: name {} data checksum {} tag checksum {} ({} tag bytes)\n",
            kv(d, "name"),
            if d["data_checksum_ok"] == true {
                "ok"
            } else {
                "BAD"
            },
            if d["tag_checksum_ok"] == true {
                "ok"
            } else {
                "BAD"
            },
            kv(d, "tag_size")
        );
    }
    if let Some(f) = v.get("file") {
        s += &format!(
            "file: {} type {} creator {} flags {} data {} rsrc {}\n",
            kv(f, "name"),
            kv(f, "type"),
            kv(f, "creator"),
            kv(f, "finder_flags"),
            kv(f, "data_fork"),
            kv(f, "resource_fork")
        );
    }
    if let Some(p) = v.get("partitions") {
        s += &format!(
            "partition map: {} blocks of {} bytes\n",
            kv(p, "block_count"),
            kv(p, "block_size")
        );
        for e in p["entries"].as_array().into_iter().flatten() {
            s += &format!(
                "  {:<24} {:<22} start {} size {}\n",
                kv(e, "name"),
                kv(e, "type"),
                kv(e, "start"),
                kv(e, "size")
            );
        }
    }
    if let Some(o) = v.get("volume") {
        s += &format!(
            "volume: {} \"{}\" {} bytes, {} used\n",
            kv(o, "fs"),
            kv(o, "name"),
            kv(o, "total_size"),
            kv(o, "used_size")
        );
        if let Some(b) = o.get("boot").filter(|b| !b.is_null()) {
            s += &format!(
                "boot blocks: version {:#06x} system \"{}\" shell \"{}\"\n",
                b["version"].as_u64().unwrap_or(0),
                kv(b, "system"),
                kv(b, "shell")
            );
        }
    }
    if let Some(e) = v.get("volume_error") {
        s += &format!("volume: none ({})\n", e.as_str().unwrap_or(""));
    }
    s
}

fn files(image: &Path, json_out: bool) -> Result<(), BoxError> {
    let bytes = input(image)?;
    let img = container::open(&bytes)?;
    let blocks = img
        .blocks()
        .ok_or_else(|| format!("{}: a single file, not a disk image", image.display()))?;
    let mut vol = Volume::open_disk(blocks)?;
    let items = vol.walk()?;
    let rows: Vec<Value> = items.iter().map(item_json).collect();
    let v = json!({ "fs": vol.kind().name(), "name": vol.name(), "items": rows });
    emit(json_out, v, |v| {
        let mut s = String::new();
        for i in v["items"].as_array().into_iter().flatten() {
            if i["dir"] == true {
                s += &format!("{}/\n", kv(i, "path"));
            } else {
                s += &format!(
                    "{:<40} {} {}  data {:>8}  rsrc {:>8}\n",
                    kv(i, "path"),
                    kv(i, "type"),
                    kv(i, "creator"),
                    kv(i, "data"),
                    kv(i, "rsrc")
                );
            }
        }
        s
    })
}

fn item_json(i: &Item) -> Value {
    json!({
        "path": i.path, "dir": i.is_dir, "type": code4(i.file_type), "creator": code4(i.creator),
        "finder_flags": i.finder_flags, "data": i.data_size, "rsrc": i.rsrc_size,
    })
}

fn resource_fork(target: &str) -> Result<Vec<u8>, BoxError> {
    if Path::new(target).exists() {
        let bytes = input(Path::new(target))?;
        return match container::open(&bytes) {
            Ok(img) => match img.content {
                Content::File(f) => Ok(f.resource_fork),
                Content::Blocks(_) => {
                    Err(format!("{target}: a disk image; name a file as image:path").into())
                }
            },
            Err(Error::Unsupported(_)) => Ok(bytes),
            Err(e) => Err(format!("{target}: {e}").into()),
        };
    }
    let (image, inner) = target
        .split_once(':')
        .ok_or_else(|| format!("{target}: no such file, and no image:path form"))?;
    let bytes = input(Path::new(image))?;
    let img = container::open(&bytes)?;
    let blocks = img
        .blocks()
        .ok_or_else(|| format!("{image}: a single file, not a disk image"))?;
    let mut vol = Volume::open_disk(blocks)?;
    let item = vol.find(inner)?;
    Ok(vol.read_resource(&item)?)
}

fn rsrc(target: &str, json_out: bool) -> Result<(), BoxError> {
    let bytes = resource_fork(target)?;
    let fork = Fork::parse(&bytes)?;
    let rows: Vec<Value> = fork
        .resources
        .iter()
        .map(|r| {
            let mut o = json!({
                "type": r.kind_str(), "id": r.id, "name": r.name_str(),
                "size": r.len(), "attrs": r.attrs.names(), "attr_byte": r.attrs.0,
            });
            if let Some(h) = fork.extended_header(r) {
                o["extended"] =
                    json!({"version": h.version, "unpacked": h.unpacked_len, "dcmp": h.dcmp_id});
            }
            if &r.kind == b"vers"
                && let Ok(vs) = Vers::parse(fork.data(r))
            {
                {
                    o["vers"] = json!({
                        "version": format!("{}.{}.{}", vs.major, vs.minor, vs.bugfix),
                        "region": vs.region, "short": vs.short, "long": vs.long,
                    });
                }
            }
            if &r.kind == b"SIZE"
                && let Ok(sz) = Size::parse(fork.data(r))
            {
                {
                    o["size_res"] = json!({
                        "flags": sz.flag_names(), "preferred": sz.preferred, "minimum": sz.minimum,
                    });
                }
            }
            o
        })
        .collect();
    let v = json!({ "resources": rows });
    emit(json_out, v, |v| {
        let mut s = String::new();
        for r in v["resources"].as_array().into_iter().flatten() {
            let attrs: Vec<&str> = r["attrs"]
                .as_array()
                .into_iter()
                .flatten()
                .filter_map(Value::as_str)
                .collect();
            s += &format!(
                "{} {:>6} {:>8}  {:<24} {}\n",
                kv(r, "type"),
                kv(r, "id"),
                kv(r, "size"),
                r["name"]
                    .as_str()
                    .map_or(String::new(), |n| format!("\"{n}\"")),
                attrs.join(",")
            );
        }
        s
    })
}

fn code(target: &str, json_out: bool) -> Result<(), BoxError> {
    let bytes = resource_fork(target)?;
    let fork = Fork::parse(&bytes)?;
    let c0 = fork
        .data_of(b"CODE", 0)
        .ok_or("no CODE 0 resource: not an application")?;
    let jt = JumpTable::parse(c0)?;
    let entries: Vec<Value> = jt
        .entries
        .iter()
        .map(|e| match e {
            Entry::Unloaded { offset, segment } => {
                json!({"form": "unloaded", "segment": segment, "offset": offset})
            }
            Entry::Loaded { segment, address } => {
                json!({"form": "loaded", "segment": segment, "address": address})
            }
            Entry::Raw(b) => json!({"form": "raw", "bytes": b}),
        })
        .collect();
    let mut segs = Vec::new();
    for r in fork
        .resources
        .iter()
        .filter(|r| &r.kind == b"CODE" && r.id != 0)
    {
        let d = fork.data(r);
        let mut o = json!({"id": r.id, "name": r.name_str(), "size": r.len()});
        match Segment::parse(d) {
            Ok(sg) => match sg.header {
                Header::Near {
                    first_entry_offset,
                    entry_count,
                } => {
                    o["header"] = json!({"model": "near", "first_entry_offset": first_entry_offset, "entry_count": entry_count});
                }
                Header::Far {
                    near_first,
                    near_count,
                    far_first,
                    far_count,
                    a5_reloc_offset,
                    a5_value,
                    seg_reloc_offset,
                    load_address,
                } => {
                    o["header"] = json!({"model": "far", "near_first": near_first, "near_count": near_count,
                        "far_first": far_first, "far_count": far_count, "a5_reloc_offset": a5_reloc_offset,
                        "a5_value": a5_value, "seg_reloc_offset": seg_reloc_offset, "load_address": load_address});
                }
            },
            Err(e) => o["error"] = json!(e.to_string()),
        }
        segs.push(o);
    }
    let v = json!({
        "above_a5": jt.above_a5, "below_a5": jt.below_a5, "table_size": jt.table_size,
        "table_offset": jt.table_offset, "far": jt.far, "entries": entries, "segments": segs,
    });
    emit(json_out, v, |v| {
        let mut s = format!(
            "A5 world: {} above, {} below; jump table {} bytes at A5+{}{}\n",
            kv(v, "above_a5"),
            kv(v, "below_a5"),
            kv(v, "table_size"),
            kv(v, "table_offset"),
            if v["far"] == true { " (far model)" } else { "" }
        );
        for (n, e) in v["entries"].as_array().into_iter().flatten().enumerate() {
            s += &format!(
                "  entry {n}: {} segment {} offset/address {}\n",
                kv(e, "form"),
                kv(e, "segment"),
                if e["offset"].is_null() {
                    kv(e, "address")
                } else {
                    kv(e, "offset")
                }
            );
        }
        for g in v["segments"].as_array().into_iter().flatten() {
            s += &format!(
                "  CODE {} {} bytes header {}\n",
                kv(g, "id"),
                kv(g, "size"),
                g["header"]
            );
        }
        s
    })
}
