//! Shared plumbing of the single-purpose tool `relift-zxfile`: inputs from files or
//! stdin, JSON and the one-line error exit. All format logic lives in
//! `relift-zx-formats`.

use std::io::{Read, Write};
use std::path::Path;
use std::process::ExitCode;

use clap::Parser;

/// The error type tool bodies return.
pub type BoxError = Box<dyn std::error::Error + Send + Sync>;

/// Parse the arguments of tool `name`, run `body`, and turn an error into
/// one line on stderr and exit code 1. A closed stdout is a normal end.
pub fn run<C: Parser>(name: &str, body: impl FnOnce(C) -> Result<(), BoxError>) -> ExitCode {
    let args = C::parse();
    match body(args) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) if is_broken_pipe(&*e) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("{name}: {e}");
            ExitCode::FAILURE
        }
    }
}

/// Whether `e`, or an error it wraps, is a broken pipe.
pub fn is_broken_pipe(e: &(dyn std::error::Error + 'static)) -> bool {
    let mut at = Some(e);
    while let Some(e) = at {
        if let Some(io) = e.downcast_ref::<std::io::Error>()
            && io.kind() == std::io::ErrorKind::BrokenPipe
        {
            return true;
        }
        if let Some(j) = e.downcast_ref::<serde_json::Error>()
            && j.io_error_kind() == Some(std::io::ErrorKind::BrokenPipe)
        {
            return true;
        }
        at = e.source();
    }
    false
}

/// Read an input: a file, or stdin for `-`.
///
/// # Errors
///
/// The file or stdin cannot be read.
pub fn input(path: &Path) -> Result<Vec<u8>, BoxError> {
    if path.as_os_str() == "-" {
        let mut v = Vec::new();
        std::io::stdin().read_to_end(&mut v)?;
        return Ok(v);
    }
    std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()).into())
}

/// Print a JSON value, pretty, with a trailing newline.
///
/// # Errors
///
/// Writing stdout fails.
pub fn print_json(v: &serde_json::Value) -> Result<(), BoxError> {
    let mut out = std::io::stdout().lock();
    serde_json::to_writer_pretty(&mut out, v)?;
    out.write_all(b"\n")?;
    Ok(())
}

