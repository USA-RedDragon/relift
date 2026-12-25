//! `relift-3dodisc`: print an Opera disc image's label and tree, extract a
//! file, or print an AIF executable header.

use std::path::{Path, PathBuf};
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_3do_formats::aif::EntryWord;
use relift_3do_formats::{Aif, Volume};
use relift_3do_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Show a disc image's label and tree, extract a file, or show an AIF header.
#[derive(Parser, Debug)]
#[command(
    name = "relift-3dodisc",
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
    /// Print the AIF header of a file.
    Aif {
        /// The executable.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn fourcc(t: [u8; 4]) -> String {
    t.iter()
        .map(|&c| {
            if (32..127).contains(&c) {
                c as char
            } else {
                '.'
            }
        })
        .collect()
}

fn entry_json(w: EntryWord) -> Value {
    match w {
        EntryWord::Nop => json!({"kind": "nop"}),
        EntryWord::Bl { offset, target } => {
            json!({"kind": "bl", "offset": offset, "target": target})
        }
    }
}

fn main() -> ExitCode {
    run::<Cli>("relift-3dodisc", |cli| match (cli.command, cli.image) {
        (Some(Command::Extract { image, path, out }), _) => {
            let bytes = input(&image)?;
            let data = Volume::parse(&bytes)?.read_file(&path)?;
            relift_cache::write_if_changed(&out, &data)
                .map_err(|e| format!("{}: {e}", out.display()))?;
            Ok(())
        }
        (Some(Command::Aif { file, json }), _) => aif(&file, json),
        (None, Some(p)) => disc(&p, cli.json),
        (None, None) => Err("an image path is required".into()),
    })
}

fn aif(file: &Path, as_json: bool) -> Result<(), BoxError> {
    let bytes = input(file)?;
    let a = Aif::parse(&bytes)?;
    if as_json {
        return print_json(&json!({
            "compressed": a.compressed(),
            "entry": entry_json(a.entry),
            "entry_address": a.entry_address(),
            "exit": a.exit,
            "ro_size": a.ro_size,
            "rw_size": a.rw_size,
            "debug_size": a.debug_size,
            "zero_init_size": a.zero_init_size,
            "debug_type": a.debug_type,
            "image_base": a.image_base,
            "workspace": a.workspace,
            "address_bits": a.address_bits(),
            "data_base": a.has_data_base().then_some(a.data_base),
            "trailer_bytes": a.trailer.len(),
        }));
    }
    println!("compressed: {}", a.compressed());
    match a.entry_address() {
        Some(e) => println!("entry: {e:#010x}"),
        None => println!("entry: none"),
    }
    println!("image base: {:#010x}", a.image_base);
    println!(
        "ro: {}  rw: {}  debug: {}  zero-init: {}",
        a.ro_size, a.rw_size, a.debug_size, a.zero_init_size
    );
    println!("address bits: {}", a.address_bits());
    println!("trailer: {} bytes", a.trailer.len());
    Ok(())
}

fn disc(path: &Path, as_json: bool) -> Result<(), BoxError> {
    let bytes = input(path)?;
    let v = Volume::parse(&bytes)?;
    let l = v.label();
    let tree = v.walk()?;
    if as_json {
        let files: Vec<Value> = tree
            .iter()
            .map(|(p, e)| {
                json!({"path": p, "dir": e.is_dir(), "type": fourcc(e.type_code),
                       "bytes": e.byte_count, "blocks": e.block_count, "avatars": e.avatars})
            })
            .collect();
        return print_json(&json!({
            "sectors": v.layout().name(), "name": l.name, "comment": l.comment,
            "volume_id": l.volume_id, "block_size": l.block_size,
            "block_count": l.block_count, "entries": files,
        }));
    }
    println!("label: {}", l.name);
    println!("sectors: {}  blocks: {}", v.layout().name(), l.block_count);
    for (p, e) in &tree {
        if e.is_dir() {
            println!("{p}/");
        } else {
            println!("{p}  {} bytes  {}", e.byte_count, fourcc(e.type_code));
        }
    }
    Ok(())
}
