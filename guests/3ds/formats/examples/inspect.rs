//! Prints what the readers find in a 3DSX, NCCH/CXI, SMDH or CRO file:
//! `cargo run -p relift-3ds-formats --example inspect -- <file>`.

use relift_3ds_formats::bcfnt::Font;
use relift_3ds_formats::romfs::Kind;
use relift_3ds_formats::{Cro, Ncch, RomFs, Smdh, X3dsx, x3dsx};

fn smdh(s: &Smdh) {
    let t = s.preferred_title();
    println!("smdh title: {} | {} | {}", t.short, t.long, t.publisher);
    println!(
        "smdh regions {:#x} flags {:#x} eula {:?}",
        s.settings.regions.0, s.settings.flags, s.settings.eula_version
    );
}

fn romfs(fs: &RomFs) -> Result<(), Box<dyn std::error::Error>> {
    let entries = fs.walk()?;
    let files = entries
        .iter()
        .filter(|e| matches!(e.kind, Kind::File { .. }))
        .count();
    println!("romfs: {} entries, {files} files", entries.len());
    for e in &entries {
        match e.kind {
            Kind::Dir => println!("  {}/", e.path),
            Kind::File { size, .. } => println!("  {} ({size} bytes)", e.path),
        }
    }
    Ok(())
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let mut args = std::env::args().skip(1);
    let path = args
        .next()
        .ok_or("Usage: inspect <file> [--export <name>]")?;
    let query = match args.next().as_deref() {
        None => None,
        Some("--export") => Some(args.next().ok_or("An export name is required.")?),
        Some(_) => return Err("Usage: inspect <file> [--export <name>]".into()),
    };
    if args.next().is_some() {
        return Err("Usage: inspect <file> [--export <name>]".into());
    }
    let bytes = std::fs::read(&path)?;
    if let Some(name) = query {
        match Cro::parse(&bytes)?.lookup_export(&name)? {
            Some(at) => println!(
                "Export {name}: segment {}, offset {}",
                at.segment, at.offset
            ),
            None => println!("Export {name}: not found"),
        }
        return Ok(());
    }
    if matches!(bytes.get(..4), Some(b"CFNT" | b"FFNT")) {
        let font = Font::parse_standalone(&bytes)?;
        println!(
            "Font: {} x {}, line feed {}, baseline {}; {} texture sheets, {} width blocks, {} character maps",
            font.width,
            font.height,
            font.line_feed,
            font.sheets.baseline,
            font.sheets.data.len(),
            font.widths.len(),
            font.maps.len(),
        );
    } else if x3dsx::peek_magic(&bytes)? {
        let x = X3dsx::parse(&bytes)?;
        let h = x.header();
        println!(
            "3DSX: code {:#x} rodata {:#x} data {:#x} bss {:#x}",
            h.code_size, h.rodata_size, h.data_size, h.bss_size
        );
        for (i, c) in x.reloc_counts().iter().enumerate() {
            println!(
                "  segment {i}: {} absolute, {} relative",
                c.absolute, c.relative
            );
        }
        let img = x.load()?;
        println!("loaded {:#x}..{:#x}", img.base, img.end());
        if let Some(s) = x.smdh()? {
            smdh(&Smdh::parse(s)?);
        }
        if let Some(r) = x.romfs()? {
            romfs(&RomFs::parse(r)?)?;
        }
    } else if bytes.get(0x100..0x104) == Some(b"NCCH") {
        let n = Ncch::parse(&bytes)?;
        let h = n.header();
        println!("NCCH {} program {}", h.product_code, h.program_id);
        if let Some(e) = n.exheader()? {
            println!(
                "exheader {} text {:#x} services {:?}",
                e.system.name, e.system.text.address, e.access.local.services
            );
            println!("svcs {:?}", e.access.kernel.allowed_svcs());
        }
        if let Some(fs) = n.exefs()? {
            for e in fs.entries() {
                println!("exefs {} {} bytes", e.name, e.size);
            }
            if let Some(i) = fs.file("icon") {
                smdh(&Smdh::parse(i)?);
            }
        }
        if let Some(fs) = n.romfs()? {
            romfs(&fs)?;
        }
    } else if bytes.starts_with(b"SMDH") {
        smdh(&Smdh::parse(&bytes)?);
    } else if bytes
        .get(0x80..0x84)
        .is_some_and(|m| m == b"CRO0" || m == b"FIXD")
    {
        let c = Cro::parse(&bytes)?;
        println!("CRO {}", c.name()?);
        println!("  segments {:?}", c.segments()?);
        println!("  exports {}", c.exports()?.len());
        for m in c.imports()? {
            println!("  imports from {}: {}", m.name, m.imports.len());
        }
    } else {
        return Err("not a 3DSX, NCCH, SMDH or CRO file".into());
    }
    Ok(())
}
