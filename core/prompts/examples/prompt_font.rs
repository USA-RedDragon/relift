//! Makes a prompt font outside a build, to look at the drawings:
//!
//! ```sh
//! cargo run -p relift-prompts --example prompt_font -- <relift.toml> <platform> <font> <label font> <out dir>
//! ```
//!
//! `<font>` and `<label font>` are plain OpenType or TrueType files (unwrapped from any container); `<platform>` is
//! the guest platform whose native ports give the default bindings. Writes `<out dir>/<family>.otf` for each drawn
//! family with that family's own variant written in, and `<out dir>/overlay.bin`.

use std::path::PathBuf;

use relift_input::{Bindings, native_ports};
use relift_prompts::build::{DRAWN, build_font};
use relift_prompts::font::FontOutlines;
use relift_prompts::overlay::{self, File};
use relift_prompts::table::Table;

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let [manifest, platform, font, label, out] = a.as_slice() else {
        return Err(
            "usage: prompt_font <relift.toml> <platform> <font> <label font> <out dir>".into(),
        );
    };
    let doc: toml::Table = toml::from_str(&std::fs::read_to_string(manifest)?)?;
    let table = Table::from_manifest(&doc)?.ok_or("no [prompts] table")?;
    let entry = table.fonts.first().ok_or("no [[prompts.font]]")?;
    let letters = FontOutlines::read(&std::fs::read(label)?)?;
    let bindings = Bindings::defaults(&native_ports(platform)?);
    let made = build_font(
        &std::fs::read(font)?,
        &entry.codes,
        &entry.families,
        &letters,
        &bindings,
        &DRAWN,
        table.box_fit,
    )?;
    let out = PathBuf::from(out);
    std::fs::create_dir_all(&out)?;
    for family in DRAWN {
        let mut bytes = made.font.bytes.clone();
        for slot in &made.slots {
            if let Some(v) = slot
                .variants
                .iter()
                .find(|v| v.family == family as u8 && v.inputs.is_empty())
            {
                for r in &v.runs {
                    let at = r.offset as usize;
                    bytes[at..at + r.bytes.len()].copy_from_slice(&r.bytes);
                }
            }
        }
        relift_cache::write_if_changed(&out.join(format!("{}.otf", family.name())), &bytes)?;
    }
    let files = [File {
        path: entry.file.clone(),
        made: "0".into(),
        size: made.font.bytes.len() as u64,
        seek: false,
        base: true,
        anchors: Vec::new(),
        samples: Vec::new(),
        slots: made.slots,
    }];
    relift_cache::write_if_changed(&out.join(overlay::FILE), &overlay::write(&files))?;
    println!(
        "{} glyphs added, font {} bytes",
        made.added,
        made.font.bytes.len()
    );
    Ok(())
}
