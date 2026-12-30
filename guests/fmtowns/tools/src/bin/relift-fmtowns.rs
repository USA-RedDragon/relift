//! `relift-fmtowns`: describe an FM Towns disc image (`.cue`, `.ccd`,
//! `.iso` or `.bin`): format, tracks, IPL and volume; list and extract its
//! files; dump the header of an executable on it; inventory its executables.

use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_fmtowns_formats::exe::{Executable, MzHeader, P3Header};
use relift_fmtowns_formats::inventory::{self, Item};
use relift_fmtowns_formats::{Disc, Ipl, SectorReader, Volume};
use serde_json::{Value, json};

type BoxError = Box<dyn std::error::Error + Send + Sync>;

/// Show an FM Towns disc's format, tracks, IPL and volume.
#[derive(Parser, Debug)]
#[command(name = "relift-fmtowns", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
    /// Print JSON.
    #[arg(long, global = true)]
    json: bool,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// The image format, tracks, IPL signature and volume.
    Info {
        /// The disc image: a .cue sheet, a .ccd, an .iso or a raw .bin.
        disc: PathBuf,
    },
    /// The track table with time addresses.
    Tracks {
        /// The disc image.
        disc: PathBuf,
    },
    /// List the files of the ISO 9660 tree.
    Ls {
        /// The disc image.
        disc: PathBuf,
    },
    /// Write one file of the disc to a path, or to stdout with -.
    Extract {
        /// The disc image.
        disc: PathBuf,
        /// The path inside the disc.
        path: String,
        /// Where to write; - is stdout.
        out: PathBuf,
    },
    /// Dump the header of an executable on the disc.
    Exe {
        /// The disc image.
        disc: PathBuf,
        /// The path inside the disc.
        path: String,
    },
    /// Classify every file of the disc by executable header.
    Inventory {
        /// The disc image.
        disc: PathBuf,
    },
}

fn open(path: &Path) -> Result<Disc, BoxError> {
    Disc::open(path).map_err(|e| format!("{}: {e}", path.display()).into())
}

fn hex(v: u64) -> String {
    format!("{v:#x}")
}

fn print_json(v: &Value) -> Result<(), BoxError> {
    let mut o = std::io::stdout().lock();
    writeln!(o, "{}", serde_json::to_string_pretty(v)?)?;
    Ok(())
}

fn tracks_json(disc: &Disc) -> Vec<Value> {
    disc.tracks()
        .iter()
        .map(|t| {
            json!({
                "number": t.number,
                "kind": t.kind.name(),
                "pregap_lba": t.pregap_lba,
                "start_lba": t.start_lba,
                "end_lba": t.end_lba,
                "sectors": t.sectors(),
                "start_msf": t.start_msf().to_string(),
                "end_msf": t.end_msf().to_string(),
                "stored_size": t.stored_size,
                "file": t.file,
            })
        })
        .collect()
}

