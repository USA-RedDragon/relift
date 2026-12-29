use std::path::PathBuf;

use relift_cpu_arm32::decode::Profile;
use relift_cpu_arm32_analyze::Loc;
use relift_wince::{Program, discover, lift};

use crate::common::*;

fn program() -> Program {
    Program::parse(&pe(&Spec::v4())).expect("a CE ARM program")
}

fn arm(a: u32) -> Loc {
    Loc::rom(a, false)
}

#[test]
fn every_instruction_of_the_arm_and_thumb_fixture_lifts() {
    let d = discover(&program());
    assert!(d.unlifted.is_empty(), "{:?}", d.unlifted);
    assert!(d.unresolved.is_empty(), "{:?}", d.unresolved);
    assert!(d.instructions > 60, "{}", d.instructions);
}

#[test]
fn calls_roots_and_interworking_are_found() {
    let d = discover(&program());
    let f = &d.report.functions;
    for (a, thumb) in [
        (START, false),
        (ARMFN, false),
        (ARMLEAF, false),
        (SWITCHFN, false),
        (THUMBFN, true),
        (THUMB_THUNK, true),
        (THUNK_TICK, false),
        (THUNK_ORD, false),
        (EXPORTED, false),
        (PDATA_ARM, false),
        (PDATA_THUMB, true),
        (TLS_CALLBACK, false),
        (VMETH0, false),
        (VMETH1, false),
    ] {
        assert!(f.contains_key(&Loc::rom(a, thumb)), "{a:#x} thumb {thumb}");
    }
}

#[test]
fn a_jump_table_is_followed_to_its_cases() {
    let d = discover(&program());
    let f = &d.report.functions[&arm(SWITCHFN)];
    assert!(!f.tables.is_empty());
    for case in [0x1_151C, 0x1_1524, 0x1_152C, 0x1_1534, 0x1_153C] {
        assert!(f.instructions.contains_key(&arm(case)), "{case:#x}");
    }
}

#[test]
fn a_data_word_that_looks_like_a_code_pointer_is_dropped() {
    let d = discover(&program());
    assert_eq!(d.candidates, 3);
    assert_eq!(d.dropped, 1);
    assert!(!d.report.functions.contains_key(&arm(NOT_CODE)));
}

#[test]
fn iat_calls_through_both_thunk_shapes_are_import_calls_not_code() {
    let p = program();
    let d = discover(&p);
    let site = |a: u32| d.import_sites.get(&a).copied();
    assert_eq!(site(0x1_1104), Some(1));
    assert_eq!(site(0x1_1114), Some(0));
    assert_eq!(site(0x1_1018), Some(2));
    assert_eq!(site(0x1_1124), Some(4));
    assert_eq!(site(0x1_1038), Some(7));
    assert_eq!(
        d.used_imports().into_iter().collect::<Vec<_>>(),
        [0, 1, 2, 4, 7]
    );
    assert!(d.report.functions.keys().all(|l| l.addr < IMPORT_START));
    for (a, id) in &d.import_sites {
        assert!(p.imports.get(*id as usize).is_some(), "{a:#x}");
    }
}

const IMPORT_START: u32 = relift_wince::program::IMPORT_BASE;

#[test]
fn import_calls_become_traps_and_thunk_jumps_return_through_lr() {
    let l = lift(&program());
    let all: String = l.output.files.iter().map(|f| f.text.as_str()).collect();
    assert!(all.contains("rl_wince_import(c, mem, 0x2u)"));
    assert!(all.contains("rl_wince_import(c, mem, 0x7u)"));
    assert!(all.contains("rl_wince_import_tail(c, mem, "));
    assert!(all.contains("rl_arm32_call"));
    assert_eq!(l.output.undefined, 0);
}

#[test]
fn the_v5_fixture_needs_armv5te_and_lifts_there() {
    let v5 = Program::parse(&pe(&Spec::v5())).expect("loads");
    let d = discover(&v5);
    assert!(d.unlifted.is_empty(), "{:?}", d.unlifted);
    assert!(d.report.functions.contains_key(&Loc::rom(0x1_1120, true)));
    assert!(d.report.functions.contains_key(&arm(0x1_1100)));
    let v4 = Program::parse(&pe(&Spec::v5()))
        .expect("loads")
        .with_profile(Profile::V4t);
    let d = discover(&v4);
    assert!(
        d.unlifted
            .iter()
            .any(|u| u.at == arm(0x1_1004) && !u.message.is_empty()),
        "{:?}",
        d.unlifted
    );
}

pub fn syntax_check(l: &relift_wince::Lifted, name: &str) {
    let dir: PathBuf = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name);
    std::fs::create_dir_all(dir.join("relift/wince")).expect("makes the output dir");
    relift_cache::write_if_changed(
        &dir.join("relift/wince/run.h"),
        include_bytes!("run_stub.h"),
    )
    .expect("writes the stub header");
    for f in &l.output.files {
        relift_cache::write_if_changed(&dir.join(&f.name), f.text.as_bytes()).expect("writes");
    }
    let rt = concat!(env!("CARGO_MANIFEST_DIR"), "/../../../runtime");
    for f in l.output.files.iter().filter(|f| f.name.ends_with(".c")) {
        let out = relift_proc::command("clang")
            .args([
                "-std=c11",
                "-fsyntax-only",
                "-Wall",
                "-Werror",
                "-Wno-unused-label",
            ])
            .arg(format!("-I{rt}/core/include"))
            .arg(format!("-I{rt}/cpus/arm32/include"))
            .arg(format!("-I{}", dir.display()))
            .arg(dir.join(&f.name))
            .output()
            .expect("runs clang");
        assert!(
            out.status.success(),
            "{}: {}",
            f.name,
            String::from_utf8_lossy(&out.stderr)
        );
    }
}

#[test]
fn the_emitted_c_passes_a_syntax_check_against_the_runtime_headers() {
    syntax_check(&lift(&program()), "wincec");
}

#[test]
fn lifted_switch_keeps_local_cases() {
    let lifted = lift(&program());
    assert!(lifted.found.unlifted.is_empty());
    let c: String = lifted
        .output
        .files
        .iter()
        .map(|f| f.text.as_str())
        .collect();
    for addr in [0x1_150C, 0x1_1510, 0x1_1514, 0x1_1518] {
        assert!(c.contains(&format!("case UINT64_C({addr:#x}): goto L_{addr:x};")));
    }
}
