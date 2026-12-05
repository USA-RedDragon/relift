//! The branch target check of FEAT_BTI as emitted C: an indirect branch of a CPU with BTI calls `rl_bti_fault` with its
//! pc, its target and its branch kind and leaves for `rl_bti_stop` before it transfers or writes anything; a
//! return checks nothing; a CPU without BTI emits neither. Each shard is also compiled (syntax only) against the
//! runtime's ABI header, so the emitted calls match what `abi.h` declares. Skipped with a note when clang is not on
//! `PATH`.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use relift_cpu_arm64::cpu::{Cpu, Va};
use relift_cpu_arm64::decode::{Feature, Features};
use relift_cpu_arm64::frontend::Arm64;
use relift_emit::{Function, Insn, Options, emit};
use relift_guest::Frontend;

const BR_X1: u32 = 0xd61f_0020;
const BR_X16: u32 = 0xd61f_0200;
const BLR_X1: u32 = 0xd63f_0020;
const RET: u32 = 0xd65f_03c0;

fn fe(bti: bool) -> Arm64 {
    let f = if bti {
        Features::CORTEX_A78C.with(Feature::BTI)
    } else {
        Features::CORTEX_A78C
    };
    Arm64 {
        cpu: Cpu::new(f, Va::BITS39),
    }
}

/// The C of a function that is the one instruction `word`.
fn emitted(fe: &Arm64, name: &str, word: u32) -> Vec<(String, String)> {
    let block = fe
        .lift(&word.to_le_bytes(), 0x1000)
        .expect("the word lifts");
    let f = Function {
        entry: 0x1000,
        name: name.into(),
        guest_name: None,
        span: 4,
        insts: BTreeMap::from([(
            0x1000,
            Insn::Lifted {
                block: &block,
                raw: u64::from(word),
            },
        )]),
        tables: BTreeMap::new(),
        pads: Default::default(),
        guesses: Default::default(),
        entries: Default::default(),
    };
    let opts = Options {
        unit_symbol: format!("rl_unit_{name}"),
        ..Options::default()
    };
    emit(fe, &[f], &[], &opts)
        .files
        .into_iter()
        .filter(|f| f.name.starts_with("shard") || f.name.ends_with(".h"))
        .map(|f| {
            let file = if f.name.starts_with("shard") {
                format!("{name}_{}", f.name)
            } else {
                f.name
            };
            (file, f.text)
        })
        .collect()
}

fn text_of(files: &[(String, String)]) -> String {
    files
        .iter()
        .filter(|(n, _)| n.ends_with(".c"))
        .map(|(_, t)| t.as_str())
        .collect()
}

fn syntax(cc: &Path, dir: &Path, files: &[(String, String)]) {
    let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
    for (name, text) in files {
        let p = dir.join(name);
        relift_cache::write_if_changed(&p, text.as_bytes()).expect("the shard is writable");
        if !name.ends_with(".c") {
            continue;
        }
        let out = relift_proc::command(cc)
            .args(["-std=c11", "-fsyntax-only", "-Werror", "-D_GNU_SOURCE"])
            .args(cfg!(target_arch = "x86_64").then_some("-mcx16"))
            .arg(format!("-I{}", rt.join("core/include").display()))
            .arg(format!("-I{}", rt.join("cpus/arm64/include").display()))
            .arg(format!("-I{}", dir.display()))
            .arg(&p)
            .output()
            .expect("clang runs");
        assert!(
            out.status.success(),
            "{name}:\n{}",
            String::from_utf8_lossy(&out.stderr)
        );
    }
}

#[test]
fn an_indirect_branch_checks_its_target_before_it_transfers() {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("emit-bti");
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    for (name, word, reg, kind) in [
        ("F_br", BR_X1, 1, 2),
        ("F_br16", BR_X16, 16, 1),
        ("F_blr", BLR_X1, 1, 3),
    ] {
        let files = emitted(&fe(true), name, word);
        syntax(&cc, &dir, &files);
        let c = text_of(&files);
        let call = "rl_bti_fault(mem, UINT64_C(0x1000), ".to_string();
        let at = c
            .find(&call)
            .unwrap_or_else(|| panic!("{name} has no check:\n{c}"));
        assert!(
            c.contains(&format!("{call}r{reg}, UINT32_C({kind:#x}))")),
            "{name}: the target is x{reg} and the kind is {kind}:\n{c}"
        );
        let stop = c
            .find("rl_bti_stop(c, mem, UINT64_C(0x1000), ")
            .expect("the stop");
        assert!(at < stop, "{name}:\n{c}");
        if let Some(d) = c.find("rl_dispatch") {
            assert!(stop < d, "{name} transfers before its check:\n{c}");
        }
        assert_eq!(c.matches("rl_bti_fault(").count(), 1, "{name}:\n{c}");
    }
}

#[test]
fn a_return_and_a_cpu_without_bti_emit_no_check() {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("emit-bti-none");
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    let files = emitted(&fe(true), "F_ret", RET);
    syntax(&cc, &dir, &files);
    assert!(!text_of(&files).contains("rl_bti_"));
    for word in [BR_X1, BLR_X1] {
        let files = emitted(&fe(false), "F_plain", word);
        syntax(&cc, &dir, &files);
        assert!(!text_of(&files).contains("rl_bti_"));
    }
}