fn info(disc: &Disc, as_json: bool) -> Result<(), BoxError> {
    let ipl = Ipl::read(disc).ok();
    let volume = Volume::mount(disc).ok();
    let sector_mode = disc
        .data_track()
        .and_then(|t| disc.sector_mode(t.start_lba).ok().flatten())
        .map(|m| m.name());
    let ipl_json = ipl.as_ref().map(|i| {
        json!({
            "signature": i.is_bootable(),
            "signature_offset": i.signature.map(|s| match s {
                relift_fmtowns_formats::ipl::SignatureAt::Start => 0,
                relift_fmtowns_formats::ipl::SignatureAt::AfterJump => 3,
            }),
            "entry": i.entry().map(|(s, o)| format!("{s:04X}:{o:04X}")),
            "entry_address": i.entry_address(),
        })
    });
    if as_json {
        return print_json(&json!({
            "format": disc.format().name(),
            "sectors": disc.sector_count(),
            "lead_out": disc.lead_out().to_string(),
            "subchannel": disc.has_subchannel(),
            "data_sector_mode": sector_mode,
            "tracks": tracks_json(disc),
            "ipl": ipl_json,
            "volume": volume.as_ref().map(|v| json!({"id": v.id, "sectors": v.sectors})),
        }));
    }
    let mut o = std::io::stdout().lock();
    writeln!(o, "format:         {}", disc.format().name())?;
    writeln!(
        o,
        "sectors:        {} (lead-out {})",
        disc.sector_count(),
        disc.lead_out()
    )?;
    writeln!(
        o,
        "subchannel:     {}",
        if disc.has_subchannel() { "yes" } else { "no" }
    )?;
    if let Some(m) = sector_mode {
        writeln!(o, "sector mode:    {m}")?;
    }
    match &ipl {
        Some(i) => match i.entry() {
            Some((s, off)) => writeln!(o, "ipl:            IPL4, entry {s:04X}:{off:04X}")?,
            None => writeln!(o, "ipl:            no IPL4 signature")?,
        },
        None => writeln!(o, "ipl:            unreadable")?,
    }
    match &volume {
        Some(v) => writeln!(o, "volume:         {} ({} sectors)", v.id, v.sectors)?,
        None => writeln!(o, "volume:         no ISO 9660 volume")?,
    }
    for t in disc.tracks() {
        writeln!(
            o,
            "track {:02}:       {} lba {}..{}",
            t.number,
            t.kind.name(),
            t.start_lba,
            t.end_lba
        )?;
    }
    Ok(())
}

fn tracks(disc: &Disc, as_json: bool) -> Result<(), BoxError> {
    if as_json {
        return print_json(&Value::Array(tracks_json(disc)));
    }
    let mut o = std::io::stdout().lock();
    for t in disc.tracks() {
        writeln!(
            o,
            "{:02} {:<5} {} - {}  lba {:>7}..{:<7} {:>7} sectors  {} bytes/sector",
            t.number,
            t.kind.name(),
            t.start_msf(),
            t.end_msf(),
            t.start_lba,
            t.end_lba,
            t.sectors(),
            t.stored_size
        )?;
    }
    Ok(())
}

fn ls(disc: &Disc, as_json: bool) -> Result<(), BoxError> {
    let vol = Volume::mount(disc)?;
    let all = vol.walk()?;
    if as_json {
        let list: Vec<Value> = all
            .iter()
            .map(|(p, e)| json!({"path": p, "extent": e.extent, "size": e.size, "directory": e.directory}))
            .collect();
        return print_json(&Value::Array(list));
    }
    let mut o = std::io::stdout().lock();
    for (p, e) in &all {
        let suffix = if e.directory { "/" } else { "" };
        writeln!(o, "{:>10} {:>8} {p}{suffix}", e.size, e.extent)?;
    }
    Ok(())
}

fn extract(disc: &Disc, path: &str, out: &Path) -> Result<(), BoxError> {
    let vol = Volume::mount(disc)?;
    let entry = vol.lookup(path)?;
    let bytes = vol.read_file(&entry)?;
    if out.as_os_str() == "-" {
        std::io::stdout().lock().write_all(&bytes)?;
    } else {
        relift_cache::write_if_changed(out, &bytes)?;
    }
    Ok(())
}

fn mz_json(m: &MzHeader) -> Value {
    json!({
        "kind": "mz",
        "e_cblp": m.e_cblp,
        "e_cp": m.e_cp,
        "e_crlc": m.e_crlc,
        "e_cparhdr": m.e_cparhdr,
        "e_minalloc": m.e_minalloc,
        "e_maxalloc": m.e_maxalloc,
        "ss": m.ss,
        "sp": m.sp,
        "checksum": m.checksum,
        "ip": m.ip,
        "cs": m.cs,
        "e_lfarlc": m.e_lfarlc,
        "e_ovno": m.e_ovno,
        "image_size": m.image_size(),
        "load_size": m.load_size(),
        "relocs": m.relocs.iter().map(|&(o, s)| format!("{s:04X}:{o:04X}")).collect::<Vec<_>>(),
        "extender_offset": m.extender.as_ref().map(|_| m.extender_offset),
        "extender": m.extender.as_deref().map(exe_json),
    })
}

