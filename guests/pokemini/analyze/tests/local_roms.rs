//! Discovery on the cartridge images in the directory
//! `RELIFT_POKEMINI_ROMS` names (a local set of homebrew images, never
//! committed): one line per image with the instructions, blocks and banks
//! found and the misses. Ignored without the variable.

#[test]
fn discovery_on_local_images() {
    let Some(dir) = std::env::var_os("RELIFT_POKEMINI_ROMS") else {
        return;
    };
    let mut paths: Vec<_> = std::fs::read_dir(dir)
        .expect("lists")
        .filter_map(|e| e.ok().map(|e| e.path()))
        .collect();
    paths.sort();
    for p in paths {
        let Ok(rom) = std::fs::read(&p) else {
            continue;
        };
        let t = std::time::Instant::now();
        let mut config = relift_pokemini_analyze::Config::default();
        if let Some(b) = std::env::var("RELIFT_POKEMINI_BUDGET")
            .ok()
            .and_then(|b| b.parse().ok())
        {
            config.budget = b;
        }
        let r = relift_pokemini_analyze::analyze(&rom, config);
        let banks: std::collections::BTreeSet<u8> = r.blocks().iter().map(|(_, b)| *b).collect();
        println!(
            "{}\t{} insns\t{} entries\t{} slots\t{} banks\t{} bios calls\t{} misses\t{:?}\t{:.1}s",
            p.file_name().unwrap_or_default().to_string_lossy(),
            r.instructions.len(),
            r.entries.len(),
            r.slots.len(),
            banks.len(),
            r.bios_calls.len(),
            r.unresolved.len(),
            r.stats,
            t.elapsed().as_secs_f64()
        );
        for line in r.stop_report().lines().take(8) {
            println!("    {line}");
        }
    }
}
