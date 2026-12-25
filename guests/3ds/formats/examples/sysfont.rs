//! Prints the runtime's system font asset, built from the glyph source:
//! `cargo run -p relift-3ds-formats --example sysfont > runtime/guests/3ds/sysfont.c`,
//! or with `--bcfnt` the BCFNT file itself.

use std::io::Write;

use relift_3ds_formats::sysfont;

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let font = sysfont::build(sysfont::GLYPHS)?;
    let bytes = match args.as_slice() {
        [flag] if flag == "--bcfnt" => font.to_bytes(),
        [] => sysfont::c_source(&font).into_bytes(),
        _ => return Err("usage: sysfont [--bcfnt] > <out>".into()),
    };
    std::io::stdout().lock().write_all(&bytes)?;
    Ok(())
}