fn span_json(s: relift_fmtowns_formats::exe::Span) -> Value {
    json!({"offset": s.offset, "size": s.size})
}

fn p3_json(p: &P3Header) -> Value {
    json!({
        "kind": "p3",
        "format_level": p.format_level,
        "header_size": p.header_size,
        "file_size": p.file_size,
        "checksum": p.checksum,
        "rtp": span_json(p.rtp),
        "reloc": span_json(p.reloc),
        "sit": span_json(p.sit),
        "sit_entry_size": p.sit_entry_size,
        "load": span_json(p.load),
        "sym": span_json(p.sym),
        "gdt": span_json(p.gdt),
        "ldt": span_json(p.ldt),
        "idt": span_json(p.idt),
        "tss": span_json(p.tss),
        "min_extra": p.min_extra,
        "max_extra": p.max_extra,
        "image_offset": p.image_offset,
        "esp": p.esp,
        "ss": p.ss,
        "eip": p.eip,
        "cs": p.cs,
        "ldt_selector": p.ldt_selector,
        "tss_selector": p.tss_selector,
        "flags": p.flags,
        "packed": p.is_packed(),
        "mem_req": p.mem_req,
        "stack_size": p.stack_size,
        "rtp_block": p.rtp_block.as_ref().map(|r| json!({
            "stacks": r.stacks,
            "buffers": r.buffers,
            "paragraphs": r.paragraphs,
            "buffer_kib": r.buffer_kib,
            "break_address": r.break_address,
            "options": r.options,
        })),
    })
}

fn exe_json(e: &Executable) -> Value {
    match e {
        Executable::Mz(m) => mz_json(m),
        Executable::Mp(m) => json!({
            "kind": "mp",
            "eip": m.eip,
            "esp": m.esp,
            "data_pages": m.data_pages,
            "header_size": m.header_bytes(),
            "relocations": m.relocations,
            "checksum": m.checksum,
            "trailer": m.trailer,
            "image_size": m.image_size(),
            "load_size": m.load_size(),
        }),
        Executable::P3(p) => p3_json(p),
        Executable::Com(n) => json!({"kind": "com", "size": n}),
    }
}

fn exe_text(o: &mut impl Write, e: &Executable, indent: &str) -> std::io::Result<()> {
    match e {
        Executable::Mz(m) => {
            writeln!(o, "{indent}kind:           MZ")?;
            writeln!(
                o,
                "{indent}image:          {} bytes, header {} bytes, load module {} bytes",
                m.image_size(),
                m.header_bytes(),
                m.load_size()
            )?;
            writeln!(o, "{indent}entry:          CS:IP {:04X}:{:04X}", m.cs, m.ip)?;
            writeln!(o, "{indent}stack:          SS:SP {:04X}:{:04X}", m.ss, m.sp)?;
            writeln!(
                o,
                "{indent}extra:          min {:#x} max {:#x} paragraphs",
                m.e_minalloc, m.e_maxalloc
            )?;
            writeln!(o, "{indent}relocations:    {}", m.relocs.len())?;
            if let Some(x) = m.extender.as_deref() {
                writeln!(o, "{indent}extender at:    {:#x}", m.extender_offset)?;
                exe_text(o, x, &format!("{indent}  "))?;
            }
        }
        Executable::Mp(m) => {
            writeln!(o, "{indent}kind:           Phar Lap MP")?;
            writeln!(
                o,
                "{indent}image:          {} bytes, header {} bytes, load image {} bytes",
                m.image_size(),
                m.header_bytes(),
                m.load_size()
            )?;
            writeln!(o, "{indent}entry:          EIP {:#010x}", m.eip)?;
            writeln!(o, "{indent}stack:          ESP {:#010x}", m.esp)?;
            writeln!(
                o,
                "{indent}data:           min {} max {} pages of 4 KiB",
                m.data_pages.0, m.data_pages.1
            )?;
        }
        Executable::P3(p) => {
            writeln!(
                o,
                "{indent}kind:           Phar Lap P3 ({})",
                if p.is_flat() { "flat" } else { "segmented" }
            )?;
            writeln!(
                o,
                "{indent}header:         {} bytes, file {} bytes{}",
                p.header_size,
                p.file_size,
                if p.is_packed() { ", packed" } else { "" }
            )?;
            writeln!(
                o,
                "{indent}load image:     offset {} size {}",
                hex(p.load.offset.into()),
                hex(p.load.size.into())
            )?;
            writeln!(
                o,
                "{indent}entry:          CS:EIP {:04X}:{:#010x}",
                p.cs, p.eip
            )?;
            writeln!(
                o,
                "{indent}stack:          SS:ESP {:04X}:{:#010x}",
                p.ss, p.esp
            )?;
            writeln!(
                o,
                "{indent}extra memory:   min {:#x} max {:#x}",
                p.min_extra, p.max_extra
            )?;
            if let Some(r) = &p.rtp_block {
                writeln!(
                    o,
                    "{indent}run-time:       real {:#x}..{:#x} paragraphs, ibuf {}..{} KiB",
                    r.paragraphs.0, r.paragraphs.1, r.buffer_kib.0, r.buffer_kib.1
                )?;
            }
        }
        Executable::Com(n) => writeln!(o, "{indent}kind:           COM, {n} bytes")?,
    }
    Ok(())
}

