//! Prints a summary of a CE PE image, a CAB installer or an extracted
//! installer folder: `cargo run -p relift-wince-formats --example info -- [--json] <path>`.

use relift_wince_formats::cab::Archive;
use relift_wince_formats::install::{Install, Options, Target, Tree};
use relift_wince_formats::pe::{Image, ImportRef, ResId};
use relift_wince_formats::res::{self, Decoded};
use std::fmt::Write;
use std::path::PathBuf;

fn esc(s: &str) -> String {
    let mut o = String::from("\"");
    for c in s.chars() {
        match c {
            '"' => o.push_str("\\\""),
            '\\' => o.push_str("\\\\"),
            c if (c as u32) < 0x20 => {
                let _ = write!(o, "\\u{:04x}", c as u32);
            }
            c => o.push(c),
        }
    }
    o.push('"');
    o
}

fn list(items: Vec<String>) -> String {
    format!("[{}]", items.join(","))
}

fn res_id(id: &ResId) -> String {
    match id {
        ResId::Id(n) => n.to_string(),
        ResId::Name(s) => s.clone(),
    }
}

fn describe(d: &Result<Decoded, res::Error>) -> (String, String) {
    match d {
        Err(e) => ("error".into(), e.to_string()),
        Ok(Decoded::Strings(s)) => ("strings".into(), format!("{} strings", s.len())),
        Ok(Decoded::Dialog(d)) => (
            "dialog".into(),
            format!(
                "{}{} items, title {:?}",
                if d.extended { "extended, " } else { "" },
                d.items.len(),
                d.title
            ),
        ),
        Ok(Decoded::Menu(m)) => (
            "menu".into(),
            format!(
                "{}{} top items",
                if m.extended { "extended, " } else { "" },
                m.items.len()
            ),
        ),
        Ok(Decoded::Accelerators(a)) => ("accelerators".into(), format!("{} entries", a.len())),
        Ok(Decoded::Bitmap { width, height, bpp }) => {
            ("bitmap".into(), format!("{width}x{height} {bpp} bpp"))
        }
        Ok(Decoded::IconGroup(g)) => ("icon group".into(), format!("{} images", g.len())),
        Ok(Decoded::CursorGroup(g)) => ("cursor group".into(), format!("{} images", g.len())),
        Ok(Decoded::Icon { width, height, png }) => (
            "icon".into(),
            format!("{width}x{height}{}", if *png { " png" } else { "" }),
        ),
        Ok(Decoded::Cursor {
            width,
            height,
            hotspot,
        }) => (
            "cursor".into(),
            format!("{width}x{height} hot spot {},{}", hotspot.0, hotspot.1),
        ),
        Ok(Decoded::Version(v)) => (
            "version".into(),
            format!("{} string tables", v.tables.len()),
        ),
        Ok(Decoded::MenuBar(m)) => ("menu bar".into(), format!("{} buttons", m.buttons.len())),
        Ok(Decoded::RcData { len }) => ("rcdata".into(), format!("{len} bytes")),
        Ok(Decoded::Other { len }) => ("other".into(), format!("{len} bytes")),
    }
}

