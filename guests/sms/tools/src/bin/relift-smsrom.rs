//! `relift-smsrom`: print the layout, header, checksums, system and mapper
//! guess of a Master System, Game Gear or SG-1000 ROM.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_sms_analyze::{CodeSrc, Config, Report, analyze};
use relift_sms_formats::banks::BANK_SIZE;
use relift_sms_formats::coleco::Banking;
use relift_sms_formats::{Cartridge, CodemastersHeader, System};
use relift_sms_tools::{BoxError, input, print_json, run};
use serde_json::{Value, json};

/// Inspect Master System, Game Gear and SG-1000 ROM images.
#[derive(Parser, Debug)]
#[command(name = "relift-smsrom", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    #[command(about = "Run code discovery and print the result")]
    Functions {
        #[arg(help = "ROM image, or - for stdin")]
        file: PathBuf,
        #[arg(long)]
        json: bool,
        #[arg(long, help = "Maximum instructions to analyze")]
        budget: Option<u64>,
    },
    /// Print the size, header, checksums, system and mapper guess.
    Info {
        /// The ROM image, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
    /// Discover and lift the cartridge into C.
    #[command(alias = "lift-trace")]
    Lift {
        /// The ROM image.
        file: PathBuf,
        /// Optional ares execution trace supplying additional code.
        #[arg(long)]
        exec: Option<PathBuf>,
        /// The output directory (gets c/).
        #[arg(long)]
        out: PathBuf,
        /// Override the detected console.
        #[arg(long, value_parser = ["ms", "gg", "gg-ms", "sg"])]
        console: Option<String>,
        /// The image is a Master System BIOS, run with no cartridge.
        #[arg(long, requires = "exec")]
        bios: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-smsrom", |cli| match cli.command {
        Command::Lift {
            file,
            exec,
            out,
            console,
            bios,
        } => lift(&file, exec.as_deref(), &out, console.as_deref(), bios),
        Command::Info { file, json } => {
            let rom = input(&file)?;
            let ext = file.extension().and_then(|e| e.to_str());
            let cart =
                Cartridge::parse(&rom, ext).map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&to_json(&cart))
            } else {
                print_text(&cart)
            }
        }
        Command::Functions { file, json, budget } => {
            let rom = input(&file)?;
            let ext = file.extension().and_then(|e| e.to_str());
            let cart =
                Cartridge::parse(&rom, ext).map_err(|e| format!("{}: {e}", file.display()))?;
            let nmi = !matches!(cart.system, Some((System::Gg, _)));
            let image = &rom[cart.layout.rom_start()..];
            let mut config = Config::new(cart.mapper.kind, nmi);
            if let Some(b) = budget {
                config.budget = b;
            }
            let report = analyze(image, config);
            if json {
                print_json(&report_json(&report))
            } else {
                print_report(&report)
            }
        }
    })
}

fn src_json(src: &CodeSrc) -> Value {
    match src {
        CodeSrc::Rom { bank } => json!({ "bank": bank }),
        CodeSrc::Ram { bytes } => json!({ "ram": hex(bytes) }),
        CodeSrc::Bios => json!({ "bios": true }),
        CodeSrc::Open => json!({ "open": true }),
        CodeSrc::Cart { unit } => json!({ "cart_unit": unit }),
    }
}

