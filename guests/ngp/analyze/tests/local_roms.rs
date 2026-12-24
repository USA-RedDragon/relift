//! Discovery on the cartridge images in the directory `RELIFT_NGP_ROMS`
//! names (a local set, never committed): one line per image with the
//! instructions found and the unresolved sites. Ignored without the
//! variable.

#[test]
fn discovery_on_local_images() {
    let Some(dir) = std::env::var_os("RELIFT_NGP_ROMS") else {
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
        let budget = std::env::var("RELIFT_NGP_BUDGET")
            .ok()
            .and_then(|b| b.parse().ok())
            .unwrap_or(relift_ngp_analyze::Config::default().budget);
        let watch = std::env::var("RELIFT_NGP_WATCH")
            .ok()
            .and_then(|w| u32::from_str_radix(&w, 16).ok());
        let r = relift_ngp_analyze::analyze(&rom, relift_ngp_analyze::Config { budget, watch });
        for w in &r.watched {
            println!("  watch {w}");
        }
        if let Some((lo, hi)) = std::env::var("RELIFT_NGP_RANGE").ok().and_then(|v| {
            let (a, b) = v.split_once('-')?;
            Some((
                u32::from_str_radix(a, 16).ok()?,
                u32::from_str_radix(b, 16).ok()?,
            ))
        }) {
            for (l, n) in &r.instructions {
                if (lo..hi).contains(&l.addr) {
                    let o = (l.addr - 0x20_0000) as usize;
                    println!(
                        "  insn {:06x} {:02x?}",
                        l.addr,
                        &rom[o..o + usize::from(*n)]
                    );
                }
            }
        }
        println!(
            "{}\t{} insns\t{} entries\t{} vectors\t{} bios\t{} unresolved\t{:?}\t{:.1}s",
            p.file_name().unwrap_or_default().to_string_lossy(),
            r.instructions.len(),
            r.entries.len(),
            r.vectors.len(),
            r.bios_exits.len(),
            r.unresolved.len(),
            r.stats,
            t.elapsed().as_secs_f64()
        );
        for (l, k) in r.unresolved.iter().take(8) {
            println!("    {:06x} {:?} {:?}", l.addr, l.src, k);
            if std::env::var_os("RELIFT_NGP_CONTEXT").is_some() {
                let mut at = l.addr;
                let mut chain = Vec::new();
                while let Some(p) = r.preds.get(&at) {
                    if chain.len() > 12 || chain.contains(p) {
                        break;
                    }
                    chain.push(*p);
                    at = *p;
                }
                println!("        preds {chain:x?}");
                for (i, n) in r
                    .instructions
                    .range(..=relift_ngp_analyze::Loc::rom(l.addr))
                    .rev()
                    .take(8)
                {
                    let o = (i.addr - 0x20_0000) as usize;
                    println!(
                        "        {:06x} {:02x?}",
                        i.addr,
                        &rom[o..o + usize::from(*n)]
                    );
                }
            }
        }
    }
}
