//! Text and JSON summaries of an E32 image, a SIS installer, a
//! multi-bitmap file, a resource file or a drive tree, for the `info`
//! example and for tests.

use crate::drive::Drive;
use crate::e32::{E32Image, ImageKind};
use crate::mbm::Mbm;
use crate::rsc::Rsc;
use crate::sis::{Line, Sis};
use std::fmt::Write as _;

fn json_str(s: &str) -> String {
    let mut out = String::from("\"");
    for c in s.chars() {
        match c {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            c if (c as u32) < 0x20 => {
                let _ = write!(out, "\\u{:04x}", c as u32);
            }
            c => out.push(c),
        }
    }
    out.push('"');
    out
}

fn kind_name(k: ImageKind) -> String {
    match k {
        ImageKind::Exe => "exe".to_string(),
        ImageKind::Dll => "dll".to_string(),
        ImageKind::App { uid } => format!("app {uid:#010x}"),
        ImageKind::Other { uid1 } => format!("other {uid1:#010x}"),
    }
}

/// A text summary of an image.
pub fn e32_text(img: &E32Image) -> String {
    let h = &img.header;
    let mut s = String::new();
    let _ = writeln!(s, "E32 image: {}", kind_name(img.kind()));
    let _ = writeln!(
        s,
        "uids: {:#010x} {:#010x} {:#010x} (check {:#010x})",
        h.uids[0], h.uids[1], h.uids[2], h.uid_check
    );
    let _ = writeln!(s, "cpu: {:?}", h.cpu);
    let _ = writeln!(
        s,
        "version: {}.{:02}({})",
        h.version.0, h.version.1, h.version.2
    );
    let _ = writeln!(
        s,
        "flags: {:#x} dll={} no-call-entry={} fixed={}",
        h.flags.0,
        h.flags.dll(),
        h.flags.no_call_entry(),
        h.flags.fixed_address()
    );
    let _ = writeln!(
        s,
        "code: {:#x} bytes (text {:#x}) at {:#010x}, entry {:#x}",
        h.code_size, h.text_size, h.code_base, h.entry
    );
    let _ = writeln!(
        s,
        "data: {:#x} bytes, bss {:#x}, at {:#010x}",
        h.data_size, h.bss_size, h.data_base
    );
    let _ = writeln!(
        s,
        "heap: {:#x}..{:#x}, stack {:#x}, priority {:?}",
        h.heap_min, h.heap_max, h.stack, h.priority
    );
    let _ = writeln!(s, "imports: {} DLLs", img.imports.len());
    for i in &img.imports {
        let ords: Vec<String> = i.ordinals.iter().map(u32::to_string).collect();
        let _ = writeln!(s, "  {}: {}", i.dll, ords.join(" "));
    }
    let _ = writeln!(s, "exports: {}", img.exports.len());
    let _ = writeln!(
        s,
        "relocations: code {}, data {}",
        img.code_relocs.len(),
        img.data_relocs.len()
    );
    s
}

/// A JSON summary of an image.
pub fn e32_json(img: &E32Image) -> String {
    let h = &img.header;
    let imports: Vec<String> = img
        .imports
        .iter()
        .map(|i| {
            let ords: Vec<String> = i.ordinals.iter().map(u32::to_string).collect();
            format!(
                "{{\"dll\":{},\"ordinals\":[{}]}}",
                json_str(&i.dll),
                ords.join(",")
            )
        })
        .collect();
    let exports: Vec<String> = img
        .exports
        .iter()
        .map(|e| e.code_offset.to_string())
        .collect();
    format!(
        "{{\"format\":\"e32\",\"kind\":{},\"uids\":[{},{},{}],\"cpu\":{},\"flags\":{},\"code_size\":{},\"text_size\":{},\"data_size\":{},\"bss_size\":{},\"entry\":{},\"code_base\":{},\"data_base\":{},\"imports\":[{}],\"exports\":[{}],\"code_relocs\":{},\"data_relocs\":{}}}\n",
        json_str(&kind_name(img.kind())),
        h.uids[0],
        h.uids[1],
        h.uids[2],
        h.cpu.raw(),
        h.flags.0,
        h.code_size,
        h.text_size,
        h.data_size,
        h.bss_size,
        h.entry,
        h.code_base,
        h.data_base,
        imports.join(","),
        exports.join(","),
        img.code_relocs.len(),
        img.data_relocs.len()
    )
}