fn report_json(r: &Report) -> Value {
    let insns: Vec<Value> = r
        .instructions
        .iter()
        .map(|(l, n)| {
            json!({
                "addr": l.addr,
                "src": src_json(&l.src),
                "len": n,
                "offset": l.rom_offset(),
            })
        })
        .collect();
    let unresolved: Vec<Value> = r
        .unresolved
        .iter()
        .map(|(l, k)| {
            json!({
                "addr": l.addr,
                "src": src_json(&l.src),
                "kinds": k.iter().map(|k| k.name()).collect::<Vec<_>>(),
            })
        })
        .collect();
    json!({
        "instructions": insns,
        "unresolved": unresolved,
        "entries": r.entries.iter().map(|l| json!({ "addr": l.addr, "src": src_json(&l.src) })).collect::<Vec<_>>(),
        "assumed_returns": r.assumed_returns.iter().map(|l| l.addr).collect::<Vec<_>>(),
        "mappings": r.mappings.iter().collect::<Vec<_>>(),
        "units": r.units().iter().collect::<Vec<_>>(),
        "stats": {
            "steps": r.stats.steps,
            "keys": r.stats.keys,
            "runs": r.stats.runs,
            "truncated": r.stats.truncated,
        },
    })
}

fn print_report(r: &Report) -> Result<(), BoxError> {
    let mut out = std::io::stdout().lock();
    let ram = r
        .instructions
        .keys()
        .filter(|l| matches!(l.src, CodeSrc::Ram { .. }))
        .count();
    writeln!(
        out,
        "instructions: {} ({} in ROM, {ram} in RAM)",
        r.instructions.len(),
        r.instructions.len() - ram
    )?;
    writeln!(out, "units (bank, slot): {}", r.units().len())?;
    writeln!(out, "mappings: {}", r.mappings.len())?;
    writeln!(out, "entries: {}", r.entries.len())?;
    writeln!(out, "assumed returns: {}", r.assumed_returns.len())?;
    writeln!(
        out,
        "work: {} steps, {} keys, {} runs{}",
        r.stats.steps,
        r.stats.keys,
        r.stats.runs,
        if r.stats.truncated { ", TRUNCATED" } else { "" }
    )?;
    writeln!(out, "unresolved: {}", r.unresolved.len())?;
    for (l, k) in &r.unresolved {
        let src = match &l.src {
            CodeSrc::Rom { bank } => format!("bank {bank}"),
            CodeSrc::Ram { bytes } => format!("ram {}", hex(bytes)),
            CodeSrc::Bios => "bios".into(),
            CodeSrc::Open => "open bus".into(),
            CodeSrc::Cart { unit } => format!("cart unit {unit}"),
        };
        let kinds: Vec<&str> = k.iter().map(|k| k.name()).collect();
        writeln!(out, "  ${:04X} {src}: {}", l.addr, kinds.join(", "))?;
    }
    Ok(())
}

