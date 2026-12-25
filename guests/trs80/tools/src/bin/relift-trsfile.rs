//! `relift-trsfile`: print what a TRS-80 CMD, CAS, JV1, JV3 or DMK file
//! holds.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_trs80_formats::disk::{self, Sector};
use relift_trs80_formats::{Cas, Cmd, Dmk, File, Jv1, Jv3, cmd};
use relift_trs80_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect TRS-80 files.
#[derive(Parser, Debug)]
#[command(name = "relift-trsfile", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the kind, machine guess and the records, blocks or sectors.
    Info {
        /// The file, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-trsfile", |cli| match cli.command {
        Command::Info { file, json } => {
            let bytes = input(&file)?;
            let ext = file
                .extension()
                .and_then(|e| e.to_str())
                .map(str::to_ascii_lowercase);
            let f = File::parse(&bytes, ext.as_deref())
                .map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&to_json(bytes.len(), &f))
            } else {
                print_text(bytes.len(), &f)
            }
        }
    })
}

fn cmd_json(c: &Cmd) -> Value {
    json!({
        "name": c.name,
        "copyright": c.copyright,
        "transfer": c.transfer,
        "span": c.span().map(|(lo, hi)| json!([lo, hi])),
        "blocks": c.blocks.iter().map(|b| json!({ "address": b.address, "len": b.data.len() })).collect::<Vec<_>>(),
        "records": c.records.iter().map(|r| json!({
            "type": r.kind,
            "name": cmd::record_name(r.kind),
            "offset": r.offset,
            "len": r.data.len(),
        })).collect::<Vec<_>>(),
        "trailing": c.trailing,
    })
}

fn cas_json(c: &Cas) -> Value {
    json!({
        "speed": c.speed.name(),
        "content": c.content.name(),
        "name": c.name,
        "data_bit": c.data_bit,
        "byte_aligned": c.data_bit.is_multiple_of(8),
        "entry": c.entry,
        "checksums_ok": c.checksums_ok(),
        "blocks": c.blocks.iter().map(|b| json!({
            "address": b.address,
            "len": b.data.len(),
            "checksum": b.checksum,
            "checksum_ok": b.checksum_ok,
        })).collect::<Vec<_>>(),
        "level1": c.level_one.as_ref().map(|l| json!({
            "start": l.start,
            "end": l.end,
            "len": l.data.len(),
            "checksum_ok": l.checksum_ok,
        })),
        "payload": c.payload.len(),
    })
}

fn sector_json(s: &Sector) -> Value {
    json!({
        "track": s.track,
        "side": s.side,
        "sector": s.sector,
        "id_track": s.id_track,
        "id_side": s.id_side,
        "size_code": s.size_code,
        "len": s.data.len(),
        "double_density": s.double_density,
        "dam": s.dam.byte(),
        "id_crc_ok": s.id_crc_ok,
        "data_crc_ok": s.data_crc_ok,
        "offset": s.offset,
    })
}

fn disk_json(sectors: &[Sector], extra: Value) -> Value {
    let s = disk::summary(sectors);
    json!({
        "tracks": s.tracks,
        "sides": s.sides,
        "sector_count": s.sectors,
        "single_density": s.single_density,
        "double_density": s.double_density,
        "crc_errors": s.crc_errors,
        "deleted": s.deleted,
        "format": extra,
        "sectors": sectors.iter().map(sector_json).collect::<Vec<_>>(),
    })
}

fn jv1_json(d: &Jv1) -> Value {
    disk_json(
        &d.sectors,
        json!({ "tracks": d.tracks, "standard_tracks": d.standard_tracks() }),
    )
}

fn jv3_json(d: &Jv3) -> Value {
    disk_json(
        &d.sectors,
        json!({
            "write_protected": d.write_protected(),
            "non_ibm": d.non_ibm,
            "header_blocks": d.blocks.iter().map(|b| json!({
                "offset": b.offset,
                "write_protect": b.write_protect,
                "used": b.used,
            })).collect::<Vec<_>>(),
        }),
    )
}

fn dmk_json(d: &Dmk) -> Value {
    let h = &d.header;
    disk_json(
        &d.sectors,
        json!({
            "write_protect": h.write_protect,
            "tracks": h.tracks,
            "track_len": h.track_len,
            "options": h.options,
            "sides": h.sides(),
            "idams": d.idams.len(),
            "bad_pointers": d.bad_pointers,
        }),
    )
}

fn to_json(len: usize, f: &File) -> Value {
    let body = match f {
        File::Cmd(c) => cmd_json(c),
        File::Cas(c) => cas_json(c),
        File::Jv1(d) => jv1_json(d),
        File::Jv3(d) => jv3_json(d),
        File::Dmk(d) => dmk_json(d),
    };
    json!({
        "file_bytes": len,
        "kind": f.kind().name(),
        "machine": f.machine().name(),
        f.kind().name(): body,
    })
}

fn ok(b: bool) -> &'static str {
    if b { "ok" } else { "BAD" }
}

fn print_text(len: usize, f: &File) -> Result<(), BoxError> {
    let mut out = std::io::stdout().lock();
    writeln!(out, "kind: {} ({len} bytes)", f.kind().name())?;
    writeln!(out, "machine: {}", f.machine().name())?;
    match f {
        File::Cmd(c) => {
            if let Some(n) = &c.name {
                writeln!(out, "name: {n}")?;
            }
            for b in &c.blocks {
                writeln!(out, "block: ${:04X}, {} bytes", b.address, b.data.len())?;
            }
            match c.transfer {
                Some(t) => writeln!(out, "transfer: ${t:04X}")?,
                None => writeln!(out, "transfer: none")?,
            }
        }
        File::Cas(c) => {
            writeln!(out, "speed: {}", c.speed.name())?;
            writeln!(out, "content: {}", c.content.name())?;
            if !c.data_bit.is_multiple_of(8) {
                writeln!(out, "bits: not byte aligned (data at bit {})", c.data_bit)?;
            }
            if let Some(n) = &c.name {
                writeln!(out, "name: {n}")?;
            }
            for b in &c.blocks {
                writeln!(
                    out,
                    "block: ${:04X}, {} bytes, checksum {}",
                    b.address,
                    b.data.len(),
                    ok(b.checksum_ok)
                )?;
            }
            if let Some(e) = c.entry {
                writeln!(out, "entry: ${e:04X}")?;
            }
            if let Some(l) = &c.level_one {
                writeln!(
                    out,
                    "level1: ${:04X}-${:04X}, {} bytes, checksum {}",
                    l.start,
                    l.end,
                    l.data.len(),
                    ok(l.checksum_ok)
                )?;
            }
        }
        File::Jv1(_) | File::Jv3(_) | File::Dmk(_) => {
            let s = disk::summary(f.sectors());
            writeln!(
                out,
                "geometry: {} tracks, {} sides, {} sectors ({} single density, {} double density)",
                s.tracks, s.sides, s.sectors, s.single_density, s.double_density
            )?;
            writeln!(out, "crc errors: {}", s.crc_errors)?;
            writeln!(out, "deleted data marks: {}", s.deleted)?;
            if let File::Jv3(d) = f {
                writeln!(out, "write protected: {}", d.write_protected())?;
            }
            if let File::Dmk(d) = f {
                writeln!(
                    out,
                    "idams: {}, bad pointers: {}",
                    d.idams.len(),
                    d.bad_pointers
                )?;
            }
        }
    }
    Ok(())
}
