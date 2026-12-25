//! `relift-ticalc`: describe a TI calculator file or ROM dump, and list the
//! file kinds the reader knows.

use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_ticalc_formats::flash::{FlashFile, Payload};
use relift_ticalc_formats::mfile::{self, MFile};
use relift_ticalc_formats::zfile::{self, Body, ZFile};
use relift_ticalc_formats::{File, Model, Rom, has_signature, parse_file};
use relift_ticalc_tools::{input, print_json, run};
use serde_json::{Value, json};

/// Inspect TI calculator files and ROM dumps.
#[derive(Parser, Debug)]
#[command(name = "relift-ticalc", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Describe a variable file, group, backup, flash file or ROM dump.
    Info {
        /// The file, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
        /// For a ROM dump: use this model instead of detecting one (`ti83`, `ti84pce`, `v200`, ...).
        #[arg(long)]
        model: Option<String>,
        /// Fail on a checksum mismatch instead of reporting it.
        #[arg(long)]
        strict: bool,
    },
    /// List the file kinds and the ROM models.
    Kinds,
}

const KINDS: &[(&str, &str, &str)] = &[
    ("z80-var", "**TI83**", "83p 83n 83l 83m 83s 83g 83b"),
    (
        "z80-var",
        "**TI83F*",
        "8xp 8xv 8xg 8xn 8xl 8xm 8xs 8xy 8xi 8xd 8xc 8xt 8xw 8xz 8xb",
    ),
    ("m68k-var", "**TI89**", "89p 89z 89t 89f 89g 89s 89e"),
    ("m68k-var", "**TI92P*", "9xp 9xz 9xt 9xf 9xg 9xs 9xe"),
    ("m68k-var", "**TI92**", "92p 92t 92f 92g 92s 92e"),
    ("m68k-var", "**V200**", "v2p v2z v2t v2f v2g v2s v2e"),
    ("flash", "**TIFL**", "8xk 8xu 89k 89u 9xk 9xu v2k v2u"),
    ("unsupported", "**TI82** **TI85** **TI86**", "82p 85p 86p"),
    ("rom", "none", "256 KiB 512 KiB 1 MiB 2 MiB 4 MiB images"),
];

fn main() -> ExitCode {
    run::<Cli>("relift-ticalc", |cli| match cli.command {
        Command::Info {
            file,
            json,
            model,
            strict,
        } => {
            let bytes = input(&file)?;
            let at = |e: relift_ticalc_formats::Error| format!("{}: {e}", file.display());
            let v = if has_signature(&bytes) {
                let f = parse_file(&bytes).map_err(at)?;
                if strict {
                    strict_check(&f).map_err(at)?;
                }
                Described::File(f)
            } else {
                Described::Rom(Rom::parse(&bytes, model.as_deref()).map_err(at)?)
            };
            if json {
                print_json(&v.to_json())
            } else {
                v.print();
                Ok(())
            }
        }
        Command::Kinds => {
            for (k, sig, ext) in KINDS {
                println!("{k}\t{sig}\t{ext}");
            }
            let names: Vec<_> = Model::ALL.iter().map(|m| m.name()).collect();
            println!("models\t{}", names.join(" "));
            Ok(())
        }
    })
}

fn strict_check(f: &File) -> relift_ticalc_formats::Result<()> {
    match f {
        File::Z80(z) if !z.checksum_ok() => Err(relift_ticalc_formats::Error::Checksum {
            what: "file",
            stored: z.stored_checksum,
            computed: z.computed_checksum,
        }),
        File::M68k(m) => m
            .vars
            .iter()
            .find(|v| !v.checksum_ok())
            .map_or(Ok(()), |v| {
                Err(relift_ticalc_formats::Error::Checksum {
                    what: "variable",
                    stored: v.stored_checksum,
                    computed: v.computed_checksum,
                })
            }),
        _ => Ok(()),
    }
}

enum Described {
    File(File),
    Rom(Rom),
}

impl Described {
    fn to_json(&self) -> Value {
        match self {
            Described::Rom(r) => rom_json(r),
            Described::File(File::Z80(z)) => z_json(z),
            Described::File(File::M68k(m)) => m_json(m),
            Described::File(File::Flash(f)) => flash_json(f),
        }
    }

    fn print(&self) {
        match self {
            Described::Rom(r) => rom_text(r),
            Described::File(File::Z80(z)) => z_text(z),
            Described::File(File::M68k(m)) => m_text(m),
            Described::File(File::Flash(f)) => flash_text(f),
        }
    }
}

fn rom_json(r: &Rom) -> Value {
    json!({
        "kind": "rom",
        "len": r.len,
        "model": r.model.name(),
        "family": r.model.family().name(),
        "source": r.source.name(),
        "ambiguous": r.ambiguous,
        "alternatives": r.alternatives.iter().map(|m| m.name()).collect::<Vec<_>>(),
        "reasons": r.reasons,
    })
}

fn rom_text(r: &Rom) {
    println!("kind: rom");
    println!("size: {} bytes", r.len);
    println!(
        "model: {} ({}, {})",
        r.model.name(),
        r.model.family().name(),
        r.source.name()
    );
    if r.ambiguous {
        let a: Vec<_> = r.alternatives.iter().map(|m| m.name()).collect();
        println!("ambiguous: yes, also fits {}", a.join(", "));
    } else {
        println!("ambiguous: no");
    }
    for x in &r.reasons {
        println!("reason: {x}");
    }
}