fn lift(
    file: &std::path::Path,
    exec: Option<&std::path::Path>,
    out: &std::path::Path,
    console: Option<&str>,
    bios: bool,
) -> Result<(), BoxError> {
    use relift_sms::code::{Code, CodeSrc as LiftSrc, Loc};
    use relift_sms::program::{self, Console, Mapper, Program, Region};
    let image = input(file)?;
    let ext = file.extension().and_then(|e| e.to_str());
    let cart = Cartridge::parse(&image, ext).map_err(|e| format!("{}: {e}", file.display()))?;
    let start = cart.layout.rom_start();
    let rom = &image[start..];
    if !bios && matches!(cart.system, Some((System::Coleco | System::Msx1, _))) {
        return Err(format!(
            "{}: unsupported: {} cartridges are not liftable yet",
            file.display(),
            cart.system.map_or("", |(s, _)| s.name())
        )
        .into());
    }
    let console = match (console, cart.system) {
        (Some("gg"), _) | (None, Some((System::Gg, _))) => Console::Gg,
        (Some("gg-ms"), _) => Console::GgMs,
        (Some("sg"), _) | (None, Some((System::Sg1000, _))) => Console::Sg,
        _ => Console::Ms,
    };
    let mut code = Code::default();
    if !bios {
        let config = Config::new(cart.mapper.kind, !matches!(console, Console::Gg));
        for (at, len) in analyze(rom, config).instructions {
            let src = match at.src {
                CodeSrc::Rom { bank } => LiftSrc::Rom { bank },
                CodeSrc::Ram { bytes } => LiftSrc::Ram { bytes },
                CodeSrc::Bios => LiftSrc::Bios,
                CodeSrc::Open => LiftSrc::OpenBus,
                CodeSrc::Cart { unit } => LiftSrc::Cart { cart: 0, unit },
            };
            code.instructions.insert(Loc { addr: at.addr, src }, len);
        }
    }
    if let Some(exec) = exec {
        let text = std::fs::read_to_string(exec)?;
        code.instructions
            .extend(Code::from_exec_tsv(&text, start as u32)?.instructions);
    }
    let lifted = program::lift(rom, &code, [0; 32]);
    let c = out.join("c");
    std::fs::create_dir_all(&c)?;
    for u in std::iter::once(&lifted.entries).chain(&lifted.units) {
        let d = c.join(&u.dir);
        std::fs::create_dir_all(&d)?;
        for f in &u.output.files {
            relift_cache::write_if_changed(&d.join(&f.name), f.text.as_bytes())?;
        }
    }
    let p = Program {
        title: cart.header.as_ref().map_or("", |h| h.product_code.as_str()),
        console,
        region: Region::NtscU,
        mapper: if bios {
            Mapper::Bios
        } else {
            Mapper::try_from(cart.mapper.kind)?
        },
        entry: program::Entry::Main,
    };
    relift_cache::write_if_changed(
        &c.join("program.c"),
        program::program_c(&p, &lifted).as_bytes(),
    )?;
    relift_cache::write_if_changed(&c.join("rom.c"), program::rom_c(rom).as_bytes())?;
    relift_cache::write_if_changed(&c.join("rom.bin"), rom)?;
    relift_cache::write_if_changed(
        &c.join("relift_info.c"),
        b"int relift_info_main(void);\nint relift_info_main(void) { return 0; }\n",
    )?;
    let mut o = std::io::stdout().lock();
    writeln!(
        o,
        "{} instructions, {} units, {} RAM groups, {} unlifted",
        code.instructions.len(),
        lifted.units.len(),
        lifted.ram_groups.len(),
        lifted.unlifted.len()
    )?;
    for u in &lifted.unlifted {
        writeln!(o, "  unlifted {:04x}: {}", u.at.addr, u.failure.message)?;
    }
    Ok(())
}

fn hex(b: &[u8]) -> String {
    b.iter()
        .map(|x| format!("{x:02X}"))
        .collect::<Vec<_>>()
        .join(" ")
}

fn valid_bcd(bytes: &[u8]) -> bool {
    bytes.iter().all(|b| b >> 4 < 10 && b & 0xf < 10)
}

fn codemasters_damaged_pair_candidate(header: &CodemastersHeader) -> bool {
    let without_pair = if header.banks == 1 {
        header.computed
    } else {
        header
            .computed
            .wrapping_sub(header.checksum.wrapping_add(header.checksum_negated))
    };
    header.checksum != 0 && without_pair == header.checksum
}

