//! Lists the shared-cache images a program links, directly or not, with
//! each image's `__TEXT` size and the total: what the macOS guest lifts
//! for it.
//!
//! `cargo run -p relift-macos-formats --example closure -- <cache main file> <program> [arch]`

use relift_macos_formats::dsc::Cache;
use relift_objfile::macho;

fn main() -> Result<(), String> {
    let args: Vec<String> = std::env::args().collect();
    let (Some(cache), Some(prog)) = (args.get(1), args.get(2)) else {
        return Err("usage: closure <cache main file> <program> [arch]".into());
    };
    let want = args.get(3).map_or("arm64e", String::as_str);
    let c = Cache::open(std::path::Path::new(cache))?;
    let bytes = std::fs::read(prog).map_err(|e| format!("{prog}: {e}"))?;
    let thin = macho::thin_files(&bytes).map_err(|e| e.to_string())?;
    let (_, t) = thin
        .iter()
        .find(|(s, _)| s.arch_name() == want)
        .ok_or_else(|| format!("{prog} has no {want} slice"))?;
    let m = macho::parse_macho(t).map_err(|e| e.to_string())?;
    let roots: Vec<&str> = m.dylibs.iter().map(|d| d.name.as_str()).collect();
    let all = c.closure(&roots)?;
    let mut total = 0;
    for i in &all {
        let text = c
            .commands(i.addr)?
            .segment_commands
            .iter()
            .find(|s| s.name == "__TEXT")
            .map_or(0, |s| s.vmsize);
        total += text;
        println!("{:#x} {:>9} {}", i.addr, text, i.path);
    }
    println!("{} images, {} bytes of __TEXT", all.len(), total);
    Ok(())
}
