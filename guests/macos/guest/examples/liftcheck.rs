//! Discovers the code of shared-cache images and of a program and counts
//! what lifts: functions, instructions and the instructions that do not
//! lift, grouped by reason. The first check of the macOS guest's M1.
//!
//! `cargo run --release -p relift-macos --example liftcheck -- <cache main file> <image path or file>...`

use std::collections::BTreeMap;

use relift_analyze::{Insn, discover};
use relift_cpu_arm64::frontend::Arm64;
use relift_macos::{cpu, image};
use relift_macos_formats::dsc::Cache;
use relift_objfile::macho;

fn main() -> Result<(), String> {
    let args: Vec<String> = std::env::args().collect();
    let cache = Cache::open(std::path::Path::new(
        args.get(1).ok_or("usage: liftcheck <cache> <image>...")?,
    ))?;
    let fe = Arm64 {
        cpu: cpu::apple_m2(),
    };
    let (mut tf, mut ti, mut tu) = (0, 0, 0);
    let mut reasons: BTreeMap<String, (usize, u64, String)> = BTreeMap::new();
    for name in &args[2..] {
        let in_cache = cache
            .find(name)
            .map(|i| i.addr)
            .or((name == "dyld").then_some(cache.dyld.0));
        let (m, exports) = if let Some(addr) = in_cache {
            let m = cache.image(addr)?;
            let le = m
                .segment_commands
                .iter()
                .find(|s| s.name == "__LINKEDIT")
                .cloned();
            let src = LinkEdit {
                cache: &cache,
                linkedit: le,
            };
            let e: Vec<u64> = m
                .exports(&src)
                .into_iter()
                .filter_map(|(_, a, _)| a)
                .collect();
            (m, e)
        } else {
            let bytes = std::fs::read(name).map_err(|e| format!("{name}: {e}"))?;
            let thin = macho::thin_files(&bytes).map_err(|e| e.to_string())?;
            let (_, t) = thin
                .iter()
                .find(|(s, _)| s.cpu_type == macho::CPU_TYPE_ARM64)
                .ok_or_else(|| format!("{name}: no arm64 slice"))?;
            let m = macho::parse_macho(t).map_err(|e| e.to_string())?;
            let e: Vec<u64> = m
                .exports(*t)
                .into_iter()
                .filter_map(|(_, a, _)| a)
                .collect();
            (m, e)
        };
        let module = image::module(name, &m, &exports)?;
        let t0 = std::time::Instant::now();
        let a = discover(&fe, &module);
        let (mut ins, mut un) = (0, 0);
        for f in a.functions.values() {
            for (&pc, i) in &f.insts {
                match i {
                    Insn::Lifted(_) => ins += 1,
                    Insn::Failed(e) => {
                        un += 1;
                        let word = module
                            .bytes_at(pc)
                            .and_then(|b| b.get(..4))
                            .map_or(0, |w| u32::from_le_bytes([w[0], w[1], w[2], w[3]]));
                        let r = reasons
                            .entry(e.message.clone())
                            .or_insert((0, pc, String::new()));
                        r.0 += 1;
                        if r.2.is_empty() {
                            r.2 = format!("{name} {pc:#x} {word:08x}");
                        }
                    }
                }
            }
        }
        println!(
            "{name}: {} roots, {} functions, {ins} instructions, {un} not lifted, {:.1} s",
            module.roots.len(),
            a.functions.len(),
            t0.elapsed().as_secs_f64()
        );
        tf += a.functions.len();
        ti += ins;
        tu += un;
    }
    println!("total: {tf} functions, {ti} instructions, {tu} not lifted");
    for (r, (n, _, first)) in &reasons {
        println!("  {n:>6} {r} (first {first})");
    }
    Ok(())
}

struct LinkEdit<'c> {
    cache: &'c Cache,
    linkedit: Option<macho::SegmentCommand>,
}

impl macho::Source for LinkEdit<'_> {
    fn bytes(&self, offset: u64, size: u64) -> Option<std::borrow::Cow<'_, [u8]>> {
        let l = self.linkedit.as_ref()?;
        self.cache
            .read(l.vmaddr + offset.checked_sub(l.fileoff)?, size)
            .map(std::borrow::Cow::Owned)
    }
}