fn to_json(c: &Cartridge) -> Value {
    let l = &c.layout;
    let header = c.header.as_ref().map(|h| {
        json!({
            "offset": h.offset,
            "reserved": hex(&h.reserved),
            "product_code": h.product_code,
            "version": h.version,
            "region_code": h.region_code,
            "region": h.region.map(|r| r.name()),
            "size_code": h.size_code,
            "size_bytes": h.size_bytes,
            "checksum": {
                "stored": h.checksum,
                "computed": h.computed_checksum,
                "ok": h.checksum_ok,
            },
        })
    });
    let cm = c.codemasters.as_ref().map(|m| {
        json!({
            "banks": m.banks,
            "bank_count_matches_file": usize::from(m.banks) * BANK_SIZE == l.rom_bytes,
            "date": hex(&m.date),
            "date_bcd_valid": valid_bcd(&m.date),
            "checksum": m.checksum,
            "checksum_negated": m.checksum_negated,
            "computed": m.computed,
            "pair_ok": m.pair_ok,
            "ok": m.checksum_ok,
        })
    });
    let coleco = c.coleco.as_ref().map(|h| {
        json!({
            "offset": h.offset,
            "boot": h.boot.name(),
            "sprite_name_table": h.sprite_name_table,
            "sprite_order_table": h.sprite_order_table,
            "work_buffer": h.work_buffer,
            "controller_map": h.controller_map,
            "start": h.start,
            "vectors": h.vectors.iter().map(|v| hex(v)).collect::<Vec<_>>(),
            "title": h.title,
            "megacart_banks": match h.banking {
                Banking::MegaCart { banks } => Some(banks),
                Banking::Plain => None,
            },
        })
    });
    let msx = c.msx.as_ref().map(|h| {
        json!({
            "offset": h.offset,
            "init": h.init,
            "statement": h.statement,
            "device": h.device,
            "text": h.text,
            "load_address": h.load.addr(),
        })
    });
    let msx_stores = c.msx_stores.map(|s| {
        json!({
            "a6000": s.a6000,
            "a7000": s.a7000,
            "konami": s.konami,
            "scc": s.scc,
            "ascii8": s.ascii8,
            "ascii16": s.ascii16,
        })
    });
    let mut v = json!({
        "image_bytes": l.image_bytes,
        "copier_header": l.copier_header,
        "rom_bytes": l.rom_bytes,
        "banks": l.banks,
        "partial_bank": l.partial_bank,
        "power_of_two": l.power_of_two,
        "system": c.system.map(|(s, _)| s.name()),
        "system_source": c.system.map(|(_, s)| s.name()),
        "header": header,
        "codemasters": cm,
        "mapper": {
            "kind": c.mapper.kind.name(),
            "reason": c.mapper.reason,
            "sega_stores": c.mapper.sega_stores,
            "codemasters_stores": c.mapper.codemasters_stores,
            "korea_stores": c.mapper.korea_stores,
        },
    });
    if matches!(c.system, Some((System::Coleco | System::Msx1, _))) {
        v["coleco"] = json!(coleco);
        v["msx"] = json!(msx);
        v["msx_stores"] = json!(msx_stores);
    }
    v
}

