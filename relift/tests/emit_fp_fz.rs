//! Lifted code under FPCR.FZ matches the exact layer: every lifted word of
//! the forms in `cpus/arm64/gen/forms.txt` whose block lets FZ past its
//! guard (`sail::SLOW_FPCR_FZ`: arithmetic, compares, min/max, conversions)
//! is emitted as a one-instruction function, and as three instructions
//! that run it, write FPCR with FZ flipped (`MSR FPCR, X9`) and run it
//! again; each runs on states full of FP special values (denormals at
//! every place) with FPCR zero or FZ, and the registers and NZCV must equal
//! what the runtime's exact slow path (`rl_fp_slow`) gives for the same
//! words and state. The lifted code is compiled three ways, as a game's
//! is: with FPSR flags (`-DRL_FP_FLAGS -ffp-exception-behavior=strict`,
//! where FPSR must match too), without, and on x86-64 with
//! `-DRL_FP_MXCSR_ENTRY` (the harness sets MXCSR's flush bits from FPCR.FZ
//! as `rl_call_guest` does; on arm64 the harness sets the host FPCR, as
//! it does there); on x86-64 each also runs as on a host without
//! FMA3. Skipped with a note when clang is not on `PATH`.
//!
//! `RELIFT_EMIT_FP_FZ_KEEP=<dir>` keeps the sources and the input there.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use relift_cpu_arm64::decode::{Features, decode};
use relift_cpu_arm64::frontend::Arm64;
use relift_cpu_arm64::lift::sail::SLOW_FPCR_FZ;
use relift_emit::{Function, Insn, Options, emit};
use relift_guest::Frontend;
use relift_ir::{Block, Flow, Op};

/// The guest address of the memory window.
const BASE: u64 = 0x10_0000;
/// Its size in bytes.
const WINDOW: usize = 0x4000;
/// Random words per form.
const WORDS: usize = 4;
/// Random states per function.
const STATES: usize = 48;
/// `u64`s of the register block in the harness records: x0-x30, sp, v0-v31.
const REGS: usize = 96;
/// `u64`s of a record before the registers: the case, its address, its word, its length in words and FPCR.
const HEAD: usize = 5;
/// Bytes of C per emitted shard.
const SHARD: usize = 256 << 10;
/// FPCR.FZ.
const FZ: u64 = 1 << 24;
/// `MSR FPCR, X9`.
const MSR_FPCR_X9: u32 = 0xd51b_4409;

/// A small xorshift generator.
struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        let mut x = self.0;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        self.0 = x;
        x.wrapping_mul(0x2545_f491_4f6c_dd1d)
    }

    fn below(&mut self, n: u64) -> u64 {
        self.next() % n
    }
}

/// Values that reach every flag in a format of `e` exponent and `f`
/// fraction bits: zeros, ones, twos, infinities, NaNs of both kinds, the
/// smallest normal and the subnormals next to it, values near overflow and
/// near the square root of the smallest normal, so products, quotients and
/// steps land at the boundaries.
fn special(e: u32, f: u32, r: &mut Rng) -> u64 {
    let bias = (1u64 << (e - 1)) - 1;
    let exp = |x: u64| x << f;
    let quiet = 1u64 << (f - 1);
    let fmax = (1u64 << f) - 1;
    let v = match r.below(17) {
        0 => 0,
        1 => exp(bias),
        2 => exp(bias + 1),
        3 => exp(bias - 1),
        4 => exp((1 << e) - 1),
        5 => exp((1 << e) - 1) | quiet | (r.next() & (quiet - 1)),
        6 => exp((1 << e) - 1) | (1 + r.below(quiet - 1)),
        7 => exp(1),
        8 => fmax,
        9 => 1 + r.below(4),
        10 => exp((1 << e) - 2) | fmax,
        11 => exp((1 << e) - 2) | (r.next() & fmax),
        12 => exp(bias / 2 + r.below(3)) | (r.next() & fmax),
        13 => exp(1) | (r.next() & 0xf),
        14 => exp(bias + r.below(70)) | (r.next() & fmax),
        15 => r.next() & fmax,
        _ => r.next() & ((1u64 << (e + f)) - 1),
    };
    let sign = (r.below(2)) << (e + f);
    v | sign
}

/// A 128-bit register of lanes of one width, each a special value.
fn vector(r: &mut Rng) -> u128 {
    let (w, e, f) = match r.below(4) {
        0 => (16u32, 5u32, 10u32),
        1 | 2 => (32, 8, 23),
        _ => (64, 11, 52),
    };
    let mut v = 0u128;
    for i in 0..128 / w {
        v |= u128::from(special(e, f, r)) << (i * w);
    }
    v
}

