//! The SDK sample's PPU program discovered and lifted to C ahead of time:
//! every instruction reachable from the roots lifts, the imports are the
//! sample's in table order, and the emitted C compiles against the
//! runtime's PowerPC headers. Linking and running are the LV2 runtime's.

use std::path::PathBuf;

use relift_ps3::program::{Program, lift};

const PPU_ELF: &[u8] = include_bytes!("ps3/hello_spu_simd.elf");
const IMPORTS: &str = include_str!("ps3/imports.txt");

fn program() -> Program {
    let mut p = Program::load(PPU_ELF).expect("a PPU ELF");
    p.name_imports(IMPORTS.lines());
    p
}

#[test]
fn the_roots_include_every_function_descriptor() {
    let p = program();
    let m = p.module();
    let roots: std::collections::BTreeSet<u64> = m.roots.iter().map(|r| r.addr).collect();
    assert!(roots.contains(&u64::from(p.ppu.entry)));
    let d = p.descriptors();
    assert!(d.len() > 100, "{} descriptors", d.len());
    assert!(d.iter().all(|a| roots.contains(a)));
}

#[test]
fn every_reachable_instruction_lifts() {
    let l = lift(&program());
    eprintln!(
        "{} functions, {} instructions, {} data entries, {} unresolved",
        l.functions,
        l.lifted,
        l.data_entries,
        l.unresolved.len()
    );
    for (f, t) in &l.unresolved {
        eprintln!("  unresolved in {f:#x}: {t:?}");
    }
    assert_eq!(l.failed, []);
    assert!(l.functions > 100 && l.lifted > 10_000);
}

/// The computed jumps of the sample whose table base the function loads
/// through the TOC in `r2`.
const TOC_TABLES: [u64; 6] = [0x19f8c, 0x1d4cc, 0x25d08, 0x273cc, 0x291f4, 0x2ddbc];

/// The entry code's `.opd` descriptor holds the shared TOC while the entry
/// descriptor holds another word, so the entry starts with no known TOC.
#[test]
fn jump_tables_read_through_the_toc_are_resolved() {
    let p = program();
    let regs = p.entry_regs();
    assert_eq!(regs.all, [(relift_ir::Reg(2), u64::from(p.toc()))]);
    assert_ne!(p.ppu.toc, p.toc());
    assert_eq!(regs.at(u64::from(p.ppu.entry)), []);
    assert_eq!(regs.by_entry.len(), 1);
    let l = lift(&p);
    let open: Vec<u64> = l.unresolved.iter().map(|(_, t)| t.pc).collect();
    for pc in TOC_TABLES {
        assert!(!open.contains(&pc), "{pc:#x} is unresolved");
    }
    assert_eq!(l.failed, []);
}

#[test]
fn the_imports_are_the_samples_in_table_order() {
    let l = lift(&program());
    let names: Vec<&str> = l
        .imports
        .iter()
        .map(|i| i.name.as_deref().expect("every FNID is named"))
        .collect();
    assert_eq!(names, IMPORTS.lines().collect::<Vec<_>>());
    assert!(l.imports.iter().all(|i| !i.library.is_empty()));
}

#[test]
fn the_embedded_spu_image_lifts_to_a_unit_of_its_own() {
    let l = lift(&program());
    assert_eq!(l.spu.len(), 1, "one SPU image");
    let s = &l.spu[0];
    eprintln!(
        "spu {:016x}: entry {:#x}, {} functions, {} instructions, {} unresolved",
        s.hash,
        s.entry,
        s.functions,
        s.lifted,
        s.unresolved.len()
    );
    for (f, t) in &s.unresolved {
        eprintln!("  unresolved in {f:#x}: {t:?}");
    }
    assert_eq!(s.failed, []);
    assert!(s.functions > 0 && s.lifted > 100);
    assert_eq!(s.unit_symbol, format!("rl_unit_spu_{:016x}", s.hash));
    let tmp = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("ps3-spu-c");
    compile_all(
        &tmp,
        &s.output.files,
        &["core/include", "core", "cpus/spu/include", "cpus/spu"],
    );
}

fn compile_all(tmp: &std::path::Path, files: &[relift_emit::File], incs: &[&str]) {
    let rt = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../../runtime");
    std::fs::create_dir_all(tmp).expect("makes the dir");
    for f in files {
        relift_cache::write_if_changed(&tmp.join(&f.name), f.text.as_bytes()).expect("writes");
    }
    for f in files.iter().filter(|f| f.name.ends_with(".c")) {
        let src = tmp.join(&f.name);
        let mut cc = relift_proc::command("clang");
        cc.args([
            "-std=c11",
            "-O0",
            "-D_GNU_SOURCE",
            "-Wall",
            "-Wno-unused-label",
            "-c",
        ]);
        for d in incs {
            cc.arg(format!("-I{}", rt.join(d).display()));
        }
        cc.arg(format!("-I{}", tmp.display()))
            .arg(&src)
            .arg("-o")
            .arg(src.with_extension("o"));
        let out = cc.output().expect("runs clang");
        assert!(
            out.status.success(),
            "{}: {}",
            src.display(),
            String::from_utf8_lossy(&out.stderr)
        );
    }
}

#[test]
fn the_emitted_c_compiles() {
    let l = lift(&program());
    let manifest = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    let rt = manifest.join("../../../runtime");
    let tmp = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("ps3-ppu-c");
    std::fs::create_dir_all(&tmp).expect("makes the dir");
    for f in &l.output.files {
        relift_cache::write_if_changed(&tmp.join(&f.name), f.text.as_bytes()).expect("writes");
    }
    let sources: Vec<PathBuf> = l
        .output
        .files
        .iter()
        .filter(|f| f.name.ends_with(".c"))
        .map(|f| tmp.join(&f.name))
        .collect();
    assert!(!sources.is_empty());
    for src in sources {
        let mut cc = relift_proc::command("clang");
        cc.args([
            "-std=c11",
            "-O0",
            "-D_GNU_SOURCE",
            "-Wall",
            "-Wno-unused-label",
            "-c",
        ]);
        for d in ["core/include", "core", "cpus/ppc/include", "cpus/ppc"] {
            cc.arg(format!("-I{}", rt.join(d).display()));
        }
        cc.arg(format!("-I{}", tmp.display()))
            .arg(&src)
            .arg("-o")
            .arg(src.with_extension("o"));
        let out = cc.output().expect("runs clang");
        assert!(
            out.status.success(),
            "{}: {}",
            src.display(),
            String::from_utf8_lossy(&out.stderr)
        );
    }
}