fn print_text(c: &Cartridge) -> Result<(), BoxError> {
    let l = &c.layout;
    let ok = |b: bool| if b { "ok" } else { "MISMATCH" };
    let mut out = std::io::stdout().lock();
    match c.system {
        Some((s, src)) => writeln!(out, "system: {} (from {})", s.name(), src.name())?,
        None => writeln!(out, "system: unknown")?,
    }
    writeln!(
        out,
        "rom: {} bytes, {} banks{}{}{}",
        l.rom_bytes,
        l.banks,
        if l.partial_bank {
            ", partial last bank"
        } else {
            ""
        },
        if l.power_of_two {
            ""
        } else {
            ", not a power of two"
        },
        if l.copier_header {
            ", 512-byte copier header skipped"
        } else {
            ""
        },
    )?;
    if matches!(c.system, Some((System::Coleco | System::Msx1, _))) {
        return print_text_cv_msx(c, &mut out);
    }
    match &c.header {
        None => writeln!(out, "header: none")?,
        Some(h) => {
            writeln!(out, "header: TMR SEGA at ${:04X}", h.offset)?;
            writeln!(out, "  reserved: {}", hex(&h.reserved))?;
            writeln!(out, "  product code: {}", h.product_code)?;
            writeln!(out, "  version: {}", h.version)?;
            match h.region {
                Some(r) => writeln!(out, "  region: {} (${:X})", r.name(), h.region_code)?,
                None => writeln!(out, "  region: unknown (${:X})", h.region_code)?,
            }
            match h.size_bytes {
                Some(n) => writeln!(out, "  size code: ${:X} ({n} bytes)", h.size_code)?,
                None => writeln!(out, "  size code: ${:X} (unused)", h.size_code)?,
            }
            match h.computed_checksum {
                Some(v) => writeln!(
                    out,
                    "  checksum: ${:04X} computed ${v:04X} {}",
                    h.checksum,
                    ok(h.checksum_ok)
                )?,
                None => writeln!(
                    out,
                    "  checksum: ${:04X} not computable from the size code",
                    h.checksum
                )?,
            }
        }
    }
    match &c.codemasters {
        Some(m) if m.pair_ok => {
            writeln!(
                out,
                "codemasters header: banks {}, date {}",
                m.banks,
                hex(&m.date)
            )?;
            writeln!(
                out,
                "  checksum: ${:04X} computed ${:04X} {}",
                m.checksum,
                m.computed,
                ok(m.checksum_ok)
            )?;
            if usize::from(m.banks) * BANK_SIZE != l.rom_bytes {
                writeln!(out, "  declared bank count does not match ROM length")?;
            }
            if !valid_bcd(&m.date) {
                writeln!(out, "  invalid BCD in date or time")?;
            }
        }
        Some(m) if codemasters_damaged_pair_candidate(m) => writeln!(
            out,
            "codemasters header candidate: invalid checksum pair ${:04X}/${:04X}",
            m.checksum, m.checksum_negated
        )?,
        _ => writeln!(out, "codemasters header: none")?,
    }
    writeln!(
        out,
        "mapper: {} ({})",
        c.mapper.kind.name(),
        c.mapper.reason
    )?;
    writeln!(
        out,
        "  stores: {} sega, {} codemasters, {} korea",
        c.mapper.sega_stores, c.mapper.codemasters_stores, c.mapper.korea_stores
    )?;
    Ok(())
}

fn print_text_cv_msx(c: &Cartridge, out: &mut impl Write) -> Result<(), BoxError> {
    if let Some(h) = &c.coleco {
        writeln!(out, "header: ColecoVision at ${:04X}", h.offset)?;
        writeln!(out, "  boot: {}", h.boot.name())?;
        writeln!(out, "  sprite name table: ${:04X}", h.sprite_name_table)?;
        writeln!(out, "  sprite order table: ${:04X}", h.sprite_order_table)?;
        writeln!(out, "  work buffer: ${:04X}", h.work_buffer)?;
        writeln!(out, "  controller map: ${:04X}", h.controller_map)?;
        writeln!(out, "  start: ${:04X}", h.start)?;
        for (n, name) in relift_sms_formats::coleco::VECTOR_NAMES.iter().enumerate() {
            writeln!(out, "  {name}: {}", hex(&h.vectors[n]))?;
        }
        writeln!(out, "  title: {}", h.title)?;
        match h.banking {
            Banking::Plain => writeln!(out, "  banking: plain")?,
            Banking::MegaCart { banks } => writeln!(out, "  banking: MegaCart, {banks} banks")?,
        }
    } else if let Some(h) = &c.msx {
        writeln!(out, "header: MSX AB at ${:04X}", h.offset)?;
        writeln!(out, "  load address: ${:04X}", h.load.addr())?;
        writeln!(out, "  init: ${:04X}", h.init)?;
        writeln!(out, "  statement: ${:04X}", h.statement)?;
        writeln!(out, "  device: ${:04X}", h.device)?;
        writeln!(out, "  text: ${:04X}", h.text)?;
    } else {
        writeln!(out, "header: none")?;
    }
    writeln!(
        out,
        "mapper: {} ({})",
        c.mapper.kind.name(),
        c.mapper.reason
    )?;
    if let Some(s) = &c.msx_stores {
        writeln!(
            out,
            "  stores: {} $6000, {} $7000, {} konami, {} scc, {} ascii8, {} ascii16",
            s.a6000, s.a7000, s.konami, s.scc, s.ascii8, s.ascii16
        )?;
    }
    Ok(())
}