/// A general register: small integers, specials of every width, or random.
fn word(r: &mut Rng) -> u64 {
    match r.below(6) {
        0 => r.below(64),
        1 => special(5, 10, r),
        2 => special(8, 23, r),
        3 => special(11, 52, r),
        4 => r.next() >> r.below(64),
        _ => r.next(),
    }
}

const HARNESS: &str = r#"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <relift/arm64/abi.h>
#include <relift/arm64/fp_slow.h>
#include "arm64.h"
#if defined(__x86_64__)
#include <immintrin.h>
#endif

extern const rl_fn cases[];
extern const unsigned case_count;

static uint8_t buf[WINDOW] __attribute__((aligned(64)));
static int fatal;

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem) { (void)c; (void)mem; return RL_OK; }
uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem) { (void)c; (void)mem; return RL_OK; }
int rl_svc(rl_ctx *c, uint8_t *mem, uint32_t imm) { (void)c; (void)mem; (void)imm; abort(); }
int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn) { (void)c; (void)mem; (void)pc; (void)insn; fatal = 1; return RL_PENDING; }
int rl_guest_fatal(rl_ctx *c, const char *tag, const char *fmt, ...) { (void)c; (void)tag; (void)fmt; fatal = 1; return RL_PENDING; }
int rl_guest_stop_at(rl_ctx *c, const char *kind, uint64_t pc, const char *fmt, ...) { (void)c; (void)kind; (void)pc; (void)fmt; fatal = 1; return RL_PENDING; }
uint64_t rl_mrs_cntpct(rl_ctx *c) { (void)c; return 0; }
void rl_msr_fpcr(rl_ctx *c, uint64_t v) { c->fpcr = (uint32_t)v; }
void rl_wfe(rl_ctx *c) { (void)c; }
void rl_preempt(rl_ctx *c) { c->time.budget = INT64_MAX; }
_Noreturn void rl_bad_resume(rl_ctx *c, uint8_t *mem, uint64_t fn) { (void)c; (void)mem; (void)fn; abort(); }
int rl_arm64_fp_flags_on;
uint32_t rl_coldcall_xsave_bytes;
int rl_arm64_fp_flags(void) { return rl_arm64_fp_flags_on; }
uint64_t rl_arm64_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc) { (void)c; (void)to; (void)pc; fatal = 1; return RL_PENDING; }

static void load(rl_ctx *c, const uint64_t *r, uint32_t fpcr)
{
    memset(c, 0, sizeof *c);
    memcpy(c->x, r, 31 * 8);
    c->sp = r[31];
    for (int i = 0; i < 32; i++) {
        memcpy(&c->v[i].b[0], &r[32 + 2 * i], 8);
        memcpy(&c->v[i].b[8], &r[33 + 2 * i], 8);
    }
    c->fpcr = fpcr;
}

