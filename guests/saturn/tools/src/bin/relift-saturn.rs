//! `relift-saturn`: print the IP.BIN header, track table and 1st read file
//! of a Saturn disc image (`.cue`, `.iso` or `.bin`), list its files, or
//! extract one.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_saturn_formats::{Disc, Header, SectorReader, Volume};
use serde_json::{Value, json};

type BoxError = Box<dyn std::error::Error + Send + Sync>;

/// Show a Saturn disc's system header, tracks and 1st read file.
#[derive(Parser, Debug)]
#[command(
    name = "relift-saturn",
    version,
    args_conflicts_with_subcommands = true
)]
struct Cli {
    #[command(subcommand)]
    command: Option<Command>,
    /// The disc image: a .cue sheet, an .iso or a raw .bin.
    #[arg(required = true)]
    disc: Option<PathBuf>,
    /// Print JSON.
    #[arg(long)]
    json: bool,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// List the files of the ISO 9660 tree.
    Files {
        /// The disc image.
        disc: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// Write one file of the disc to a path, or to stdout with -.
    Extract {
        /// The disc image.
        disc: PathBuf,
        /// The path inside the disc, or `first-read` for the 1st read file.
        name: String,
        /// Where to write; - is stdout.
        #[arg(short, long, default_value = "-")]
        output: PathBuf,
    },
}

fn open(path: &std::path::Path) -> Result<Disc, BoxError> {
    Disc::open(path).map_err(|e| format!("{}: {e}", path.display()).into())
}

fn header_json(h: &Header) -> Value {
    json!({
        "maker_id": h.maker_id,
        "product_number": h.product_number,
        "version": h.version,
        "release_date": h.release_date,
        "device_info": h.device_info,
        "areas": h.areas,
        "peripherals": h.peripherals,
        "title": h.title,
        "ip_size": h.ip_size,
        "stack_master": h.stack_master,
        "stack_slave": h.stack_slave,
        "first_read_address": h.first_read_address,
        "first_read_size": h.first_read_size,
        "warnings": h.warnings(),
    })
}

fn info(disc: &Disc, as_json: bool) -> Result<(), BoxError> {
    let header = Header::read(disc)?;
    let toc = disc.toc();
    let first = Volume::mount(disc).and_then(|v| v.first_read_file()).ok();
    if as_json {
        let tracks: Vec<Value> = disc
            .tracks()
            .iter()
            .map(|t| {
                json!({
                    "number": t.number,
                    "kind": t.kind.name(),
                    "start_lba": t.start_lba,
                    "end_lba": t.end_lba,
                    "pregap_lba": t.pregap_lba,
                    "stored_size": t.stored_size,
                })
            })
            .collect();
        let out = json!({
            "header": header_json(&header),
            "tracks": tracks,
            "lead_out": toc.lead_out,
            "first_read_file": first.as_ref().map(|e| json!({
                "name": e.name, "extent": e.extent, "size": e.size,
            })),
        });
        println!("{}", serde_json::to_string_pretty(&out)?);
        return Ok(());
    }
    let mut o = std::io::stdout().lock();
    writeln!(o, "title:          {}", header.title)?;
    writeln!(o, "maker:          {}", header.maker_id)?;
    writeln!(
        o,
        "product:        {} {}",
        header.product_number, header.version
    )?;
    writeln!(o, "date:           {}", header.release_date)?;
    writeln!(o, "device:         {}", header.device_info)?;
    writeln!(o, "areas:          {}", header.areas)?;
    writeln!(o, "peripherals:    {}", header.peripherals)?;
    writeln!(o, "ip size:        {:#X}", header.ip_size)?;
    writeln!(
        o,
        "stacks:         master {:#010X} slave {:#010X}",
        header.stack_master, header.stack_slave
    )?;
    writeln!(
        o,
        "1st read:       {:#010X} size {:#X}",
        header.first_read_address, header.first_read_size
    )?;
    for w in header.warnings() {
        writeln!(o, "warning:        {w}")?;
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
    writeln!(o, "lead-out:       {}", toc.lead_out)?;
    if let Some(e) = first {
        writeln!(
            o,
            "1st read file:  {} (sector {}, {} bytes)",
            e.name, e.extent, e.size
        )?;
    }
    Ok(())
}

fn files(disc: &Disc, as_json: bool) -> Result<(), BoxError> {
    let vol = Volume::mount(disc)?;
    let all = vol.walk()?;
    if as_json {
        let list: Vec<Value> = all
            .iter()
            .map(|(p, e)| json!({"path": p, "extent": e.extent, "size": e.size, "directory": e.directory}))
            .collect();
        println!("{}", serde_json::to_string_pretty(&list)?);
        return Ok(());
    }
    let mut o = std::io::stdout().lock();
    for (p, e) in &all {
        let suffix = if e.directory { "/" } else { "" };
        writeln!(o, "{:>10} {:>8} {p}{suffix}", e.size, e.extent)?;
    }
    Ok(())
}

fn extract(disc: &Disc, name: &str, output: &std::path::Path) -> Result<(), BoxError> {
    let vol = Volume::mount(disc)?;
    let entry = if name == "first-read" {
        vol.first_read_file()?
    } else {
        vol.lookup(name)?
    };
    let bytes = vol.read_file(&entry)?;
    if output.as_os_str() == "-" {
        std::io::stdout().lock().write_all(&bytes)?;
    } else {
        relift_cache::write_if_changed(output, &bytes)?;
    }
    Ok(())
}

fn main() -> ExitCode {
    let cli = Cli::parse();
    let result = match (cli.command, cli.disc) {
        (Some(Command::Files { disc, json }), _) => open(&disc).and_then(|d| files(&d, json)),
        (Some(Command::Extract { disc, name, output }), _) => {
            open(&disc).and_then(|d| extract(&d, &name, &output))
        }
        (None, Some(p)) => open(&p).and_then(|d| info(&d, cli.json)),
        (None, None) => Err("a disc path is required".into()),
    };
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            if let Some(io) = e.downcast_ref::<std::io::Error>()
                && io.kind() == std::io::ErrorKind::BrokenPipe
            {
                return ExitCode::SUCCESS;
            }
            eprintln!("relift-saturn: {e}");
            ExitCode::FAILURE
        }
    }
}
