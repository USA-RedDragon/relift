//! Every LOCK-able memory form of the IA-32 and x86-64 frontends (the ALU
//! group, XCHG, NOT and NEG, INC and DEC, CMPXCHG, XADD, the bit tests,
//! CMPXCHG8B and CMPXCHG16B, at each operand size) is lifted, emitted
//! through `relift-emit` and compiled with clang against its own CPU
//! layer's header (`relift/x86/abi.h` or `relift/x64/abi.h`), so an atomic
//! helper the emitter writes and the header lacks (CMPXCHG16B's `rl_cas128`
//! was one) fails here, not after hours of compiling a lifted game.
//! Skipped with a note when clang is not on `PATH`.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use relift_emit::{Function, Insn, Options, emit};
use relift_guest::Frontend;
use relift_ir::Block;

/// The opcode bytes (after the prefixes) of each LOCK-able form, with a
/// memory operand at [rAX] and an immediate where the form takes one.
fn forms() -> Vec<Vec<u8>> {
    let mut v: Vec<Vec<u8>> = Vec::new();
    for op in [0x00u8, 0x08, 0x10, 0x18, 0x20, 0x28, 0x30] {
        v.push(vec![op, 0x00]);
        v.push(vec![op + 1, 0x00]);
    }
    for r in 0..7u8 {
        v.push(vec![0x80, r << 3, 0x01]);
        v.push(vec![0x81, r << 3, 1, 0, 0, 0]);
        v.push(vec![0x83, r << 3, 0x01]);
    }
    v.extend([
        vec![0x86, 0x00],
        vec![0x87, 0x00],
        vec![0xF6, 0x10],
        vec![0xF6, 0x18],
        vec![0xF7, 0x10],
        vec![0xF7, 0x18],
        vec![0xFE, 0x00],
        vec![0xFE, 0x08],
        vec![0xFF, 0x00],
        vec![0xFF, 0x08],
        vec![0x0F, 0xB0, 0x00],
        vec![0x0F, 0xB1, 0x00],
        vec![0x0F, 0xC0, 0x00],
        vec![0x0F, 0xC1, 0x00],
        vec![0x0F, 0xAB, 0x00],
        vec![0x0F, 0xB3, 0x00],
        vec![0x0F, 0xBB, 0x00],
        vec![0x0F, 0xBA, 0x28, 0x01],
        vec![0x0F, 0xBA, 0x30, 0x01],
        vec![0x0F, 0xBA, 0x38, 0x01],
        vec![0x0F, 0xC7, 0x08],
    ]);
    v
}

/// Lifts each form under LOCK at every operand size of `fe` (none, 66H,
/// and REX.W when `wide`), emits them and compiles each emitted C file
/// against `header` with `-fsyntax-only`; the number of forms that lifted.
fn compile_locked(fe: &(dyn Frontend + Sync), wide: bool, cpu: &str, name: &str) -> usize {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return usize::MAX;
    };
    let mut prefixes: Vec<Vec<u8>> = vec![vec![0xF0], vec![0xF0, 0x66]];
    if wide {
        prefixes.push(vec![0xF0, 0x48]);
    }
    let mut blocks: Vec<(u64, Vec<u8>, Block)> = Vec::new();
    for p in &prefixes {
        for f in forms() {
            let code: Vec<u8> = p.iter().chain(&f).copied().collect();
            let pc = 0x1000_0000 + (blocks.len() as u64) * 0x40;
            if let Ok(b) = fe.lift(&code, pc) {
                blocks.push((pc, code, b));
            }
        }
    }
    let fns: Vec<Function<'_>> = blocks
        .iter()
        .enumerate()
        .map(|(k, (pc, code, b))| {
            let mut raw = [0u8; 8];
            let n = code.len().min(8);
            raw[..n].copy_from_slice(&code[..n]);
            Function {
                entry: *pc,
                name: format!("F_{k}"),
                guest_name: None,
                span: u64::from(b.len),
                insts: BTreeMap::from([(
                    *pc,
                    Insn::Lifted {
                        block: b,
                        raw: u64::from_be_bytes(raw),
                    },
                )]),
                tables: BTreeMap::new(),
                pads: Default::default(),
                guesses: Default::default(),
                entries: Default::default(),
            }
        })
        .collect();
    let out = emit(fe, &fns, &[], &Options::default());
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("scratch dir");
    let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
    for f in &out.files {
        let p = dir.join(&f.name);
        relift_cache::write_if_changed(&p, f.text.as_bytes()).expect("write source");
    }
    for f in out.files.iter().filter(|f| f.name.ends_with(".c")) {
        let run = relift_proc::command(&cc)
            .args([
                "-std=c11".to_string(),
                "-fsyntax-only".into(),
                "-mcx16".into(),
                "-Werror=implicit-function-declaration".into(),
                "-D_GNU_SOURCE".into(),
                format!("-I{}", rt.join("core/include").display()),
                format!("-I{}", rt.join(format!("cpus/{cpu}/include")).display()),
                dir.join(&f.name).display().to_string(),
            ])
            .output()
            .expect("clang runs");
        assert!(
            run.status.success(),
            "{name}: {} does not compile against relift/{cpu}/abi.h:\n{}",
            f.name,
            String::from_utf8_lossy(&run.stderr)
        );
    }
    fns.len()
}

#[test]
fn every_locked_x86_64_form_compiles_against_the_x64_header() {
    let n = compile_locked(&relift_cpu_x86::X64, true, "x64", "emit-x64-locked");
    assert!(n >= 150, "only {n} forms lifted");
}

#[test]
fn every_locked_ia32_form_compiles_against_the_x86_header() {
    let n = compile_locked(&relift_cpu_x86::X86, false, "x86", "emit-x86-locked");
    assert!(n >= 100, "only {n} forms lifted");
}
