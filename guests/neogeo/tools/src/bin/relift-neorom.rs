//! `relift-neorom`: print the layout of a Neo Geo cartridge set (a `.neo`
//! container or a folder of loose ROMs) or of a Neo Geo CD (a cue sheet).

use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_neogeo_formats::{Cue, Ipl, LooseSet, NeoHeader, Role, Set};
use relift_neogeo_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect Neo Geo cartridge sets and discs. Encrypted or protected sets
/// are refused: relift only accepts decrypted data.
#[derive(Parser, Debug)]
#[command(name = "relift-neorom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the set or disc layout.
    Info {
        /// A `.neo` file (or - for stdin), a `.cue` file, or a folder of
        /// loose ROM files named by role (p1, s1, m1, v1, c1, c2, ...).
        path: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-neorom", |cli| match cli.command {
        Command::Info { path, json } => {
            let v = describe(&path).map_err(|e| format!("{}: {e}", path.display()))?;
            if json { print_json(&v) } else { print_text(&v) }
        }
    })
}

fn describe(path: &Path) -> Result<Value, BoxError> {
    if path.is_dir() {
        return Ok(set_json(&load_dir(path)?, None));
    }
    let is_cue = path
        .extension()
        .is_some_and(|e| e.eq_ignore_ascii_case("cue"));
    if is_cue {
        return disc_json(path);
    }
    let bytes = input(path)?;
    let (h, set) = NeoHeader::set(&bytes)?;
    Ok(set_json(&set, Some(&h)))
}

fn load_dir(dir: &Path) -> Result<Set, BoxError> {
    let mut l = LooseSet::new();
    let mut names: Vec<_> = std::fs::read_dir(dir)?
        .collect::<Result<Vec<_>, _>>()?
        .into_iter()
        .filter(|e| e.path().is_file())
        .collect();
    names.sort_by_key(std::fs::DirEntry::file_name);
    for e in names {
        let name = e.file_name().to_string_lossy().into_owned();
        if let Ok(role) = Role::from_name(&name) {
            l.add(role, std::fs::read(e.path())?);
        }
    }
    Ok(l.build()?)
}

fn set_json(s: &Set, h: Option<&NeoHeader>) -> Value {
    let mut v = json!({
        "kind": "cartridge",
        "source": s.source.name(),
        "p_order": s.p_order.name(),
        "sizes": {
            "p": s.p.len(),
            "s": s.s.len(),
            "m1": s.m1.len(),
            "v": s.v.iter().map(Vec::len).collect::<Vec<_>>(),
            "c": s.c.len(),
        },
        "program": {
            "stack": s.program.stack,
            "entry": s.program.entry,
            "ngh": s.program.ngh,
        },
    });
    if let Some(h) = h {
        v["neo"] = json!({
            "name": h.name,
            "manufacturer": h.manufacturer,
            "year": h.year,
            "genre": h.genre,
            "screenshot": h.screenshot,
            "ngh": h.ngh,
        });
    }
    v
}

fn disc_json(cue_path: &Path) -> Result<Value, BoxError> {
    let text = String::from_utf8_lossy(&input(cue_path)?).into_owned();
    let cue = Cue::parse(&text)?;
    let track = cue.data_track().ok_or("the cue sheet has no data track")?;
    let dir = cue_path.parent().unwrap_or(Path::new("."));
    let bin = std::fs::read(dir.join(&track.file)).map_err(|e| format!("{}: {e}", track.file))?;
    let ipl = Ipl::from_track(track, &bin)?;
    Ok(json!({
        "kind": "disc",
        "tracks": cue.tracks.len(),
        "data_track": { "number": track.number, "file": track.file, "start": track.start },
        "ipl": ipl.entries.iter().map(|e| json!({
            "file": e.file, "bank": e.bank, "offset": e.offset,
        })).collect::<Vec<_>>(),
    }))
}

fn print_text(v: &Value) -> Result<(), BoxError> {
    let mut o = std::io::stdout().lock();
    if v["kind"] == "disc" {
        writeln!(
            o,
            "neo geo cd: {} tracks, data track {} in {}",
            v["tracks"], v["data_track"]["number"], v["data_track"]["file"]
        )?;
        for e in v["ipl"].as_array().into_iter().flatten() {
            let off = e["offset"].as_u64().unwrap_or(0);
            writeln!(
                o,
                "ipl: {} bank {} offset ${off:X}",
                e["file"].as_str().unwrap_or(""),
                e["bank"]
            )?;
        }
        return Ok(());
    }
    writeln!(
        o,
        "neo geo cartridge ({}), P order {}",
        v["source"].as_str().unwrap_or(""),
        v["p_order"].as_str().unwrap_or("")
    )?;
    if let Some(n) = v.get("neo") {
        writeln!(
            o,
            "name: {} ({}, {})",
            n["name"].as_str().unwrap_or(""),
            n["manufacturer"].as_str().unwrap_or(""),
            n["year"]
        )?;
    }
    let z = &v["sizes"];
    writeln!(
        o,
        "sizes: P {} S {} M1 {} V {} C {}",
        z["p"], z["s"], z["m1"], z["v"], z["c"]
    )?;
    let p = &v["program"];
    writeln!(
        o,
        "program: stack ${:08X} entry ${:08X} ngh ${:04X}",
        p["stack"].as_u64().unwrap_or(0),
        p["entry"].as_u64().unwrap_or(0),
        p["ngh"].as_u64().unwrap_or(0)
    )?;
    Ok(())
}
