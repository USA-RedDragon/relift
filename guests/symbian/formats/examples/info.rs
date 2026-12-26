//! Prints a summary of an E32 image, a SIS installer, a multi-bitmap file,
//! a resource file or a drive tree:
//! `cargo run -p relift-symbian-formats --example info -- [--json] <path>`.

use relift_symbian_formats::drive::Drive;
use relift_symbian_formats::e32::E32Image;
use relift_symbian_formats::mbm::{Mbm, UID_MBM, UID_ROM_MBM, UID_STORE};
use relift_symbian_formats::report;
use relift_symbian_formats::rsc::{Rsc, UID_COMPRESSED, UID_DICTIONARY};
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
        eprintln!(
            "usage: info [--json] <file.sis | file.app | file.mbm | file.rsc | drive folder>"
        );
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
    let uid = |at: usize| {
        bytes
            .get(at..at + 4)
            .map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    };
    let uid1 = uid(0);
    if uid1 == Some(UID_ROM_MBM) || (uid1 == Some(UID_STORE) && uid(4) == Some(UID_MBM)) {
        let mbm = Mbm::parse(&bytes).unwrap_or_else(|e| fail(e));
        if json {
            print!("{}", report::mbm_json(&mbm));
        } else {
            print!("{}", report::mbm_text(&mbm));
        }
    } else if uid1 == Some(UID_COMPRESSED) || uid1 == Some(UID_DICTIONARY) || is_resource(&path) {
        let rsc = Rsc::parse(&bytes).unwrap_or_else(|e| fail(e));
        if json {
            print!("{}", report::rsc_json(&rsc));
        } else {
            print!("{}", report::rsc_text(&rsc));
        }
    } else if uid(8) == Some(UID_SIS) {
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

fn is_resource(path: &std::path::Path) -> bool {
    let ext = path
        .extension()
        .map(|e| e.to_string_lossy().to_ascii_lowercase())
        .unwrap_or_default();
    ext == "rsc"
        || (ext.len() == 3 && ext.starts_with('r') && ext[1..].bytes().all(|b| b.is_ascii_digit()))
}