fn pe_report(bytes: &[u8], json: bool) -> Result<String, String> {
    let img = Image::parse(bytes).map_err(|e| e.to_string())?;
    let imports: Vec<(String, usize, usize)> = img
        .imports
        .iter()
        .map(|d| {
            let ords = d
                .entries
                .iter()
                .filter(|e| matches!(e, ImportRef::Ordinal(_)))
                .count();
            (d.name.clone(), d.entries.len(), ords)
        })
        .collect();
    let exports = img.exports.as_ref().map_or(0, |e| e.entries.len());
    let decoded: Vec<(String, String, String, String)> = res::decode_all(&img)
        .iter()
        .map(|(r, d)| {
            let (kind, detail) = describe(d);
            (res_id(&r.kind), res_id(&r.name), kind, detail)
        })
        .collect();
    let relocs: usize = img.relocs.iter().map(|b| b.entries.len()).sum();
    if json {
        let secs = img
            .sections
            .iter()
            .map(|s| {
                format!(
                    "{{\"name\":{},\"rva\":{},\"size\":{},\"flags\":{}}}",
                    esc(&s.name),
                    s.virtual_address,
                    s.virtual_size,
                    s.flags
                )
            })
            .collect();
        let imps = imports
            .iter()
            .map(|(n, c, o)| {
                format!(
                    "{{\"dll\":{},\"entries\":{},\"ordinals\":{}}}",
                    esc(n),
                    c,
                    o
                )
            })
            .collect();
        let rs = decoded
            .iter()
            .map(|(t, n, k, d)| {
                format!(
                    "{{\"type\":{},\"name\":{},\"decoded\":{},\"detail\":{}}}",
                    esc(t),
                    esc(n),
                    esc(k),
                    esc(d)
                )
            })
            .collect();
        return Ok(format!(
            "{{\"kind\":\"pe\",\"cpu\":{},\"machine\":{},\"subsystem\":{},\"ce_version\":[{},{}],\"dll\":{},\"image_base\":{},\"entry\":{},\"size_of_image\":{},\"sections\":{},\"imports\":{},\"exports\":{},\"relocations\":{},\"pdata\":{},\"resources\":{},\"tls\":{}}}\n",
            esc(img.cpu.name()),
            img.cpu.machine(),
            img.subsystem,
            img.subsystem_version.0,
            img.subsystem_version.1,
            img.is_dll,
            img.image_base,
            img.entry,
            img.size_of_image,
            list(secs),
            list(imps),
            exports,
            relocs,
            img.pdata.len(),
            list(rs),
            img.tls.is_some()
        ));
    }
    let mut o = String::new();
    let _ = writeln!(
        o,
        "Windows CE {} {}.{}, {}",
        if img.is_dll { "DLL" } else { "program" },
        img.subsystem_version.0,
        img.subsystem_version.1,
        img.cpu.name()
    );
    let _ = writeln!(
        o,
        "base {:#x} entry {:#x} image {:#x} bytes",
        img.image_base, img.entry, img.size_of_image
    );
    for s in &img.sections {
        let _ = writeln!(
            o,
            "section {:8} rva {:#07x} size {:#07x}",
            s.name, s.virtual_address, s.virtual_size
        );
    }
    for (n, c, ords) in &imports {
        let _ = writeln!(o, "import {n}: {c} entries, {ords} by ordinal");
    }
    let _ = writeln!(
        o,
        "{exports} exports, {relocs} relocations, {} pdata, {} resources",
        img.pdata.len(),
        img.resources.len()
    );
    for (t, n, k, d) in &decoded {
        let _ = writeln!(o, "resource {t}/{n}: {k}, {d}");
    }
    Ok(o)
}

fn install_report(
    source: &mut dyn relift_wince_formats::install::Source,
    json: bool,
) -> Result<String, String> {
    let plan = Install::from_source(source, &Target::default(), &Options::default())
        .map_err(|e| e.to_string())?;
    if json {
        let files = plan
            .files
            .iter()
            .map(|f| {
                format!(
                    "{{\"path\":{},\"member\":{}}}",
                    esc(&f.path),
                    esc(&f.member)
                )
            })
            .collect();
        return Ok(format!(
            "{{\"kind\":\"install\",\"app\":{},\"provider\":{},\"install_dir\":{},\"files\":{},\"registry\":{},\"shortcuts\":{}}}\n",
            esc(&plan.app_name),
            esc(&plan.provider),
            esc(&plan.install_dir),
            list(files),
            plan.registry.len(),
            plan.shortcuts.len()
        ));
    }
    let mut o = String::new();
    let _ = writeln!(
        o,
        "{} by {} -> {}",
        plan.app_name, plan.provider, plan.install_dir
    );
    for f in &plan.files {
        let _ = writeln!(o, "file {} <- {}", f.path, f.member);
    }
    let _ = writeln!(
        o,
        "{} registry values, {} shortcuts",
        plan.registry.len(),
        plan.shortcuts.len()
    );
    Ok(o)
}

fn run(path: &PathBuf, json: bool) -> Result<String, String> {
    if path.is_dir() {
        let mut tree = Tree::open(path).map_err(|e| e.to_string())?;
        return install_report(&mut tree, json);
    }
    let bytes = std::fs::read(path).map_err(|e| e.to_string())?;
    if relift_wince_formats::is_cab(&bytes) {
        let mut cab = Archive::open(&bytes).map_err(|e| e.to_string())?;
        let mut o = String::new();
        if !json {
            for f in cab.folders() {
                let _ = writeln!(o, "folder {}: {} members", f.compression, f.members);
            }
        }
        o.push_str(&install_report(&mut cab, json)?);
        return Ok(o);
    }
    pe_report(&bytes, json)
}

fn main() {
    let mut json = false;
    let mut path = None;
    for a in std::env::args_os().skip(1) {
        if a == "--json" {
            json = true;
        } else {
            path = Some(PathBuf::from(a));
        }
    }
    let Some(path) = path else {
        eprintln!("usage: info [--json] <program.exe | installer.cab | folder>");
        std::process::exit(2);
    };
    match run(&path, json) {
        Ok(text) => print!("{text}"),
        Err(e) => {
            eprintln!("error: {e}");
            std::process::exit(1);
        }
    }
}
