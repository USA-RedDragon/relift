//! Prints the manifest of an IPA or an extracted `.app`:
//! `cargo run -p relift-ios-formats --example manifest -- <path>`.

use relift_ios_formats::bundle::App;
use relift_ios_formats::manifest::Manifest;
use std::path::PathBuf;

fn main() {
    let Some(path) = std::env::args_os().nth(1).map(PathBuf::from) else {
        eprintln!("usage: manifest <app.ipa | App.app>");
        std::process::exit(2);
    };
    match App::open(&path) {
        Ok(app) => print!("{}", Manifest::of(&app).render()),
        Err(e) => {
            eprintln!("error: {e}");
            std::process::exit(1);
        }
    }
}
