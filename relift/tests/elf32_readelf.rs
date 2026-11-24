//! The 32-bit ELF reader checked against `readelf` on the i386 fixtures
//! of `core/objfile`, when the PC has `readelf`.

use relift_objfile::{Object, RelocKind, elf};
use std::path::PathBuf;

fn path(name: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .join("../core/objfile/tests/fixtures/elf32")
        .join(name)
}

fn load(name: &str) -> Object {
    elf::parse(&std::fs::read(path(name)).expect("fixture")).expect("parses")
}

fn readelf(args: &[&str], name: &str) -> Option<String> {
    let out = relift_proc::command("readelf")
        .args(args)
        .arg(path(name))
        .output()
        .ok()?;
    out.status
        .success()
        .then(|| String::from_utf8_lossy(&out.stdout).into_owned())
}

#[test]
fn the_32_bit_reader_agrees_with_readelf() {
    for name in ["tiny32", "dyn32", "dso32.so"] {
        let o = load(name);
        let Some(header) = readelf(&["-hW"], name) else {
            return;
        };
        let entry = header
            .lines()
            .find_map(|l| l.trim().strip_prefix("Entry point address:"))
            .and_then(|v| u64::from_str_radix(v.trim().trim_start_matches("0x"), 16).ok())
            .expect("entry");
        assert_eq!(o.entry, entry, "{name}");
        let relocs = readelf(&["-rW"], name).expect("relocations");
        let theirs: Vec<(u64, String)> = relocs
            .lines()
            .filter_map(|l| {
                let mut f = l.split_whitespace();
                let off = u64::from_str_radix(f.next()?, 16).ok()?;
                f.next()?;
                Some((off, f.next()?.to_string()))
            })
            .collect();
        assert_eq!(theirs.len(), o.relocations.len(), "{name}");
        for (r, (off, ty)) in o.relocations.iter().zip(&theirs) {
            assert_eq!(r.offset, *off, "{name}");
            let want = match ty.as_str() {
                "R_386_32" => RelocKind::Absolute,
                "R_386_GLOB_DAT" => RelocKind::GlobalData,
                "R_386_JUMP_SLOT" => RelocKind::JumpSlot,
                "R_386_RELATIVE" => RelocKind::Relative,
                t if t.starts_with("R_386_TLS_DTPMOD") => RelocKind::TlsModule,
                t if t.starts_with("R_386_TLS_DTPOFF") => RelocKind::TlsOffset,
                t => panic!("unexpected {t}"),
            };
            assert_eq!(r.kind, want, "{name} at {off:#x}");
        }
        let syms = readelf(&["--dyn-syms", "-W"], name).expect("symbols");
        let names: Vec<&str> = syms
            .lines()
            .filter_map(|l| {
                let f: Vec<&str> = l.split_whitespace().collect();
                (f.len() >= 8 && f[0].ends_with(':') && f[0] != "0:" && f[0] != "Num:")
                    .then(|| f[7].split('@').next().unwrap_or(""))
            })
            .collect();
        let ours: Vec<&str> = o
            .dynamic_symbols
            .iter()
            .skip(1)
            .map(|s| s.name.as_str())
            .collect();
        assert_eq!(ours, names, "{name}");
    }
}
