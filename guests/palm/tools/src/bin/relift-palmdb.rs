//! `relift-palmdb`: print the header, records, resources, 68k app
//! resources, bitmap families and fonts of a Palm OS database (`.pdb`,
//! `.prc`, `.pqa`), and write a bitmap as a PNG.

use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_palm_formats::bitmap::Entry;
use relift_palm_formats::{
    App, Attributes, Bitmap, Code0, Data0, Database, Family, FourCc, JumpEntry, Kind, Layout,
    PqaHeader, app,
};
use relift_palm_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect Palm OS databases.
#[derive(Parser, Debug)]
#[command(name = "relift-palmdb", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the header and layout.
    Info {
        /// The database, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// List the records of a record database.
    Records {
        /// The database, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// List the resources of a resource database.
    Resources {
        /// The database, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// List the bitmap families (`Tbmp`, `tAIB`) and their members.
    Bitmaps {
        /// The database, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// Write one bitmap of a family as a PNG (RGBA, the transparent colour
    /// clear): the member drawn at --depth and --density, or --member.
    Bitmap {
        /// The database, or - for stdin.
        file: PathBuf,
        /// The resource type, such as Tbmp or tAIB.
        kind: String,
        /// The resource id.
        id: u16,
        /// The PNG to write.
        #[arg(long)]
        out: PathBuf,
        /// The member's index in the family, the dummy not counted.
        #[arg(long, conflicts_with_all = ["depth", "density"])]
        member: Option<usize>,
        /// The window depth to choose for.
        #[arg(long, default_value_t = 16)]
        depth: u8,
        /// The window density to choose for.
        #[arg(long, default_value_t = 72)]
        density: u16,
    },
    /// List the fonts (`NFNT`, `nfnt`) and their metrics.
    Fonts {
        /// The database, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// Print an application's code 0, segments, pref 0 and data 0.
    Code {
        /// The database, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// Discover the code: functions by bank and offset, trap call sites
    /// and the transfers discovery could not resolve.
    Functions {
        /// The database, or - for stdin.
        file: PathBuf,
        /// Walk ARM resources as ARMv4T instead of ARMv5TE.
        #[arg(long)]
        v4t: bool,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn load(file: &Path) -> Result<(Vec<u8>, Database), BoxError> {
    let b = input(file)?;
    let db = Database::parse(&b).map_err(|e| format!("{}: {e}", file.display()))?;
    Ok((b, db))
}

fn main() -> ExitCode {
    run::<Cli>("relift-palmdb", |cli| match cli.command {
        Command::Info { file, json } => {
            let (b, db) = load(&file)?;
            let layout = Database::layout(&b)?;
            let v = info(&db, &layout, b.len());
            if json { print_json(&v) } else { text_info(&v) }
        }
        Command::Records { file, json } => {
            let (_, db) = load(&file)?;
            if db.header.attributes.has(Attributes::RESOURCE_DB) {
                return Err(
                    format!("{}: a resource database has no records", file.display()).into(),
                );
            }
            let v: Vec<Value> = db
                .records()
                .iter()
                .enumerate()
                .map(|(i, r)| {
                    json!({
                        "index": i,
                        "unique_id": r.unique_id,
                        "category": r.attributes.category(),
                        "flags": r.attributes.names(),
                        "size": r.data.len(),
                    })
                })
                .collect();
            if json {
                print_json(&Value::Array(v))
            } else {
                let mut o = std::io::stdout().lock();
                for r in &v {
                    writeln!(
                        o,
                        "{:>5} id {:#08x} cat {:>2} {:>7} bytes {}",
                        r["index"].as_u64().unwrap_or(0),
                        r["unique_id"].as_u64().unwrap_or(0),
                        r["category"].as_u64().unwrap_or(0),
                        r["size"].as_u64().unwrap_or(0),
                        flags(&r["flags"])
                    )?;
                }
                Ok(())
            }
        }
        Command::Resources { file, json } => {
            let (_, db) = load(&file)?;
            let v: Vec<Value> = db
                .resources()
                .iter()
                .map(|r| json!({"type": r.kind.to_string(), "id": r.id, "size": r.data.len()}))
                .collect();
            if json {
                print_json(&Value::Array(v))
            } else {
                let mut o = std::io::stdout().lock();
                for r in &v {
                    writeln!(
                        o,
                        "{} {:>5} {:>7} bytes",
                        r["type"].as_str().unwrap_or(""),
                        r["id"].as_u64().unwrap_or(0),
                        r["size"].as_u64().unwrap_or(0)
                    )?;
                }
                Ok(())
            }
        }
        Command::Bitmaps { file, json } => {
            let (_, db) = load(&file)?;
            let fams = app::bitmaps(&db)
                .map_err(|(k, id, e)| format!("{}: {k} {id}: {e}", file.display()))?;
            let v: Vec<Value> = fams
                .iter()
                .map(|(k, id, f)| json!({"type": k.to_string(), "id": id, "members": members(f)}))
                .collect();
            if json {
                print_json(&Value::Array(v))
            } else {
                let mut o = std::io::stdout().lock();
                for f in &v {
                    writeln!(o, "{} {}", f["type"].as_str().unwrap_or(""), f["id"])?;
                    for m in f["members"].as_array().into_iter().flatten() {
                        if m["dummy"].as_bool() == Some(true) {
                            writeln!(o, "  dummy (end of the low-density chain)")?;
                            continue;
                        }
                        writeln!(
                            o,
                            "  v{} {}x{} {} bpp density {} {} {}",
                            m["version"],
                            m["width"],
                            m["height"],
                            m["depth"],
                            m["density"],
                            m["compression"].as_str().unwrap_or(""),
                            flags(&m["flags"])
                        )?;
                    }
                }
                Ok(())
            }
        }
        Command::Bitmap {
            file,
            kind,
            id,
            out,
            member,
            depth,
            density,
        } => {
            let (_, db) = load(&file)?;
            let k = fourcc(&kind)?;
            let r = db
                .resource(k, id)
                .ok_or_else(|| format!("{}: no resource {kind} {id}", file.display()))?;
            let fam = Family::parse(&r.data)
                .map_err(|e| format!("{}: {kind} {id}: {e}", file.display()))?;
            let bm: &Bitmap = match member {
                Some(i) => fam
                    .bitmaps()
                    .nth(i)
                    .ok_or_else(|| format!("{kind} {id} has no member {i}"))?,
                None => fam
                    .best(depth, density)
                    .ok_or_else(|| format!("{kind} {id} has no bitmap"))?,
            };
            let rgba = bm.rgba().map_err(|e| format!("{kind} {id}: {e}"))?;
            write_png(&out, u32::from(bm.width), u32::from(bm.height), &rgba)
        }
        Command::Fonts { file, json } => {
            let (_, db) = load(&file)?;
            let fonts = app::fonts(&db)
                .map_err(|(k, id, e)| format!("{}: {k} {id}: {e}", file.display()))?;
            let v: Vec<Value> = fonts
                .iter()
                .map(|(k, id, f)| {
                    json!({
                        "type": k.to_string(),
                        "id": id,
                        "font_type": f.font_type,
                        "first_char": f.first_char,
                        "last_char": f.last_char,
                        "max_width": f.max_width,
                        "height": f.f_rect_height,
                        "ascent": f.ascent,
                        "descent": f.descent,
                        "leading": f.leading,
                        "glyphs": f.count(),
                        "missing": f.widths.iter().filter(|w| w.width < 0).count(),
                        "densities": f.strikes.iter().map(|s| s.density).collect::<Vec<_>>(),
                    })
                })
                .collect();
            if json {
                print_json(&Value::Array(v))
            } else {
                let mut o = std::io::stdout().lock();
                for f in &v {
                    writeln!(
                        o,
                        "{} {}: chars {}..{}, height {} (ascent {}, descent {}), max width {}, {} missing, densities {}",
                        f["type"].as_str().unwrap_or(""),
                        f["id"],
                        f["first_char"],
                        f["last_char"],
                        f["height"],
                        f["ascent"],
                        f["descent"],
                        f["max_width"],
                        f["missing"],
                        f["densities"]
                    )?;
                }
                Ok(())
            }
        }
        Command::Code { file, json } => {
            let (_, db) = load(&file)?;
            let app = App::read(&db).map_err(|e| format!("{}: {e}", file.display()))?;
            let v = code(&app)?;
            if json { print_json(&v) } else { text_code(&v) }
        }
        Command::Functions { file, v4t, json } => {
            let (_, db) = load(&file)?;
            let mut config = relift_palm_analyze::Config::default();
            if v4t {
                config.arm = relift_palm_analyze::arm::Profile::V4t;
            }
            let r = relift_palm_analyze::analyze(&db, config)
                .map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                let mut v = r.to_json();
                v["summary"] = Value::String(r.summary());
                print_json(&v)
            } else {
                text_functions(&r)
            }
        }
    })
}

fn text_functions(r: &relift_palm_analyze::Report) -> Result<(), BoxError> {
    let mut out = std::io::stdout().lock();
    for ((bank, off), f) in &r.functions {
        let origins: Vec<String> = f.origins.iter().map(|o| o.name()).collect();
        let state = if f.thumb { " thumb" } else { "" };
        writeln!(
            out,
            "{} {off:#06x} size {}{state} {}",
            bank.name(),
            f.size,
            origins.join(",")
        )?;
    }
    for t in r.trap_words() {
        let n = r.traps.iter().filter(|s| s.trap == t).count();
        let name = relift_palm_analyze::traps::name(t).unwrap_or("-");
        writeln!(out, "trap {t:04X} {name} sites {n}")?;
    }
    for u in &r.unresolved {
        writeln!(
            out,
            "unresolved {} {:#06x} {}",
            u.bank.name(),
            u.offset,
            u.shape
        )?;
    }
    writeln!(out, "{}", r.summary())?;
    Ok(())
}

fn fourcc(s: &str) -> Result<FourCc, BoxError> {
    let b: [u8; 4] = s
        .as_bytes()
        .try_into()
        .map_err(|_| format!("a resource type is four characters, not {s:?}"))?;
    Ok(FourCc::new(&b))
}

fn members(f: &Family) -> Vec<Value> {
    f.entries
        .iter()
        .map(|e| match e {
            Entry::Dummy { .. } => json!({"dummy": true}),
            Entry::Bitmap(b) => json!({
                "version": b.version,
                "width": b.width,
                "height": b.height,
                "depth": b.depth().ok(),
                "density": b.density,
                "compression": b.compression().ok().map(|c| c.name()),
                "flags": b.flags.names(),
                "color_table": b.color_table.as_ref().map(Vec::len),
                "transparent": b.transparent_pixel(),
            }),
        })
        .collect()
}

fn write_png(path: &Path, width: u32, height: u32, rgba: &[u8]) -> Result<(), BoxError> {
    let mut bytes = Vec::new();
    {
        let mut enc = png::Encoder::new(&mut bytes, width, height);
        enc.set_color(png::ColorType::Rgba);
        enc.set_depth(png::BitDepth::Eight);
        let mut w = enc.write_header()?;
        w.write_image_data(rgba)?;
    }
    relift_cache::write_if_changed(path, &bytes).map_err(|e| format!("{}: {e}", path.display()))?;
    Ok(())
}

fn flags(v: &Value) -> String {
    v.as_array()
        .map(|a| {
            a.iter()
                .filter_map(Value::as_str)
                .collect::<Vec<_>>()
                .join(",")
        })
        .unwrap_or_default()
}

fn date(d: relift_palm_formats::PalmDate) -> Value {
    json!({
        "raw": d.0,
        "epoch": d.epoch().map(|e| match e {
            relift_palm_formats::Epoch::Palm1904 => "1904",
            relift_palm_formats::Epoch::Unix1970 => "1970",
        }),
        "utc": d.text(),
    })
}

fn info(db: &Database, layout: &Layout, len: usize) -> Value {
    let h = &db.header;
    let pqa = (db.kind() == Kind::Pqa)
        .then(|| {
            db.app_info
                .as_deref()
                .and_then(|a| PqaHeader::parse(a).ok())
        })
        .flatten()
        .map(|(p, _)| {
            json!({
                "header_version": p.header_version,
                "encoding_version": p.encoding_version,
                "version": p.version_text(),
                "title": p.title_text(),
                "icon_bytes": p.icon.len(),
                "small_icon_bytes": p.small_icon.len(),
                "icons": p.icons().ok().map(|(big, small)| json!({
                    "icon": big.as_ref().map(members),
                    "small_icon": small.as_ref().map(members),
                })),
            })
        });
    json!({
        "name": h.name_text(),
        "kind": db.kind().name(),
        "type": h.kind.to_string(),
        "creator": h.creator.to_string(),
        "attributes": h.attributes.0,
        "flags": h.attributes.names(),
        "version": h.version,
        "created": date(h.created),
        "modified": date(h.modified),
        "backed_up": date(h.backed_up),
        "modification_number": h.modification_number,
        "unique_id_seed": h.unique_id_seed,
        "entries": db.entries.len(),
        "app_info_bytes": layout.app_info.map(|s| s.len),
        "sort_info_bytes": layout.sort_info.map(|s| s.len),
        "gap": layout.gap,
        "file_bytes": len,
        "pqa": pqa,
    })
}

fn text_info(v: &Value) -> Result<(), BoxError> {
    let mut o = std::io::stdout().lock();
    writeln!(o, "name: {}", v["name"].as_str().unwrap_or(""))?;
    writeln!(
        o,
        "kind: {} (type '{}', creator '{}')",
        v["kind"].as_str().unwrap_or(""),
        v["type"].as_str().unwrap_or(""),
        v["creator"].as_str().unwrap_or("")
    )?;
    writeln!(
        o,
        "attributes: {:#06x} {}",
        v["attributes"].as_u64().unwrap_or(0),
        flags(&v["flags"])
    )?;
    writeln!(o, "version: {}", v["version"])?;
    for k in ["created", "modified", "backed_up"] {
        writeln!(
            o,
            "{k}: {} (epoch {})",
            v[k]["utc"].as_str().unwrap_or(""),
            v[k]["epoch"].as_str().unwrap_or("-")
        )?;
    }
    writeln!(o, "modification number: {}", v["modification_number"])?;
    writeln!(o, "entries: {}", v["entries"])?;
    writeln!(
        o,
        "app info: {} bytes",
        v["app_info_bytes"].as_u64().unwrap_or(0)
    )?;
    writeln!(
        o,
        "sort info: {} bytes",
        v["sort_info_bytes"].as_u64().unwrap_or(0)
    )?;
    if let Some(p) = v["pqa"].as_object() {
        writeln!(
            o,
            "pqa: title {}, version {}, encoding {}",
            p["title"].as_str().unwrap_or(""),
            p["version"].as_str().unwrap_or(""),
            p["encoding_version"]
        )?;
    }
    Ok(())
}

fn jump(e: &JumpEntry) -> Value {
    match *e {
        JumpEntry::Unloaded { offset, segment } => {
            json!({"form": "unloaded", "segment": segment, "offset": offset})
        }
        JumpEntry::Loaded { segment, target } => {
            json!({"form": "loaded", "segment": segment, "target": target})
        }
        JumpEntry::Other(b) => json!({"form": "other", "bytes": b.to_vec()}),
    }
}

fn code0(c: &Code0) -> Value {
    json!({
        "above_a5": c.above_a5,
        "below_a5": c.below_a5,
        "jump_table": c.jump_table.as_ref().map(|t| json!({
            "a5_offset": t.a5_offset,
            "entries": t.entries.iter().map(jump).collect::<Vec<_>>(),
        })),
    })
}

fn data0(d: &Data0, c: Option<&Code0>) -> Value {
    let image = c
        .and_then(|c| d.image(c.below_a5, c.above_a5).ok())
        .map(|i| i.len());
    json!({
        "blocks": d.blocks.iter().map(|b| json!({
            "a5_offset": b.a5_offset,
            "bytes": b.data.len(),
            "stored": b.stream.len(),
        })).collect::<Vec<_>>(),
        "xref_bytes": d.xrefs.len(),
        "image_bytes": image,
    })
}

fn code(a: &App) -> Result<Value, BoxError> {
    Ok(json!({
        "code0": a.code0.as_ref().map(code0),
        "segments": a.segments.iter().map(|(id, n)| json!({"id": id, "size": n})).collect::<Vec<_>>(),
        "data0": a.data0.as_ref().map(|d| data0(d, a.code0.as_ref())),
        "pref": a.pref.map(|p| json!({
            "priority": p.priority,
            "stack_size": p.stack_size,
            "minimum_heap": p.minimum_heap,
        })),
        "version": a.version,
        "name": a.name,
        "icons": a.icons,
        "bitmaps": a.bitmaps,
        "fonts": a.fonts.iter().map(|(k, id)| json!({"type": k.to_string(), "id": id})).collect::<Vec<_>>(),
        "rloc": a.rloc,
        "arm": a.arm.iter().map(|(k, id, n)| json!({"type": k.to_string(), "id": id, "size": n})).collect::<Vec<_>>(),
    }))
}

fn text_code(v: &Value) -> Result<(), BoxError> {
    let mut o = std::io::stdout().lock();
    if let Some(c) = v["code0"].as_object() {
        writeln!(
            o,
            "code 0: above A5 {} bytes, below A5 {} bytes",
            c["above_a5"], c["below_a5"]
        )?;
        if let Some(t) = c["jump_table"].as_object() {
            let entries = t["entries"].as_array().cloned().unwrap_or_default();
            writeln!(
                o,
                "jump table: {} entries at A5+{}",
                entries.len(),
                t["a5_offset"]
            )?;
            for (i, e) in entries.iter().enumerate() {
                match e["form"].as_str() {
                    Some("unloaded") => writeln!(
                        o,
                        "  {i}: segment {} offset {:#x}",
                        e["segment"],
                        e["offset"].as_u64().unwrap_or(0)
                    )?,
                    Some("loaded") => writeln!(
                        o,
                        "  {i}: segment {} at {:#010x}",
                        e["segment"],
                        e["target"].as_u64().unwrap_or(0)
                    )?,
                    _ => writeln!(o, "  {i}: {}", e["bytes"])?,
                }
            }
        }
    } else {
        writeln!(o, "code 0: none")?;
    }
    for s in v["segments"].as_array().into_iter().flatten() {
        writeln!(o, "code {}: {} bytes", s["id"], s["size"])?;
    }
    if let Some(p) = v["pref"].as_object() {
        writeln!(
            o,
            "pref 0: priority {}, stack {} bytes, minimum heap {} bytes",
            p["priority"], p["stack_size"], p["minimum_heap"]
        )?;
    }
    if let Some(d) = v["data0"].as_object() {
        for b in d["blocks"].as_array().into_iter().flatten() {
            writeln!(
                o,
                "data 0 block: A5{:+} {} bytes ({} stored)",
                b["a5_offset"].as_i64().unwrap_or(0),
                b["bytes"],
                b["stored"]
            )?;
        }
        writeln!(o, "data 0 xrefs: {} bytes", d["xref_bytes"])?;
    }
    if let Some(n) = v["name"].as_str() {
        writeln!(o, "tAIN: {n}")?;
    }
    if let Some(n) = v["version"].as_str() {
        writeln!(o, "tver: {n}")?;
    }
    for a in v["arm"].as_array().into_iter().flatten() {
        writeln!(
            o,
            "{} {}: {} bytes",
            a["type"].as_str().unwrap_or(""),
            a["id"],
            a["size"]
        )?;
    }
    Ok(())
}