fn line_text(l: &Line) -> String {
    match l {
        Line::File(f) => format!(
            "file {:?} {} ({} versions)",
            f.file_type,
            f.target,
            f.parts.len()
        ),
        Line::Options { options, .. } => format!("options ({})", options.len()),
        Line::If(_) => "if".to_string(),
        Line::ElseIf(_) => "elseif".to_string(),
        Line::Else => "else".to_string(),
        Line::EndIf => "endif".to_string(),
    }
}

/// A text summary of an installer.
pub fn sis_text(sis: &Sis) -> String {
    let h = &sis.header;
    let mut s = String::new();
    let _ = writeln!(s, "SIS installer: {:?}, {:?}", h.release, h.kind);
    let _ = writeln!(s, "uid: {:#010x}", h.uids[0]);
    let _ = writeln!(s, "version: {}.{:02}", h.major, h.minor);
    let _ = writeln!(s, "name: {}", sis.component_names.join(" / "));
    let _ = writeln!(s, "languages: {:?}", sis.languages);
    let _ = writeln!(
        s,
        "options: {:#x} compressed={}",
        h.options.0,
        h.compressed()
    );
    let _ = writeln!(s, "lines: {}", sis.lines.len());
    for l in sis.install_order() {
        let _ = writeln!(s, "  {}", line_text(l));
    }
    let _ = writeln!(s, "requisites: {}", sis.requisites.len());
    for r in &sis.requisites {
        let _ = writeln!(
            s,
            "  {:#010x} {}.{:02} {}",
            r.uid,
            r.major,
            r.minor,
            r.names.join(" / ")
        );
    }
    let _ = writeln!(
        s,
        "certificates: {}",
        sis.certificates.map_or(0, |c| c.count)
    );
    s
}

/// A JSON summary of an installer.
pub fn sis_json(sis: &Sis) -> String {
    let h = &sis.header;
    let files: Vec<String> = sis
        .install_order()
        .filter_map(|l| match l {
            Line::File(f) => Some(format!(
                "{{\"type\":{},\"target\":{},\"versions\":{}}}",
                f.file_type.raw(),
                json_str(&f.target),
                f.parts.len()
            )),
            _ => None,
        })
        .collect();
    let names: Vec<String> = sis.component_names.iter().map(|n| json_str(n)).collect();
    let langs: Vec<String> = sis.languages.iter().map(u16::to_string).collect();
    format!(
        "{{\"format\":\"sis\",\"release\":{},\"uid\":{},\"version\":[{},{}],\"names\":[{}],\"languages\":[{}],\"compressed\":{},\"files\":[{}],\"requisites\":{},\"certificates\":{}}}\n",
        json_str(&format!("{:?}", h.release)),
        h.uids[0],
        h.major,
        h.minor,
        names.join(","),
        langs.join(","),
        h.compressed(),
        files.join(","),
        sis.requisites.len(),
        sis.certificates.map_or(0, |c| c.count)
    )
}

/// A text summary of a drive tree.
pub fn drive_text(drive: &Drive) -> String {
    let mut s = String::new();
    let _ = writeln!(s, "drive: {} apps", drive.apps.len());
    for a in &drive.apps {
        let _ = writeln!(s, "  {} {:#010x} ({} files)", a.name, a.uid, a.files.len());
    }
    s
}

