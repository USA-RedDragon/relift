//! Lifts a module and reports what stage 1 could not: `lift <module.wasm> [out dir]`.

use std::collections::BTreeMap;

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let Some(path) = args.get(1) else {
        eprintln!("usage: lift <module.wasm> [out dir]");
        std::process::exit(2);
    };
    let bytes = std::fs::read(path).expect("reads the module");
    let started = std::time::Instant::now();
    let built = match relift_wasm::build(&bytes, "m") {
        Ok(b) => b,
        Err(e) => {
            println!("refused: {e}");
            std::process::exit(1);
        }
    };
    let mut why: BTreeMap<String, usize> = BTreeMap::new();
    for (_, m) in &built.failed {
        *why.entry(m.clone()).or_default() += 1;
    }
    let c: usize = built.files.iter().map(|f| f.text.len()).sum();
    println!(
        "lifted in {:.1} s: {} files, {} bytes of C, {} instructions not lifted",
        started.elapsed().as_secs_f64(),
        built.files.len(),
        c,
        built.failed.len()
    );
    let mut v: Vec<_> = why.into_iter().collect();
    v.sort_by_key(|e| std::cmp::Reverse(e.1));
    for (m, n) in v.iter().take(30) {
        println!("{n:8} {m}");
    }
    if let Some(dir) = args.get(2) {
        let dir = std::path::Path::new(dir);
        for f in &built.files {
            relift_cache::write_if_changed(&dir.join(&f.name), f.text.as_bytes()).expect("writes");
        }
        relift_cache::write_if_changed(&dir.join("module.c"), built.module_c.as_bytes())
            .expect("writes");
    }
}