fn z_json(z: &ZFile) -> Value {
    let body = match &z.body {
        Body::Vars(v) => json!({
            "vars": v.iter().map(|e| json!({
                "name": e.name,
                "type": e.type_id,
                "type_name": zfile::type_name(e.type_id),
                "archived": e.archived,
                "len": e.data.len(),
                "program": e.program.as_ref().map(|p| json!({
                    "kind": p.kind.name(),
                    "load_addr": p.load_addr,
                    "code_len": p.code.len(),
                    "len_ok": p.len_ok,
                })),
            })).collect::<Vec<_>>(),
        }),
        Body::Backup(b) => json!({
            "backup": {
                "type": b.type_id,
                "address": b.address,
                "sections": [b.first.len(), b.second.len(), b.third.len()],
            },
        }),
    };
    json!({
        "kind": "z80-var",
        "signature": z.sig.name(),
        "comment": z.comment,
        "checksum_ok": z.checksum_ok(),
        "stored_checksum": z.stored_checksum,
        "computed_checksum": z.computed_checksum,
        "body": body,
    })
}

fn z_text(z: &ZFile) {
    println!("kind: z80-var ({})", z.sig.name());
    println!("comment: {}", z.comment);
    println!(
        "checksum: {}",
        if z.checksum_ok() { "ok" } else { "mismatch" }
    );
    match &z.body {
        Body::Vars(v) => {
            for e in v {
                println!(
                    "var: {} type {:#04x} ({}){} {} bytes",
                    e.name,
                    e.type_id,
                    zfile::type_name(e.type_id),
                    if e.archived { " archived" } else { "" },
                    e.data.len()
                );
                if let Some(p) = &e.program {
                    match p.load_addr {
                        Some(a) => println!(
                            "  program: {} at {a:#x}, {} code bytes",
                            p.kind.name(),
                            p.code.len()
                        ),
                        None => println!("  program: {}", p.kind.name()),
                    }
                }
            }
        }
        Body::Backup(b) => println!(
            "backup: sections {} {} {} bytes, address {:#06x}",
            b.first.len(),
            b.second.len(),
            b.third.len(),
            b.address
        ),
    }
}

fn m_json(m: &MFile) -> Value {
    json!({
        "kind": "m68k-var",
        "signature": m.sig.name(),
        "default_folder": m.default_folder,
        "comment": m.comment,
        "checksums_ok": m.checksums_ok(),
        "folders": m.folders.iter().map(|f| json!({"name": f.name, "vars": f.vars})).collect::<Vec<_>>(),
        "vars": m.vars.iter().map(|v| json!({
            "folder": v.folder,
            "name": v.name,
            "type": v.type_id,
            "type_name": mfile::type_name(v.type_id),
            "attribute": v.attribute,
            "len": v.data.len(),
            "checksum_ok": v.checksum_ok(),
            "asm": v.asm.as_ref().map(|a| json!({
                "size_word": a.size_word,
                "size_ok": a.size_ok,
                "tag": a.tag,
                "tag_ok": a.tag_ok,
                "code_len": a.code_len,
            })),
        })).collect::<Vec<_>>(),
    })
}

fn m_text(m: &MFile) {
    println!("kind: m68k-var ({})", m.sig.name());
    println!("default folder: {}", m.default_folder);
    println!("comment: {}", m.comment);
    println!(
        "checksums: {}",
        if m.checksums_ok() { "ok" } else { "mismatch" }
    );
    for f in &m.folders {
        println!("folder: {} ({} variables)", f.name, f.vars);
    }
    for v in &m.vars {
        println!(
            "var: {}\\{} type {:#04x} ({}) {} bytes{}",
            v.folder,
            v.name,
            v.type_id,
            mfile::type_name(v.type_id),
            v.data.len(),
            if v.checksum_ok() {
                ""
            } else {
                " checksum mismatch"
            }
        );
        if let Some(a) = &v.asm {
            println!(
                "  code: {} bytes, size word {}, tag {:#04x} {}",
                a.code_len,
                if a.size_ok { "ok" } else { "wrong" },
                a.tag,
                if a.tag_ok { "ok" } else { "wrong" }
            );
        }
    }
}

fn flash_json(f: &FlashFile) -> Value {
    json!({
        "kind": "flash",
        "headers": f.headers.iter().map(|h| json!({
            "name": h.name,
            "device": h.device.name(),
            "device_byte": h.device_byte,
            "data_type": h.data_type.name(),
            "revision": h.revision,
            "date": h.date,
            "hardware_id": h.hardware_id,
            "size": h.size,
            "data_len": h.data_len(),
            "checksum_ok": h.checksum.map(|c| c.1),
            "pages": match &h.payload {
                Payload::Pages(p) => p.iter().map(|x| json!({"page": x.page, "offset": x.offset, "len": x.bytes.len()})).collect::<Vec<_>>(),
                Payload::Raw(_) => Vec::new(),
            },
        })).collect::<Vec<_>>(),
    })
}

fn flash_text(f: &FlashFile) {
    println!("kind: flash ({} headers)", f.headers.len());
    for h in &f.headers {
        println!(
            "header: {:?} {} for {}, {} data bytes, date {}",
            h.name,
            h.data_type.name(),
            h.device.name(),
            h.data_len(),
            h.date.as_deref().unwrap_or("invalid")
        );
        if let Some(id) = h.hardware_id {
            println!("  hardware id: {id}");
        }
        if let Payload::Pages(p) = &h.payload {
            for x in p {
                println!(
                    "  page {:#06x} offset {:#06x}: {} bytes",
                    x.page,
                    x.offset,
                    x.bytes.len()
                );
            }
        }
    }
}
