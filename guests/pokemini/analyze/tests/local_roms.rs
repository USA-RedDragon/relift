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
        let budget = std::env::var("RELIFT_POKEMINI_BUDGET")
            .ok()
            .and_then(|b| b.parse().ok())
            .unwrap_or(relift_pokemini_analyze::Config::default().budget);
        let watch = std::env::var("RELIFT_POKEMINI_WATCH")
            .ok()
            .and_then(|w| u32::from_str_radix(&w, 16).ok());
        let r = relift_pokemini_analyze::analyze(
            &rom,
            relift_pokemini_analyze::Config { budget, watch },
        );
        for w in &r.watched {
            println!("  watch {w}");
        }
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
        if std::env::var_os("RELIFT_POKEMINI_CONTEXT").is_some() {
            for l in r.unresolved.keys().take(8) {
                let mut at = l.addr;
                let mut chain = Vec::new();
                while let Some(p) = r.preds.get(&at) {
                    if chain.len() > 12 || chain.contains(p) {
                        break;
                    }
                    chain.push(*p);
                    at = *p;
                }
                println!("    {:06x} preds {chain:x?}", l.addr);
            }
        }
    }
}