int main(int argc, char **argv)
{
    if (argc != 2 && argc != 3)
        return 2;
#if defined(__x86_64__)
    if (argc == 3)
        rl_fp_host_fma = 0;
#endif
    FILE *in = fopen(argv[1], "rb");
    if (!in)
        return 2;
    static rl_ctx a, b;
    uint64_t rec[HEAD + REGS];
    uint8_t *mem = (uint8_t *)((uintptr_t)buf - (uintptr_t)BASE);
    unsigned long runs = 0, fz = 0, unsupported = 0, bad = 0;
    while (fread(rec, sizeof rec, 1, in) == 1) {
        if (rec[0] >= case_count)
            return 3;
        uint32_t w = (uint32_t)rec[2], fpcr = (uint32_t)rec[4];
        load(&b, rec + HEAD, fpcr);
        fatal = 0;
        rl_arm64_fp_flags_on = 0;
        int rb = rl_fp_slow(&b, mem, rec[1], w);
        if (rb == RL_OK && rec[3] == 3) {
            b.fpcr = ((uint32_t)b.x[9] & 0x07C80000u) | (b.fpcr & RL_FPCR_EXACT);
            rb = rl_fp_slow(&b, mem, rec[1] + 8, w);
        }
        if (rb != RL_OK || fatal) {
            unsupported++;
            continue;
        }
        load(&a, rec + HEAD, fpcr);
        rl_arm64_fp_flags_on = FLAGS;
        rl_fp_host_clear();
#if defined(__x86_64__) && defined(RL_FP_MXCSR_ENTRY)
        _mm_setcsr((_mm_getcsr() & ~0x8040u) | ((fpcr & RL_FPCR_FZ) ? 0x8040u : 0u));
#elif defined(__aarch64__)
        rl_host_set_fpcr(fpcr); /* as rl_call_guest does on an arm64 host */
#endif
        uint64_t ra = cases[rec[0]](&a, mem);
#if defined(__x86_64__) && defined(RL_FP_MXCSR_ENTRY)
        _mm_setcsr(_mm_getcsr() & ~0x8040u);
#elif defined(__aarch64__)
        rl_host_set_fpcr(0);
#endif
        uint32_t fa = (a.fpsr | rl_fp_host_flags()) & 0x9Fu;
        rl_fp_host_clear();
        runs++;
        fz += (fpcr & RL_FPCR_FZ) != 0;
        int same = !fatal && ra == RL_OK && (!FLAGS || fa == (b.fpsr & 0x9Fu)) && !memcmp(a.x, b.x, sizeof a.x) &&
                   !memcmp(a.v, b.v, sizeof a.v) && !memcmp(a.nzcv, b.nzcv, sizeof a.nzcv) && a.fpcr == b.fpcr;
        if (!same) {
            bad++;
            int vi = -1;
            for (int i = 0; i < 32 && vi < 0; i++)
                if (memcmp(&a.v[i], &b.v[i], 16))
                    vi = i;
            printf("BAD %08x n %u fpcr %#x ra %llu nzcv %d%d%d%d want %d%d%d%d fpsr %#x want %#x", (unsigned)w, (unsigned)rec[3], fpcr,
                   (unsigned long long)ra, a.nzcv[0], a.nzcv[1], a.nzcv[2], a.nzcv[3], b.nzcv[0], b.nzcv[1], b.nzcv[2],
                   b.nzcv[3], fa, b.fpsr & 0x9Fu);
            if (vi >= 0) {
                uint64_t h[2], g[2];
                memcpy(h, &a.v[vi], 16);
                memcpy(g, &b.v[vi], 16);
                printf(" v%d %016llx%016llx want %016llx%016llx", vi, (unsigned long long)h[1], (unsigned long long)h[0],
                       (unsigned long long)g[1], (unsigned long long)g[0]);
            }
            printf(" in");
            for (int i = 0; i < 4; i++)
                printf(" v%d=%016llx%016llx", i, (unsigned long long)rec[HEAD + 33 + 2 * i],
                       (unsigned long long)rec[HEAD + 32 + 2 * i]);
            printf(" x9=%llx\n", (unsigned long long)rec[HEAD + 9]);
        }
    }
    printf("DONE runs %lu fz %lu unsupported %lu bad %lu\n", runs, fz, unsupported, bad);
    return 0;
}
"#;

fn write(path: &Path, bytes: &[u8]) {
    relift_cache::write_if_changed(path, bytes).expect("the scratch file is writable");
}

fn clang(cc: &Path, args: &[String]) {
    let out = relift_proc::command(cc)
        .args(args)
        .output()
        .expect("clang runs");
    assert!(
        out.status.success(),
        "clang {}:\n{}",
        args.join(" "),
        String::from_utf8_lossy(&out.stderr)
    );
}

/// Whether the block's FPCR guard lets FZ through.
fn fz_guarded(b: &Block) -> bool {
    b.insts
        .iter()
        .any(|i| matches!(i.op, Op::Guard(_, SLOW_FPCR_FZ)))
}

/// Whether the block has an intrinsic other than the FP ones.
fn other_intrinsic(b: &Block) -> bool {
    b.insts.iter().any(|i| match &i.op {
        Op::Intrinsic(c) => !matches!(
            c.name,
            relift_cpu_arm64::lift::system::FP_RAISE | relift_cpu_arm64::lift::system::MSR_FPCR
        ),
        _ => false,
    })
}

/// A lifted case: its address, its word and the blocks of its instructions.
type Case = (u64, u32, Vec<(u64, u32, Block)>);