fn exe(disc: &Disc, path: &str, as_json: bool) -> Result<(), BoxError> {
    let vol = Volume::mount(disc)?;
    let entry = vol.lookup(path)?;
    let item = inventory::inspect(&vol, &entry)?;
    let Some(e) = &item.exe else {
        return Err(match &item.problem {
            Some(p) => format!("{path}: {p}").into(),
            None => format!("{path}: not an executable").into(),
        });
    };
    if as_json {
        return print_json(&exe_json(e));
    }
    let mut o = std::io::stdout().lock();
    exe_text(&mut o, e, "")?;
    Ok(())
}

fn item_json(i: &Item) -> Value {
    json!({
        "path": i.path,
        "size": i.size,
        "class": i.class.name(),
        "bound": i.bound,
        "problem": i.problem,
    })
}

fn inventory_cmd(disc: &Disc, as_json: bool) -> Result<(), BoxError> {
    let vol = Volume::mount(disc)?;
    let items = inventory::inventory(&vol)?;
    if as_json {
        return print_json(&Value::Array(items.iter().map(item_json).collect()));
    }
    let mut o = std::io::stdout().lock();
    for i in &items {
        let note = match (&i.problem, i.bound) {
            (Some(p), _) => format!("  ({p})"),
            (None, true) => "  (bound to a DOS stub)".to_owned(),
            _ => String::new(),
        };
        writeln!(o, "{:<5} {:>10} {}{note}", i.class.name(), i.size, i.path)?;
    }
    Ok(())
}

fn main() -> ExitCode {
    let cli = Cli::parse();
    let as_json = cli.json;
    let result = match cli.command {
        Command::Info { disc } => open(&disc).and_then(|d| info(&d, as_json)),
        Command::Tracks { disc } => open(&disc).and_then(|d| tracks(&d, as_json)),
        Command::Ls { disc } => open(&disc).and_then(|d| ls(&d, as_json)),
        Command::Extract { disc, path, out } => open(&disc).and_then(|d| extract(&d, &path, &out)),
        Command::Exe { disc, path } => open(&disc).and_then(|d| exe(&d, &path, as_json)),
        Command::Inventory { disc } => open(&disc).and_then(|d| inventory_cmd(&d, as_json)),
    };
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            if let Some(io) = e.downcast_ref::<std::io::Error>()
                && io.kind() == std::io::ErrorKind::BrokenPipe
            {
                return ExitCode::SUCCESS;
            }
            eprintln!("relift-fmtowns: {e}");
            ExitCode::FAILURE
        }
    }
}
