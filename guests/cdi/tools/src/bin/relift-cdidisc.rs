//! `relift-cdidisc`: print a CD-i disc image's label, path table and tree,
//! extract a file, or list the OS-9 modules of a file.

use std::path::{Path, PathBuf};
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_cdi_formats::{Image, Modules, Volume};
use relift_cdi_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Show a disc image's label and tree, extract a file, or list modules.
#[derive(Parser, Debug)]
#[command(
    name = "relift-cdidisc",
    version,
    args_conflicts_with_subcommands = true
)]
struct Cli {
    #[command(subcommand)]
    command: Option<Command>,
    /// The disc image.
    #[arg(required = true)]
    image: Option<PathBuf>,
    /// Print JSON.
    #[arg(long)]
    json: bool,
    /// Check every sector's header and error detection code.
    #[arg(long)]
    verify: bool,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Copy one file out of an image.
    Extract {
        /// The disc image.
        image: PathBuf,
        /// The path inside the image.
        path: String,
        /// The output file.
        out: PathBuf,
    },
    /// List the OS-9 modules of a file with their parity and CRC checks.
    Modules {
        /// The file.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|c| format!("{c:02x}")).collect()
}

fn main() -> ExitCode {
    run::<Cli>("relift-cdidisc", |cli| match (cli.command, cli.image) {
        (Some(Command::Extract { image, path, out }), _) => {
            let bytes = input(&image)?;
            let data = Volume::parse(&bytes)?.read_file(&path)?;
            relift_cache::write_if_changed(&out, &data)
                .map_err(|e| format!("{}: {e}", out.display()))?;
            Ok(())
        }
        (Some(Command::Modules { file, json }), _) => modules(&file, json),
        (None, Some(p)) => disc(&p, cli.json, cli.verify),
        (None, None) => Err("an image path is required".into()),
    })
}

fn modules(file: &Path, as_json: bool) -> Result<(), BoxError> {
    let bytes = input(file)?;
    let ms = Modules::parse(&bytes)?;
    if as_json {
        let list: Vec<Value> = ms
            .modules
            .iter()
            .map(|m| {
                json!({
                    "offset": m.offset, "name": m.name, "type": m.kind.name(),
                    "type_code": m.kind.code(), "size": m.size, "lang": m.lang,
                    "attr": m.attr, "rev": m.rev, "edition": m.edition,
                    "owner": m.owner, "access": m.access,
                    "parity": m.parity, "parity_ok": m.parity_ok,
                    "crc": m.crc, "crc_ok": m.crc_ok,
                    "exec": m.exec, "excpt": m.excpt, "mem": m.mem,
                    "stack": m.stack, "idata": m.idata, "irefs": m.irefs,
                })
            })
            .collect();
        return print_json(&json!({"modules": list, "trailer_bytes": ms.trailer.len()}));
    }
    for m in &ms.modules {
        println!(
            "{:#08x}  {}  {}  size {}  rev {} ed {}  parity {}  crc {}",
            m.offset,
            m.name,
            m.kind.name(),
            m.size,
            m.rev,
            m.edition,
            if m.parity_ok { "ok" } else { "BAD" },
            if m.crc_ok { "ok" } else { "BAD" },
        );
        if let Some(e) = m.exec {
            println!(
                "    exec {e:#x}  mem {}  stack {}",
                m.mem.map_or("-".to_owned(), |v| v.to_string()),
                m.stack.map_or("-".to_owned(), |v| v.to_string()),
            );
        }
    }
    println!("trailer: {} bytes", ms.trailer.len());
    Ok(())
}

fn disc(path: &Path, as_json: bool, verify: bool) -> Result<(), BoxError> {
    let bytes = input(path)?;
    let v = Volume::parse(&bytes)?;
    let l = v.label();
    let tree = v.walk()?;
    let check = verify
        .then(|| Image::new(&bytes).map(|i| i.verify()))
        .transpose()?;
    if as_json {
        let files: Vec<Value> = tree
            .iter()
            .map(|(p, e)| {
                json!({"path": p, "dir": e.is_dir(), "block": e.block, "size": e.size,
                       "hidden": e.is_hidden(), "cdda": e.is_cdda(),
                       "attributes": e.attributes, "owner": e.owner,
                       "file_number": e.file_number, "interleave": e.interleave})
            })
            .collect();
        let dirs: Vec<Value> = v
            .path_table()
            .iter()
            .map(|d| json!({"number": d.number, "parent": d.parent, "block": d.block, "name": d.name}))
            .collect();
        let mut out = json!({
            "sectors": v.layout().name(), "record_type": l.record_type,
            "version": l.version, "system_id": l.system_id, "volume_id": l.volume_id,
            "volume_blocks": l.volume_blocks, "block_size": l.block_size,
            "album_volumes": l.album_volumes, "album_sequence": l.album_sequence,
            "album_id": l.album_id, "publisher_id": l.publisher_id,
            "preparer_id": l.preparer_id, "application_id": l.application_id,
            "copyright_file": l.copyright_file, "abstract_file": l.abstract_file,
            "bibliographic_file": l.bibliographic_file,
            "created": hex(&l.created), "modified": hex(&l.modified),
            "expires": hex(&l.expires), "effective": hex(&l.effective),
            "path_table_size": l.path_table_size, "path_table_block": l.path_table_block,
            "path_table": dirs, "entries": files,
        });
        if let Some(c) = &check {
            out["verify"] = json!({
                "sectors": c.sectors, "bad_headers": c.bad_headers,
                "bad_edc": c.bad_edc, "form2": c.form2, "first_bad": c.first_bad,
            });
        }
        return print_json(&out);
    }
    println!("volume: {}", l.volume_id);
    println!("system: {}", l.system_id);
    println!("application: {}", l.application_id);
    println!(
        "sectors: {}  blocks: {}  path table: {} bytes at {}",
        v.layout().name(),
        l.volume_blocks,
        l.path_table_size,
        l.path_table_block
    );
    for d in v.path_table() {
        println!(
            "dir {}: parent {} block {} {:?}",
            d.number, d.parent, d.block, d.name
        );
    }
    for (p, e) in &tree {
        if e.is_dir() {
            println!("{p}/");
        } else {
            println!("{p}  {} bytes  file {}", e.size, e.file_number);
        }
    }
    if let Some(c) = check {
        println!(
            "verify: {} sectors, {} bad headers, {} bad error codes, {} in form 2",
            c.sectors, c.bad_headers, c.bad_edc, c.form2
        );
    }
    Ok(())
}
