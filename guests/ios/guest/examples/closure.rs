//! Prints the image closure of an app over the Mac's shared cache:
//! `cargo run -p relift-ios --example closure -- <app.ipa | App.app | Mach-O> <cache main file>`.

use std::path::Path;

fn run(args: &[String]) -> Result<String, String> {
    let cache = relift_macos_formats::dsc::Cache::open(Path::new(&args[2]))?;
    Ok(relift_ios::closure::closure(Path::new(&args[1]), &cache)?.render())
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() != 3 {
        eprintln!("usage: closure <app.ipa | App.app | Mach-O> <cache main file>");
        std::process::exit(2);
    }
    match run(&args) {
        Ok(text) => print!("{text}"),
        Err(e) => {
            eprintln!("error: {e}");
            std::process::exit(1);
        }
    }
}
