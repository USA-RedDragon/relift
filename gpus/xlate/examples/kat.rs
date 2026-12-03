//! What the C test of the library compares with: `kat <out>` writes the
//! SM86 KAT programs (`gpus/sm86/tests/kat/compute.txt`, and the vertex and
//! geometry programs of `xfb.txt`) as a shader folder in `<out>/programs`,
//! and for each captured device of `gpus/sm86/tests/caps` the tables
//! `relift_gpu_table::translate` makes in `<out>/<device>/rust` and each
//! program's module from `Translator::one` in `<out>/<device>/one/<key>.spv`.
//! It fails when a device's table holds a geometry program without its
//! translations for the other input primitives (`gs_input_key`), which the
//! replay picks by the draw's primitive.

use std::collections::BTreeSet;
use std::path::Path;

use relift_gpu_table::{
    BoxError, GS_INPUTS, One, Programs, Translator, gs_input_key, hex, sha256, translate,
};

/// The keys of an interface table (`table.rlspi`): the magic, the entry
/// count, then per entry the key and two u32.
fn table_keys(b: &[u8]) -> Result<BTreeSet<[u8; 32]>, BoxError> {
    let n = b
        .get(8..12)
        .map(|c| u32::from_le_bytes([c[0], c[1], c[2], c[3]]) as usize)
        .ok_or("a short interface table")?;
    (0..n)
        .map(|i| {
            b.get(12 + i * 40..12 + i * 40 + 32)
                .and_then(|k| k.try_into().ok())
                .ok_or_else(|| BoxError::from("a short interface table"))
        })
        .collect()
}

fn unhex(s: &str) -> Result<Vec<u8>, BoxError> {
    (0..s.len())
        .step_by(2)
        .map(|i| {
            s.get(i..i + 2)
                .and_then(|b| u8::from_str_radix(b, 16).ok())
                .ok_or_else(|| BoxError::from(format!("not hex: {s}")))
        })
        .collect()
}

fn main() -> Result<(), BoxError> {
    let out = std::env::args().nth(1).ok_or("usage: kat <out>")?;
    let out = Path::new(&out);
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    let set = out.join("programs");
    std::fs::create_dir_all(set.join("programs"))?;
    let kat = root.join("gpus/sm86/tests/kat");
    let mut n = 0;
    let mut geometry = BTreeSet::new();
    for file in ["compute.txt", "xfb.txt"] {
        for line in std::fs::read_to_string(kat.join(file))?.lines() {
            let Some(rest) = line.strip_prefix("program ") else {
                continue;
            };
            // compute.txt gives the code alone, xfb.txt the stage first.
            let (stage, h) = rest.trim().split_once(' ').unwrap_or(("", rest.trim()));
            let code = unhex(h)?;
            let key = sha256(&code);
            if stage == "geom" {
                geometry.insert(key);
            }
            let name = format!("{}.bin", hex(&key));
            relift_cache::write_if_changed(&set.join("programs").join(name), &code)?;
            n += 1;
        }
    }
    let programs = Programs::dir(&set)?;
    let mut caps: Vec<_> = std::fs::read_dir(root.join("gpus/sm86/tests/caps"))?
        .flatten()
        .map(|e| e.path())
        .filter(|p| p.extension().is_some_and(|x| x == "json"))
        .collect();
    caps.sort();
    let mut variants = 0;
    for c in &caps {
        let name = c
            .file_stem()
            .and_then(|s| s.to_str())
            .ok_or("a caps name")?;
        let dir = out.join(name);
        let device = std::fs::read(c)?;
        std::fs::create_dir_all(dir.join("one"))?;
        relift_cache::write_if_changed(&dir.join("device.json"), &device)?;
        translate(&programs, Some(&device), &dir.join("rust"), 2, &|_, _| true)?;
        let keys = table_keys(&std::fs::read(dir.join("rust").join("table.rlspi"))?)?;
        for g in geometry.iter().filter(|g| keys.contains(*g)) {
            for (input, _) in GS_INPUTS {
                if !keys.contains(&gs_input_key(input, g)) {
                    return Err(format!(
                        "{name}: geometry program {} has no {input} translation",
                        hex(g)
                    )
                    .into());
                }
            }
            variants += GS_INPUTS.len();
        }
        let tr = Translator::new(&programs, &device)?;
        for k in programs.keys() {
            let code = programs.code(k)?.ok_or("a program")?;
            if let One::Done { words, .. } = tr.one(*k, code) {
                let b: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
                relift_cache::write_if_changed(
                    &dir.join("one").join(format!("{}.spv", hex(k))),
                    &b,
                )?;
            }
        }
    }
    if variants == 0 {
        return Err("no device's table holds a geometry program's input variants".into());
    }
    println!(
        "{n} programs, {} devices, {variants} geometry input variants",
        caps.len()
    );
    Ok(())
}
