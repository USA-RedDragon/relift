//! Lists the shared-cache images [`relift_macos::images::reached`] finds
//! for the libraries a program links.
//!
//! `cargo run --release -p relift-macos --example eager -- <cache main file> <install path>...`

fn main() -> Result<(), String> {
    let args: Vec<String> = std::env::args().collect();
    let cache = relift_macos_formats::dsc::Cache::open(std::path::Path::new(
        args.get(1)
            .ok_or("usage: eager <cache> <install path>...")?,
    ))?;
    let roots: Vec<&str> = args[2..].iter().map(String::as_str).collect();
    let all = relift_macos::images::reached(&cache, &roots)?;
    for i in &all {
        println!("{}", i.path);
    }
    eprintln!("{} images", all.len());
    Ok(())
}
