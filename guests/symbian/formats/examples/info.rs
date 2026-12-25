//! Prints a summary of an E32 image, a SIS installer or a drive tree:
//! `cargo run -p relift-symbian-formats --example info -- [--json] <path>`.

use relift_symbian_formats::drive::Drive;
use relift_symbian_formats::e32::E32Image;
use relift_symbian_formats::report;
use relift_symbian_formats::sis::{Sis, UID_SIS};
use std::path::PathBuf;

fn fail(e: impl std::fmt::Display) -> ! {
    eprintln!("error: {e}");
    std::process::exit(1);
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
        eprintln!("usage: info [--json] <file.sis | file.app | drive folder>");
        std::process::exit(2);
    };
    if path.is_dir() {
        let drive = Drive::open(&path).unwrap_or_else(|e| fail(e));
        if json {
            print!("{}", report::drive_json(&drive));
        } else {
            print!("{}", report::drive_text(&drive));
        }
        return;
    }
    let bytes = std::fs::read(&path).unwrap_or_else(|e| fail(e));
    let uid3 = bytes
        .get(8..12)
        .map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]));
    if uid3 == Some(UID_SIS) {
        let sis = Sis::parse(&bytes).unwrap_or_else(|e| fail(e));
        if json {
            print!("{}", report::sis_json(&sis));
        } else {
            print!("{}", report::sis_text(&sis));
        }
    } else {
        let img = E32Image::parse(&bytes).unwrap_or_else(|e| fail(e));
        if json {
            print!("{}", report::e32_json(&img));
        } else {
            print!("{}", report::e32_text(&img));
        }
    }
}
