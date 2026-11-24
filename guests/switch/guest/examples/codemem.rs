//! Prints, per exefs directory given, whether its program can rewrite its
//! code ([`relift_switch::codemem`]) and so gets the entry guard.

use relift_switch::program::{module, place};
use relift_switch_formats::nso::Nso;

fn main() {
    for dir in std::env::args().skip(1) {
        let mut mods = Vec::new();
        let Ok(entries) = std::fs::read_dir(&dir) else {
            println!("{dir}: unreadable");
            continue;
        };
        let mut names: Vec<_> = entries.filter_map(|e| e.ok()).map(|e| e.path()).collect();
        names.sort();
        for p in names {
            let Ok(bytes) = std::fs::read(&p) else {
                continue;
            };
            if let Ok(nso) = Nso::parse(&bytes) {
                let name = p
                    .file_name()
                    .map_or_else(String::new, |n| n.to_string_lossy().into_owned());
                mods.push((name, nso));
            }
        }
        let placed = place(mods);
        let modules: Vec<_> = placed.iter().map(module).collect();
        match relift_switch::codemem::rewrites_code(&modules) {
            Some(why) => println!("{dir}: {} modules, guard ({why})", modules.len()),
            None => println!("{dir}: {} modules, no guard", modules.len()),
        }
    }
}
