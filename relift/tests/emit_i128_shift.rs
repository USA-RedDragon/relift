//! Lifted code never crashes the host compiler on variable shifts of
//! 128-bit values. SQSHL by a register lifts each lane to a 128-bit shift by
//! a variable amount; clang 23.1 at -O2 with AVX2 SLP-vectorizes two such
//! lanes into a `<2 x i128>` shift by `umin(amount, 127)`, which X86
//! instruction selection cannot legalize (it died with SIGFPE; LLVM #233186,
//! fixed on LLVM main by 73bb020). Pokémon Scarlet's fn_00218900 holds this
//! sequence; with the old emitter these three instructions alone crash clang
//! 23.1.1 at x86-64-v4 and znver4. The emitter now shifts the two 64-bit
//! halves (`rl_e_shl128`, `rl_e_lshr128`, `rl_e_ashr128`), so the shape never
//! reaches the backend. The function is emitted and compiled at the
//! lifted-code flags for AVX2 and AVX-512 hosts. Skipped with a note when
//! clang is not on `PATH` or the host is not x86-64.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use relift_cpu_arm64::cpu::{Cpu, Va};
use relift_cpu_arm64::decode::Features;
use relift_cpu_arm64::frontend::Arm64;
use relift_emit::{Function, Insn, Options, emit};
use relift_guest::Frontend;
use relift_ir::Block;

const PC: u64 = 0x821_c900;

/// movi v6.4s, #1; sqshl v25.4s, v6.4s, v25.4s; sqshl v26.4s, v6.4s, v26.4s
const WORDS: [u32; 3] = [0x4f00_0426, 0x4eb9_4cd9, 0x4eba_4cda];

#[test]
fn sqshl_by_register_compiles_at_avx2_and_avx512() {
    if !cfg!(target_arch = "x86_64") {
        relift_build::skip_test("the crash is in clang's x86 backend");
        return;
    }
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let fe = Arm64 {
        cpu: Cpu::new(Features::CORTEX_A57, Va::BITS39),
    };
    let blocks: Vec<(u64, u32, Block)> = WORDS
        .iter()
        .enumerate()
        .map(|(i, &w)| {
            let at = PC + 4 * i as u64;
            (at, w, fe.lift(&w.to_le_bytes(), at).expect("lifts"))
        })
        .collect();
    let f = Function {
        entry: PC,
        name: "F_sqshl".into(),
        guest_name: None,
        span: 4 * blocks.len() as u64,
        insts: blocks
            .iter()
            .map(|(at, w, b)| {
                (
                    *at,
                    Insn::Lifted {
                        block: b,
                        raw: u64::from(*w),
                    },
                )
            })
            .collect::<BTreeMap<_, _>>(),
        tables: BTreeMap::new(),
        pads: Default::default(),
        guesses: Default::default(),
        entries: Default::default(),
    };
    let out = emit(&fe, &[f], &[], &Options::default());
    assert_eq!(out.undefined, 0, "every instruction is expressed");
    let work = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("emit-i128-shift");
    let _ = std::fs::remove_dir_all(&work);
    std::fs::create_dir_all(&work).expect("the scratch dir is creatable");
    let mut shards = Vec::new();
    for f in &out.files {
        let p = work.join(&f.name);
        relift_cache::write_if_changed(&p, f.text.as_bytes()).expect("writable");
        if f.name.starts_with("shard") {
            assert!(
                !f.text.contains(">> (v") && f.text.contains("rl_e_ashr128("),
                "the 128-bit shifts go through rl_e_ashr128, never a variable __int128 shift:\n{}",
                f.text
            );
            shards.push(p);
        }
    }
    assert!(!shards.is_empty());
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("..");
    let rt = root.join("runtime");
    for march in ["x86-64-v3", "x86-64-v4", "znver4"] {
        for src in &shards {
            let o = src.with_extension(format!("{march}.o"));
            let args: Vec<String> = [
                "-std=c11",
                "-O2",
                "-ffp-contract=off",
                "-w",
                &format!("-march={march}"),
                "-mprefer-vector-width=256",
                "-mcx16",
                "-fno-crash-diagnostics",
                &format!("-I{}", rt.join("core/include").display()),
                &format!("-I{}", rt.join("cpus/arm64/include").display()),
                "-c",
                &src.display().to_string(),
                "-o",
                &o.display().to_string(),
            ]
            .iter()
            .map(|s| s.to_string())
            .collect();
            let r = relift_proc::command(&cc)
                .args(&args)
                .output()
                .expect("clang runs");
            assert!(
                r.status.success(),
                "clang {}:\n{}",
                args.join(" "),
                String::from_utf8_lossy(&r.stderr)
            );
        }
    }
}
