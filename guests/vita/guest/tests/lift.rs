//! Synthetic Vita modules lifted to C and compiled with `zig cc`: every
//! discovered instruction lifts, each import stub calls the runtime by
//! library and function NID, and the unit compiles against the arm32 ABI.

#[path = "../../analyze/tests/common/mod.rs"]
mod common;

use std::path::PathBuf;

use relift_vita::program::{Lifted, lift};
use relift_vita_analyze::Module;

const LIB_A: u32 = 0x1000_00A1;
const LIB_B: u32 = 0x1000_00B2;

fn lifted(
    name: &str,
    src: &str,
    exports: &[(u32, &str)],
    imports: &[common::Import<'_>],
) -> Option<(Lifted, common::Built)> {
    let bin = common::toolchain()?;
    let b = common::build(&bin, name, src, exports, imports);
    let m = Module::from_elf(&b.elf).expect("reads");
    let a = m.analyze();
    Some((lift(&m, &a, [7; 32]), b))
}

fn compile(name: &str, l: &Lifted) {
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(format!("vita-c-{name}"));
    std::fs::create_dir_all(&dir).expect("makes the dir");
    for f in &l.output.files {
        let p = dir.join(&f.name);
        if let Some(parent) = p.parent() {
            std::fs::create_dir_all(parent).expect("makes the dir");
        }
        relift_cache::write_if_changed(&p, f.text.as_bytes()).expect("writes");
    }
    let manifest = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    let rt = manifest.join("../../../runtime");
    for f in l.output.files.iter().filter(|f| f.name.ends_with(".c")) {
        let mut cc = relift_proc::command("zig");
        cc.args([
            "cc",
            "-std=c11",
            "-O0",
            "-c",
            "-D_GNU_SOURCE",
            "-Wall",
            "-Werror",
            "-Wno-unused-label",
            "-Wno-unused-variable",
            "-Wno-unused-function",
            "-Wno-unused-but-set-variable",
        ]);
        for d in ["core/include", "cpus/arm32/include"] {
            cc.arg(format!("-I{}", rt.join(d).display()));
        }
        cc.arg(format!("-I{}", manifest.join("tests/include").display()))
            .arg(format!("-I{}", dir.display()))
            .arg(dir.join(&f.name))
            .arg("-o")
            .arg(dir.join(format!("{}.o", f.name.replace('/', "_"))));
        let out = cc.output().expect("runs zig cc");
        assert!(
            out.status.success(),
            "{name} {}: {}",
            f.name,
            String::from_utf8_lossy(&out.stderr)
        );
    }
}

fn c_text(l: &Lifted) -> String {
    l.output
        .files
        .iter()
        .filter(|f| f.name.ends_with(".c"))
        .map(|f| f.text.clone())
        .collect()
}

#[test]
fn the_thumb_module_lifts_with_import_calls_and_compiles() {
    let Some((l, b)) = lifted(
        "thumb",
        common::THUMB,
        &[(0x3000_0001, "exported_fn")],
        &[
            ("SceFixtureA", LIB_A, &[(0x2000_0001, "stub_a")]),
            ("SceFixtureB", LIB_B, &[(0x2000_0002, "stub_b")]),
        ],
    ) else {
        eprintln!("devkitARM not found: skipped");
        return;
    };
    assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
    assert!(l.unresolved.is_empty(), "{:?}", l.unresolved);
    assert_eq!(l.functions.len(), 12, "{:x?}", l.functions);
    let c = c_text(&l);
    for want in [
        "rl_vita_import(c, mem, 0x100000a1u, 0x20000001u,",
        "rl_vita_import(c, mem, 0x100000b2u, 0x20000002u,",
        "rl_vita_cond_fail(",
        "vita_import_100000a1_20000001",
        &format!("vita_t_{:08x}", b.sym("it_func") & !1),
        &format!("vita_a_{:08x}", b.sym("arm_func")),
    ] {
        assert!(c.contains(want), "{want} missing");
    }
    assert!(
        !c.contains("rl_undefined("),
        "an instruction was emitted as undefined"
    );
    compile("thumb", &l);
}

#[test]
fn the_arm_module_lifts_and_compiles() {
    let Some((l, b)) = lifted(
        "arm",
        common::ARM,
        &[],
        &[("SceFixtureA", LIB_A, &[(0x2000_0003, "stub_c")])],
    ) else {
        eprintln!("devkitARM not found: skipped");
        return;
    };
    assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
    assert_eq!(l.functions.len(), 6, "{:x?}", l.functions);
    let c = c_text(&l);
    let name = format!("vita_a_{:08x}", b.sym("dispatch"));
    assert!(c.contains(&name), "{name} missing from {:x?}", l.functions);
    assert!(c.contains("rl_vita_import(c, mem, 0x100000a1u, 0x20000003u,"));
    assert!(!c.contains("rl_undefined("));
    compile("arm", &l);
}

#[test]
fn lifted_switch_keeps_local_cases() {
    use relift_vita_analyze::{BASE, synth::Spec};

    let words = [
        0xE350_0002,
        0x908F_F100,
        0xE12F_FF1E,
        0xEA00_0001,
        0xEA00_0001,
        0xEA00_0001,
        0xE12F_FF1E,
        0xE12F_FF1E,
        0xE12F_FF1E,
    ];
    let elf = Spec {
        name: "switch".into(),
        text: words.into_iter().flat_map(u32::to_le_bytes).collect(),
        module_start: Some(BASE),
        ..Default::default()
    }
    .build();
    let module = Module::from_elf(&elf).expect("reads");
    let lifted = lift(&module, &module.analyze(), [7; 32]);
    assert!(lifted.unlifted.is_empty());
    let c = c_text(&lifted);
    for addr in [BASE + 12, BASE + 16, BASE + 20] {
        assert!(c.contains(&format!("case UINT64_C({addr:#x}): goto L_{addr:x};")));
    }
}