/// Describe a file as JSON: kind, machine, and the details of its format.
///
/// # Errors
///
/// The content is none of the formats, or breaks the one it matches.
pub fn describe(bytes: &[u8], name: &str) -> Result<serde_json::Value, BoxError> {
    use relift_zx_formats::{Kind, detect, disk, rom, snapshot, tape};
    use serde_json::json;

    let d = detect(bytes, name).ok_or("not a ZX Spectrum or Amstrad CPC file")?;
    let mut v = json!({
        "kind": d.kind.name(),
        "basis": format!("{:?}", d.basis).to_lowercase(),
        "family": d.family.map(|f| format!("{f:?}").to_lowercase()),
        "machine": d.machine.map(|m| m.name()),
        "bytes": bytes.len(),
    });
    let detail = match d.kind {
        Kind::Tap | Kind::Tzx => {
            let t = if d.kind == Kind::Tap {
                tape::Tape::from_tap(bytes)?
            } else {
                tape::Tape::from_tzx(bytes)?
            };
            let (pulses, tstates) = t.totals()?;
            let version = match t.format {
                tape::TapeFormat::Tzx { major, minor } => Some(format!("{major}.{minor}")),
                tape::TapeFormat::Tap => None,
            };
            let blocks: Vec<_> = t
                .blocks
                .iter()
                .map(|b| {
                    json!({
                        "index": b.index,
                        "id": b.id.map(|i| format!("${i:02X}")),
                        "name": b.name,
                        "bytes": b.payload_len,
                        "pulses": b.pulses,
                        "tstates": b.tstates,
                        "detail": b.detail,
                    })
                })
                .collect();
            json!({
                "version": version,
                "block_count": t.blocks.len(),
                "pulses": pulses,
                "tstates": tstates,
                "clock_hz": tape::TZX_CLOCK,
                "blocks": blocks,
            })
        }
        Kind::Z80 | Kind::SnaSpectrum | Kind::SnaCpc => {
            let s = match d.kind {
                Kind::Z80 => snapshot::from_z80(bytes)?,
                Kind::SnaSpectrum => snapshot::from_sna(bytes)?,
                _ => snapshot::from_cpc_sna(bytes)?,
            };
            v["machine"] = json!(s.machine.name());
            let r = s.regs;
            let mut j = json!({
                "format": format!("{:?}", s.kind),
                "registers": {
                    "af": r.af, "bc": r.bc, "de": r.de, "hl": r.hl,
                    "af_alt": r.af_alt, "bc_alt": r.bc_alt, "de_alt": r.de_alt, "hl_alt": r.hl_alt,
                    "ix": r.ix, "iy": r.iy, "sp": r.sp, "pc": r.pc,
                    "i": r.i, "r": r.r, "iff1": r.iff1, "iff2": r.iff2, "im": r.im,
                },
                "border": s.border,
                "port_7ffd": s.port_7ffd,
                "port_1ffd": s.port_1ffd,
                "ay": s.ay.map(|a| json!({"selected": a.selected, "registers": a.regs.to_vec()})),
                "banks": s.banks.iter().map(|b| b.index).collect::<Vec<_>>(),
                "ram_bytes": s.ram_len(),
            });
            if let Some(c) = &s.cpc {
                j["cpc"] = json!({
                    "version": c.version,
                    "cpc_type": c.cpc_type,
                    "ga_pen": c.ga_pen,
                    "ga_palette": c.ga_palette.to_vec(),
                    "ga_multi": c.ga_multi,
                    "ram_config": c.ram_config,
                    "crtc_selected": c.crtc_selected,
                    "crtc_regs": c.crtc_regs.to_vec(),
                    "upper_rom": c.upper_rom,
                    "ppi": c.ppi.to_vec(),
                    "chunks": c.chunks,
                    "crtc_type": c.v3.as_ref().map(|x| x.crtc_type),
                });
            }
            j
        }
        Kind::Dsk | Kind::Edsk => {
            let dk = disk::Disk::parse(bytes)?;
            v["machine"] = json!(dk.family.machine().map(|m| m.name()));
            let weak: usize = dk
                .image
                .tracks
                .iter()
                .flat_map(|t| &t.sectors)
                .filter(|s| s.copies() > 1)
                .count();
            let sectors: usize = dk.image.tracks.iter().map(|t| t.sectors.len()).sum();
            let dir = dk.directory.as_ref().map(|files| {
                files
                    .iter()
                    .map(|f| {
                        json!({
                            "user": f.user,
                            "name": f.name,
                            "size": f.size,
                            "header": f.header.as_ref().map(|h| format!("{h:?}")),
                        })
                    })
                    .collect::<Vec<_>>()
            });
            json!({
                "extended": dk.image.extended,
                "creator": dk.image.creator(),
                "cylinders": dk.image.tracks_per_side,
                "sides": dk.image.sides,
                "layout": dk.family.name(),
                "sectors": sectors,
                "weak_sectors": weak,
                "tracks": dk.image.tracks.iter().enumerate().map(|(slot, t)| json!({
                    "cylinder": slot / usize::from(dk.image.sides),
                    "side": slot % usize::from(dk.image.sides),
                    "present": t.header.is_some() || !t.sectors.is_empty(),
                    "sectors": t.sectors.iter().map(|s| json!({
                        "chrn": [s.c, s.h, s.r, s.n],
                        "st1": s.st1,
                        "st2": s.st2,
                        "bytes": s.data.len(),
                        "copies": s.copies(),
                    })).collect::<Vec<_>>(),
                })).collect::<Vec<_>>(),
                "directory": dir,
            })
        }
        Kind::Rom => {
            let id = rom::identify(bytes);
            json!({
                "sha256": id.sha256,
                "name": id.known.map(|k| k.name),
                "machines": id.known.map(|k| k.machines.iter().map(|m| m.name()).collect::<Vec<_>>()),
            })
        }
    };
    v["details"] = detail;
    Ok(v)
}

/// Render a JSON value as indented text: objects as `key: value` lines,
/// arrays of scalars on one line, arrays of objects one line per element.
#[must_use]
pub fn render_text(v: &serde_json::Value) -> String {
    let mut out = String::new();
    text_into(&mut out, v, 0);
    out
}

fn scalar(v: &serde_json::Value) -> String {
    match v {
        serde_json::Value::String(s) => s.clone(),
        serde_json::Value::Null => "-".to_string(),
        o => o.to_string(),
    }
}

fn inline(v: &serde_json::Value) -> String {
    match v {
        serde_json::Value::Object(m) => m
            .iter()
            .map(|(k, x)| format!("{k}={}", inline(x)))
            .collect::<Vec<_>>()
            .join(" "),
        serde_json::Value::Array(a) => {
            format!("[{}]", a.iter().map(inline).collect::<Vec<_>>().join(","))
        }
        o => scalar(o),
    }
}

fn text_into(out: &mut String, v: &serde_json::Value, depth: usize) {
    let pad = "  ".repeat(depth);
    if let serde_json::Value::Object(m) = v {
        for (k, x) in m {
            match x {
                serde_json::Value::Object(_) => {
                    out.push_str(&format!("{pad}{k}:\n"));
                    text_into(out, x, depth + 1);
                }
                serde_json::Value::Array(a) if a.iter().any(serde_json::Value::is_object) => {
                    out.push_str(&format!("{pad}{k}:\n"));
                    for e in a {
                        out.push_str(&format!("{pad}  - {}\n", inline(e)));
                    }
                }
                _ => out.push_str(&format!("{pad}{k}: {}\n", inline(x))),
            }
        }
    }
}