#[test]
fn fz_tolerant_forms_match_the_exact_layer_under_fz() {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("..");
    let forms = std::fs::read_to_string(root.join("cpus/arm64/gen/forms.txt"))
        .expect("forms.txt is readable");
    let fe = Arm64 {
        cpu: relift_cpu_arm64::cpu::Cpu::new(Features::ALL, relift_cpu_arm64::cpu::Va::BITS39),
    };
    let mut r = Rng(0x0f2f_2e6d);
    let mut cases: Vec<Case> = Vec::new();
    let mut forms_seen = 0;
    for f in relift_cpu_arm64::lift::sail::FormLine::all(&forms) {
        let enc = f.encoding;
        let mut got = 0;
        for _ in 0..200 {
            if got == WORDS {
                break;
            }
            let w = f.value() | (r.next() as u32 & !f.mask());
            if decode(w).map(|i| i.encoding) != Some(enc) || (w >> 5) & 31 == 9 || w & 31 == 9 {
                continue;
            }
            let pc = 0x40_0000_0000 + (cases.len() as u64) * 0x4000_0000;
            let Ok(b) = fe.lift(&w.to_le_bytes(), pc) else {
                continue;
            };
            if !fz_guarded(&b) || other_intrinsic(&b) || !matches!(b.exit.flow, Flow::Jump) {
                continue;
            }
            cases.push((pc, w, vec![(pc, w, b)]));
            if got == 0 {
                let pc = 0x40_0000_0000 + (cases.len() as u64) * 0x4000_0000;
                let t = [w, MSR_FPCR_X9, w]
                    .iter()
                    .enumerate()
                    .map(|(i, &w)| {
                        let at = pc + 4 * i as u64;
                        (at, w, fe.lift(&w.to_le_bytes(), at).expect("lifts"))
                    })
                    .collect();
                cases.push((pc, w, t));
                forms_seen += 1;
            }
            got += 1;
        }
    }
    assert!(forms_seen > 100, "only {forms_seen} forms let FZ through");
    let mut input = Vec::new();
    for (k, (pc, w, blocks)) in cases.iter().enumerate() {
        for s in 0..STATES {
            let fpcr = if s % 2 == 0 { FZ } else { 0 };
            input.extend([k as u64, *pc, u64::from(*w), blocks.len() as u64, fpcr]);
            for i in 0..31 {
                input.push(if i == 9 {
                    fpcr ^ FZ
                } else if i == ((w >> 5) & 31) as usize {
                    BASE + 0x1000 + (r.below(0x2000) & !15)
                } else {
                    word(&mut r)
                });
            }
            input.push(BASE + 0x2000 + (r.below(0x800) & !15));
            for _ in 0..32 {
                let v = vector(&mut r);
                input.extend([v as u64, (v >> 64) as u64]);
            }
        }
    }
    let fns: Vec<Function<'_>> = cases
        .iter()
        .enumerate()
        .map(|(k, (pc, _, blocks))| Function {
            entry: *pc,
            name: format!("F_{k}"),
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
                .collect(),
            tables: BTreeMap::new(),
            pads: Default::default(),
            guesses: Default::default(),
            entries: Default::default(),
        })
        .collect();
    let out = emit(
        &fe,
        &fns,
        &[],
        &Options {
            shard_bytes: SHARD,
            ..Options::default()
        },
    );
    let dir = std::env::var_os("RELIFT_EMIT_FP_FZ_KEEP")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("emit-fp-fz"));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    let mut table = String::from("#include <relift/arm64/abi.h>\n");
    for f in &fns {
        table.push_str(&format!("RL_LIFTED({});\n", f.name));
    }
    table.push_str("const rl_fn cases[] = {\n");
    for f in &fns {
        table.push_str(&format!("    {},\n", f.name));
    }
    table.push_str(&format!(
        "}};\nconst unsigned case_count = {}u;\n",
        fns.len()
    ));
    let mut lifted = vec![dir.join("cases.c")];
    write(&lifted[0], table.as_bytes());
    write(&dir.join("harness.c"), HARNESS.as_bytes());
    for f in &out.files {
        write(&dir.join(&f.name), f.text.as_bytes());
        if f.name.starts_with("shard") {
            lifted.push(dir.join(&f.name));
        }
    }
    let rt = root.join("runtime");
    let x86 = cfg!(target_arch = "x86_64");
    let common: Vec<String> = [
        "-std=c11",
        "-O2",
        "-ffp-contract=off",
        "-w",
        "-D_GNU_SOURCE",
        &format!("-DWINDOW={WINDOW}"),
        &format!("-DBASE=UINT64_C({BASE:#x})"),
        &format!("-DREGS={REGS}"),
        &format!("-DHEAD={HEAD}"),
        &format!("-I{}", rt.join("core/include").display()),
        &format!("-I{}", rt.join("cpus/arm64/include").display()),
        &format!("-I{}", rt.join("cpus/arm64").display()),
        &format!("-I{}", rt.join("core").display()),
    ]
    .iter()
    .map(|s| s.to_string())
    .chain(x86.then(|| "-mcx16".to_string()))
    .collect();
    let with = |extra: &[&str]| -> Vec<String> {
        common
            .iter()
            .cloned()
            .chain(extra.iter().map(|s| s.to_string()))
            .collect()
    };
    // (name, lifted-code flags, the harness's FLAGS)
    let mut configs: Vec<(&str, Vec<String>, u32)> = vec![
        (
            "flags",
            with(&["-DRL_FP_FLAGS", "-ffp-exception-behavior=strict"]),
            1,
        ),
        ("plain", with(&[]), 0),
    ];
    if x86 {
        configs.push(("mxcsr", with(&["-DRL_FP_MXCSR_ENTRY", "-DRL_CHECKS"]), 0));
    }
    let runtime = with(&["-DRL_BUILDING_RUNTIME"]);
    let mut jobs: Vec<(PathBuf, Vec<String>, PathBuf)> = Vec::new();
    for c in ["fp.c", "fp_slow.c", "fp16.c", "crypto.c"] {
        jobs.push((
            rt.join("cpus/arm64").join(c),
            runtime.clone(),
            dir.join(format!("rt_{c}.o")),
        ));
    }
    jobs.push((
        rt.join("core/finish.c"),
        runtime.clone(),
        dir.join("rt_finish.c.o"),
    ));
    for (name, flags, harness_flags) in &configs {
        for (i, s) in lifted.iter().enumerate() {
            jobs.push((s.clone(), flags.clone(), dir.join(format!("{name}_{i}.o"))));
        }
        let mut h = flags.clone();
        h.push(format!("-DFLAGS={harness_flags}"));
        jobs.push((
            dir.join("harness.c"),
            h,
            dir.join(format!("{name}_harness.o")),
        ));
    }
    let next = std::sync::atomic::AtomicUsize::new(0);
    let threads = std::thread::available_parallelism().map_or(4, |n| n.get().min(16));
    std::thread::scope(|s| {
        for _ in 0..threads.min(jobs.len()) {
            s.spawn(|| {
                loop {
                    let i = next.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                    let Some((src, flags, obj)) = jobs.get(i) else {
                        break;
                    };
                    let mut a = flags.clone();
                    a.extend([
                        "-c".into(),
                        src.display().to_string(),
                        "-o".into(),
                        obj.display().to_string(),
                    ]);
                    clang(&cc, &a);
                }
            });
        }
    });
    let bytes: Vec<u8> = input.iter().flat_map(|w| w.to_le_bytes()).collect();
    write(&dir.join("in.bin"), &bytes);
    let mut bad: Vec<String> = Vec::new();
    for (name, _, _) in &configs {
        let exe = dir.join(format!("{name}_harness"));
        let mut a: Vec<String> = ["fp.c", "fp_slow.c", "fp16.c", "crypto.c"]
            .iter()
            .map(|c| dir.join(format!("rt_{c}.o")).display().to_string())
            .collect();
        a.push(dir.join("rt_finish.c.o").display().to_string());
        for i in 0..lifted.len() {
            a.push(dir.join(format!("{name}_{i}.o")).display().to_string());
        }
        a.push(dir.join(format!("{name}_harness.o")).display().to_string());
        a.extend(["-lm".into(), "-o".into(), exe.display().to_string()]);
        clang(&cc, &a);
        // On x86-64 again as on a host without FMA3 (`rl_fp_host_fma` cleared).
        for fma in if x86 { &[true, false][..] } else { &[true][..] } {
            let mut cmd = relift_proc::command(&exe);
            cmd.arg(dir.join("in.bin"));
            if !fma {
                cmd.arg("nofma");
            }
            let run = cmd.output().expect("the harness runs");
            let text = String::from_utf8_lossy(&run.stdout);
            assert!(
                run.status.success(),
                "{name} harness: {}{}",
                text.lines().last().unwrap_or(""),
                String::from_utf8_lossy(&run.stderr)
            );
            let done = text
                .lines()
                .find(|l| l.starts_with("DONE"))
                .expect("the harness reports");
            eprintln!("{name} fma {fma}: {} cases; {done}", cases.len());
            let runs: u64 = done
                .split_whitespace()
                .nth(2)
                .and_then(|n| n.parse().ok())
                .unwrap_or(0);
            assert!(
                runs as usize * 2 >= cases.len() * STATES,
                "{name}: only {runs} runs compared"
            );
            bad.extend(
                text.lines()
                    .filter(|l| l.starts_with("BAD"))
                    .map(|l| format!("{name} fma {fma}: {l}")),
            );
        }
    }
    assert!(
        bad.is_empty(),
        "{} mismatches:\n{}",
        bad.len(),
        bad.iter().take(60).cloned().collect::<Vec<_>>().join("\n")
    );
}
