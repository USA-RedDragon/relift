//! `liftscan FILE.exe...`: lifts every instruction a linear sweep of each
//! image's code sections finds, and lists the ones whose lift panics or
//! fails, grouped by their first bytes.

use std::collections::BTreeMap;

use relift_guest::Frontend;
use relift_windows::program::Image;

fn main() {
    std::panic::set_hook(Box::new(|_| {}));
    let mut bad: BTreeMap<String, (usize, String, u64)> = BTreeMap::new();
    let mut total = 0usize;
    for path in std::env::args().skip(1) {
        let file = std::fs::read(&path).expect("read");
        let img = Image::parse(&path, file).expect("pe");
        for s in img.pe.sections.iter().filter(|s| s.exec()) {
            let base = img.base() + u64::from(s.rva);
            let mut off = 0usize;
            while off < s.raw.len() {
                let pc = base + off as u64;
                let bytes = &s.raw[off..(off + 15).min(s.raw.len())];
                total += 1;
                let r = std::panic::catch_unwind(|| relift_cpu_x86::X64.lift(bytes, pc));
                let (len, why) = match r {
                    Ok(Ok(b)) => (b.len as usize, None),
                    Ok(Err(e)) => (1, Some(format!("{e:?}"))),
                    Err(p) => (
                        1,
                        Some(
                            p.downcast_ref::<String>()
                                .cloned()
                                .unwrap_or_else(|| "panic".into()),
                        ),
                    ),
                };
                if let Some(w) = why {
                    let key: String = bytes.iter().take(3).map(|b| format!("{b:02x}")).collect();
                    let e = bad.entry(key).or_insert((0, w, pc));
                    e.0 += 1;
                }
                off += len.max(1);
            }
        }
    }
    println!("{total} instructions swept, {} failing kinds", bad.len());
    for (k, (n, w, pc)) in &bad {
        println!(
            "{k} x{n} at {pc:#x}: {}",
            w.chars().take(160).collect::<String>()
        );
    }
}
