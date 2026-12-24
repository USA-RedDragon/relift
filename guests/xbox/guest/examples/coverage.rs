use std::collections::BTreeMap;

use relift_xbox::{Program, discover};

fn main() {
    let mut hist: BTreeMap<String, usize> = BTreeMap::new();
    for path in std::env::args().skip(1) {
        let bytes = match std::fs::read(&path) {
            Ok(b) => b,
            Err(e) => {
                println!("{path}: {e}");
                continue;
            }
        };
        let p = match Program::parse(&bytes) {
            Ok(p) => p,
            Err(e) => {
                println!("{path}: {e}");
                continue;
            }
        };
        println!("{path}: entry {:#x} base {:#x}", p.xbe.entry, p.base);
        for s in &p.xbe.sections {
            println!(
                "  section {:<8} {:#x}+{:#x} exec={}",
                s.name,
                s.virtual_addr,
                s.virtual_size,
                s.flags.executable()
            );
        }
        let d = discover(&p);
        let privileged = d.unlifted.iter().filter(|u| u.privileged).count();
        println!(
            "  functions {} instructions {} unlifted {} (privileged {}) candidates {} data {} unresolved {} kernel-calls {}",
            d.analysis.functions.len(),
            d.instructions,
            d.unlifted.len(),
            privileged,
            d.candidates,
            d.data_entries,
            d.unresolved.len(),
            d.kernel_calls.len()
        );
        let ords: Vec<u32> = p.imports.iter().map(|i| i.ordinal).collect();
        println!("  imports {} ordinals {ords:?}", ords.len());
        for u in &d.unlifted {
            *hist.entry(u.message.clone()).or_default() += 1;
            if u.privileged {
                println!("  privileged {:#x}: {}", u.at, u.message);
            }
        }
    }
    let mut top: Vec<_> = hist.into_iter().collect();
    top.sort_by_key(|t| std::cmp::Reverse(t.1));
    println!("refused forms:");
    for (m, n) in top.into_iter().take(15) {
        println!("  {n:6} {m}");
    }
}