/// A JSON summary of a drive tree.
pub fn drive_json(drive: &Drive) -> String {
    let apps: Vec<String> = drive
        .apps
        .iter()
        .map(|a| {
            let files: Vec<String> = a.files.iter().map(|f| json_str(&f.name)).collect();
            format!(
                "{{\"name\":{},\"uid\":{},\"files\":[{}]}}",
                json_str(&a.name),
                a.uid,
                files.join(",")
            )
        })
        .collect();
    format!("{{\"format\":\"drive\",\"apps\":[{}]}}\n", apps.join(","))
}

/// A text summary of a multi-bitmap file.
pub fn mbm_text(mbm: &Mbm) -> String {
    let mut s = String::new();
    let _ = writeln!(s, "multi-bitmap file: {} bitmaps", mbm.bitmaps.len());
    for b in &mbm.bitmaps {
        let h = &b.header;
        let state = match b.rgba() {
            Ok(_) => String::new(),
            Err(e) => format!(", {e}"),
        };
        let _ = writeln!(
            s,
            "  {}: {}x{} {:?} {:?} at {:#x} ({}x{} twips){state}",
            b.index,
            h.width,
            h.height,
            b.mode,
            b.compression,
            b.offset,
            h.twips_width,
            h.twips_height
        );
    }
    s
}

/// A JSON summary of a multi-bitmap file.
pub fn mbm_json(mbm: &Mbm) -> String {
    let bitmaps: Vec<String> = mbm
        .bitmaps
        .iter()
        .map(|b| {
            let h = &b.header;
            format!(
                "{{\"offset\":{},\"width\":{},\"height\":{},\"bpp\":{},\"color\":{},\"mode\":{},\"compression\":{},\"decodes\":{}}}",
                b.offset,
                h.width,
                h.height,
                h.bpp,
                h.color,
                json_str(&format!("{:?}", b.mode)),
                json_str(&format!("{:?}", b.compression)),
                b.rgba().is_ok()
            )
        })
        .collect();
    format!(
        "{{\"format\":\"mbm\",\"bitmaps\":[{}]}}\n",
        bitmaps.join(",")
    )
}

/// A text summary of a resource file.
pub fn rsc_text(rsc: &Rsc) -> String {
    let mut s = String::new();
    let _ = writeln!(
        s,
        "resource file: {:?}, {} resources",
        rsc.kind,
        rsc.count()
    );
    if let Some(u) = rsc.uids {
        let _ = writeln!(s, "  UIDs {:#010x} {:#010x} {:#010x}", u[0], u[1], u[2]);
    }
    if let Some(o) = rsc.offset() {
        let _ = writeln!(s, "  offset {o:#x}");
    }
    for i in 1..=rsc.count() {
        let unicode = if rsc.is_compressed(i) {
            " (compressed Unicode)"
        } else {
            ""
        };
        let _ = match rsc.resource(i) {
            Ok(d) => writeln!(s, "  {i}: {} bytes{unicode}", d.len()),
            Err(e) => writeln!(s, "  {i}: {e}"),
        };
    }
    s
}

/// A JSON summary of a resource file.
pub fn rsc_json(rsc: &Rsc) -> String {
    let resources: Vec<String> = (1..=rsc.count())
        .map(|i| {
            let d = rsc.resource(i);
            format!(
                "{{\"size\":{},\"unicode\":{},\"decodes\":{}}}",
                d.as_ref().map_or(0, Vec::len),
                rsc.is_compressed(i),
                d.is_ok()
            )
        })
        .collect();
    let uids = match rsc.uids {
        Some(u) => format!("[{},{},{}]", u[0], u[1], u[2]),
        None => "null".to_string(),
    };
    let offset = rsc.offset().map_or("null".to_string(), |o| o.to_string());
    format!(
        "{{\"format\":\"rsc\",\"kind\":{},\"uids\":{},\"offset\":{},\"resources\":[{}]}}\n",
        json_str(&format!("{:?}", rsc.kind)),
        uids,
        offset,
        resources.join(",")
    )
}
