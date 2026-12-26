//! The emitted C of the x86-64 frontend means what the native CPU does: every
//! instruction of the known-answer vectors in `cpus/x86/tests/kat64` (this
//! machine's CPU, `relift-cpu-x86-gen kat64`) that lifts is emitted as a
//! one-instruction function through `relift-emit` with `relift/x64/abi.h`,
//! compiled with clang at the lifted-code flags and run on the vector's
//! registers, flags and memory, and the general-purpose registers, the status
//! flags, DF, the memory and the next address must equal the native run's.
//! Vectors whose instruction traps are left out (the runtime's trap path is
//! `runtime/cpus/x64/tests`). Skipped with a note when clang is not on `PATH`.

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::path::{Path, PathBuf};

use relift_cpu_x86::X64;
use relift_emit::{Function, Insn, Options, emit};
use relift_guest::Frontend;
use relift_ir::{Block, Flow};

/// The RFLAGS bits compared: CF, PF, AF, ZF, SF, DF and OF.
const FLAGS: u64 = 0xCD5;
/// The guest address of the first case; each case gets its own page.
const CODE: u64 = 0x2000_0000;

const COMMON: &str = r#"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <relift/x64/abi.h>

extern const rl_fn cases[];
extern const unsigned case_count;
static uint64_t next_pc;

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem) { (void)mem; next_pc = c->pc; return c->pc; }
uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem) { return rl_dispatch_miss(c, mem); }
int rl_x64_trap(rl_ctx *c, uint8_t *mem, uint32_t code) { (void)mem; (void)code; c->pend.kind = RL_PEND_EXIT_PROCESS; return RL_PENDING; }
int rl_x64_guard_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc) { (void)mem; (void)code; (void)pc; c->pend.kind = RL_PEND_EXIT_PROCESS; return RL_PENDING; }
int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn) { (void)mem; (void)pc; (void)insn; c->pend.kind = RL_PEND_EXIT_PROCESS; return RL_PENDING; }
uint64_t rl_x64_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc) { (void)c; (void)pc; return to; }
uint64_t rl_x64_load_seg(rl_ctx *c, unsigned seg, uint16_t sel) { (void)c; (void)seg; (void)sel; return 0; }
uint64_t rl_x64_str(uint8_t *mem, uint32_t spec, uint64_t rsi, uint64_t rdi, uint64_t rcx, uint64_t rax, uint64_t df) { (void)mem; (void)spec; (void)rsi; (void)rdi; (void)rcx; (void)rax; (void)df; abort(); }
uint64_t rl_x64_strv(uint8_t *mem, uint32_t spec, uint64_t rsi, uint64_t rdi, uint64_t n, uint64_t rax, uint64_t df) { (void)mem; (void)spec; (void)rsi; (void)rdi; (void)n; (void)rax; (void)df; abort(); }
void rl_preempt(rl_ctx *c) { c->time.budget = INT64_MAX; }
_Noreturn void rl_bad_resume(rl_ctx *c, uint8_t *mem, uint64_t fn) { (void)c; (void)mem; (void)fn; abort(); }

"#;

const HARNESS: &str = r#"
#define MEM_BASE 0x10000000u

int main(void)
{
    uint8_t *mem = mmap(NULL, (size_t)1 << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    static rl_ctx ctx;
    if (mem == MAP_FAILED)
        return 2;
    unsigned k;
    while (scanf("%u", &k) == 1) {
        rl_ctx *c = &ctx;
        memset(c, 0, sizeof *c);
        c->time.budget = INT64_MAX;
        for (int i = 0; i < 16; i++)
            scanf("%llx", (unsigned long long *)&c->r[i]);
        unsigned fl;
        scanf("%x", &fl);
        c->cf = fl & 1; c->pf = fl >> 2 & 1; c->af = fl >> 4 & 1; c->zf = fl >> 6 & 1;
        c->sf = fl >> 7 & 1; c->df = fl >> 10 & 1; c->of = fl >> 11 & 1; c->if_ = 1;
        uint8_t in[32];
        for (int i = 0; i < 32; i++) {
            unsigned b;
            scanf("%2x", &b);
            in[i] = (uint8_t)b;
        }
        /* Case k is lifted at CODE + k * 0x1000, so a RIP-relative operand
           lands k pages above the data the native run used: the same bytes
           go there too, and what the case wrote there is the native write. */
        uint64_t shift = (uint64_t)k * 0x1000u;
        memcpy(mem + MEM_BASE, in, 32);
        if (shift)
            memcpy(mem + MEM_BASE + shift, in, 32);
        next_pc = 0;
        uint64_t r = cases[k](c, mem);
        if (r != RL_PENDING || c->pend.kind == RL_PEND_NONE)
            next_pc = next_pc ? next_pc : r;
        for (int i = 0; i < 16; i++)
            printf("%016llx ", (unsigned long long)c->r[i]);
        unsigned out = c->cf | c->pf << 2 | c->af << 4 | c->zf << 6 | c->sf << 7 | c->df << 10 | c->of << 11;
        printf("%08x %016llx ", out, (unsigned long long)next_pc);
        for (int i = 0; i < 32; i++) {
            uint8_t b = mem[MEM_BASE + i];
            if (shift && mem[MEM_BASE + shift + i] != in[i])
                b = mem[MEM_BASE + shift + i];
            printf("%02x", b);
        }
        printf("\n");
    }
    return 0;
}
"#;

fn hex(s: &str) -> Vec<u8> {
    (0..s.len() / 2)
        .map(|i| u8::from_str_radix(&s[2 * i..2 * i + 2], 16).expect("hex"))
        .collect()
}

/// The destination register and REX.W of `LEA r, [rip + disp32]`.
fn lea_rip(code: &[u8]) -> Option<(usize, bool)> {
    let mut i = 0;
    while matches!(code.get(i), Some(0x66 | 0x67)) {
        i += 1;
    }
    let rex = match code.get(i) {
        Some(&r) if r & 0xF0 == 0x40 => {
            i += 1;
            r
        }
        _ => 0,
    };
    let (op, m) = (*code.get(i)?, *code.get(i + 1)?);
    (op == 0x8D && m & 0xC7 == 0x05)
        .then(|| (usize::from((m >> 3) & 7 | (rex & 4) << 1), rex & 8 != 0))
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

/// One vector: its case, input text for the harness and the expected
/// output words.
struct Vector {
    case: usize,
    line: String,
    want: Vec<u64>,
    mem: String,
}

#[test]
fn emitted_c_matches_the_native_cpu() {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("..");
    let kat = root.join("cpus/x86/tests/kat64");
    let fe = X64;
    let mut cases: Vec<(u64, Vec<u8>, Block)> = Vec::new();
    let mut by_code: BTreeMap<Vec<u8>, usize> = BTreeMap::new();
    let mut vectors = Vec::new();
    let mut names: Vec<_> = std::fs::read_dir(&kat)
        .expect("kat dir")
        .map(|e| e.expect("entry").path())
        .collect();
    names.sort();
    for path in names {
        let text = std::fs::read_to_string(&path).expect("vectors");
        for l in text.lines().filter(|l| !l.starts_with('#')) {
            let (i, o) = l.split_once(" -> ").expect("arrow");
            let i: Vec<&str> = i.split(' ').collect();
            let o: Vec<&str> = o.split(' ').collect();
            if o[17] != "0" {
                continue;
            }
            let code = hex(i[0]);
            let case = match by_code.get(&code) {
                Some(k) => *k,
                None => {
                    let pc = CODE + (cases.len() as u64) * 0x1000;
                    let Ok(b) = fe.lift(&code, pc) else {
                        continue;
                    };
                    if matches!(b.exit.flow, Flow::Trap(_)) {
                        continue;
                    }
                    by_code.insert(code.clone(), cases.len());
                    cases.push((pc, code.clone(), b));
                    cases.len() - 1
                }
            };
            let mut want: Vec<u64> = o[..17]
                .iter()
                .map(|w| u64::from_str_radix(w, 16).expect("word"))
                .collect();
            want[16] &= FLAGS;
            if let Some((reg, wide)) = lea_rip(&code) {
                // LEA of a RIP-relative operand gives the address, which
                // moves with the page the case is lifted at.
                let shift = (case as u64) * 0x1000;
                let v = want[reg].wrapping_add(shift);
                want[reg] = if wide { v } else { v & 0xFFFF_FFFF };
            }
            let mem = if o[18] == "=" { i[18] } else { o[18] };
            vectors.push(Vector {
                case,
                line: format!("{case} {}\n", i[1..19].join(" ")),
                want,
                mem: mem.to_string(),
            });
        }
    }
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("emit-x64");
    let exe = compile(&cc, &fe, &cases, &dir, HARNESS, false);
    let input: String = vectors.iter().map(|v| v.line.as_str()).collect();
    let in_path = dir.join("in.txt");
    relift_cache::write_if_changed(&in_path, input.as_bytes()).expect("write input");
    let run = relift_proc::command("sh")
        .arg("-c")
        .arg(format!("{} < {}", exe.display(), in_path.display()))
        .output()
        .expect("the harness runs");
    assert!(run.status.success(), "harness {}", run.status);
    let got = String::from_utf8(run.stdout).expect("text");
    let lines: Vec<&str> = got.lines().collect();
    assert_eq!(lines.len(), vectors.len(), "one answer per vector");
    let mut bad = Vec::new();
    for (v, l) in vectors.iter().zip(&lines) {
        let w: Vec<&str> = l.split(' ').collect();
        let regs: Vec<u64> = w[..17]
            .iter()
            .map(|x| u64::from_str_radix(x, 16).expect("word"))
            .collect();
        let next = u64::from_str_radix(w[17], 16).expect("next");
        let (pc, _, b) = &cases[v.case];
        let want_next = pc + u64::from(b.len);
        let next_ok = next == want_next || !matches!(b.exit.flow, Flow::Jump);
        if regs != v.want || w[18] != v.mem || !next_ok {
            bad.push(format!(
                "{}: {l}\n  native {:016x?} {} next {want_next:016x}",
                v.line.trim(),
                v.want,
                v.mem
            ));
        }
    }
    eprintln!(
        "{} cases, {} vectors compared, {} differ",
        cases.len(),
        vectors.len(),
        bad.len()
    );
    assert!(
        bad.is_empty(),
        "{}",
        bad.iter().take(20).cloned().collect::<Vec<_>>().join("\n")
    );
    assert!(vectors.len() > 5000, "only {} vectors", vectors.len());
}
fn compile(
    cc: &Path,
    fe: &X64,
    cases: &[(u64, Vec<u8>, Block)],
    dir: &Path,
    harness: &str,
    fp: bool,
) -> PathBuf {
    let fns: Vec<Function<'_>> = cases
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
    let _ = std::fs::remove_dir_all(dir);
    std::fs::create_dir_all(dir).expect("scratch dir");
    let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
    let flags: Vec<String> = [
        "-std=c11".to_string(),
        "-O2".into(),
        "-ffp-contract=off".into(),
        "-w".into(),
        "-D_GNU_SOURCE".into(),
        format!("-I{}", rt.join("core/include").display()),
        format!("-I{}", rt.join("cpus/x64/include").display()),
    ]
    .to_vec();
    let mut objs = Vec::new();
    let mut table = String::from("#include <relift/x64/abi.h>\n");
    for f in &fns {
        let _ = writeln!(table, "RL_LIFTED({});", f.name);
    }
    table.push_str("const rl_fn cases[] = {\n");
    for f in &fns {
        let _ = writeln!(table, "    {},", f.name);
    }
    let _ = writeln!(table, "}};\nconst unsigned case_count = {}u;", fns.len());
    let mut sources = vec![
        ("harness.c".to_string(), format!("{COMMON}{harness}")),
        ("cases.c".to_string(), table),
    ];
    sources.extend(out.files.into_iter().map(|f| (f.name, f.text)));
    for (name, text) in &sources {
        let p = dir.join(name);
        relift_cache::write_if_changed(&p, text.as_bytes()).expect("write source");
        if name.ends_with(".c") {
            let o = dir.join(format!("{name}.o"));
            let mut a = flags.clone();
            a.extend([
                "-c".into(),
                p.display().to_string(),
                "-o".into(),
                o.display().to_string(),
            ]);
            clang(cc, &a);
            objs.push(o.display().to_string());
        }
    }
    let exe = dir.join("harness");
    let mut a = objs;
    if fp {
        a.extend(flags);
        a.push(rt.join("cpus/x64/fp.c").display().to_string());
        a.push("-lm".into());
    }
    a.extend(["-o".into(), exe.display().to_string()]);
    clang(cc, &a);
    exe
}

/// With p = 23 or 52, (1+2^-p)*(1-2^-p)-1 is exactly -2^(-2p).
/// Rounding the product before adding instead gives zero and sets PE.
#[test]
fn zen2_scalar_fma_rounds_once() {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let fe = X64::zen2();
    let mut cases = Vec::new();
    for w in [0x71, 0xf1] {
        for op in [0x99, 0xa9, 0xb9] {
            let code = vec![0xc4, 0xe2, w, op, 0xc2];
            let pc = CODE + cases.len() as u64 * 0x1000;
            assert!(X64::jaguar().lift(&code, pc).is_err());
            let block = fe.lift(&code, pc).expect("Zen 2 scalar FMA3");
            cases.push((pc, code, block));
        }
    }
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("emit-x64-fma");
    let exe = compile(&cc, &fe, &cases, &dir, FMA, true);
    let out = relift_proc::command(exe)
        .output()
        .expect("FMA harness runs");
    eprint!("{}", String::from_utf8_lossy(&out.stdout));
    assert!(
        out.status.success(),
        "FMA harness {}: {}",
        out.status,
        String::from_utf8_lossy(&out.stderr)
    );
}

const FMA: &str = r#"
int main(void)
{
    static const uint64_t values[][4] = {
        {0x3f800001, 0x3f7ffffe, 0xbf800000, 0xa8800000},
        {0x3ff0000000000001, 0x3feffffffffffffe, 0xbff0000000000000, 0xb970000000000000}
    };
    static const unsigned order[][3] = {{0,2,1}, {0,1,2}, {2,0,1}};
    uint8_t mem[1] = {0};
    for (unsigned k = 0; k < case_count; ++k) {
        rl_ctx c = {0};
        c.time.budget = INT64_MAX;
        c.mxcsr = 0x1f80;
        const uint64_t *v = values[k / 3];
        for (unsigned i = 0; i < 3; ++i)
            c.xmm[i] = v[order[k % 3][i]];
        rl_u128 keep = ~(rl_u128)0 << (k < 3 ? 32 : 64);
        c.xmm[0] |= keep;
        c.ymmh[0] = ~(rl_u128)0;
        cases[k](&c, mem);
        if (c.xmm[0] != (keep | v[3]) || c.ymmh[0] || c.mxcsr != 0x1f80 || c.pend.kind != RL_PEND_NONE) {
            fprintf(stderr, "case %u: low=%llx mxcsr=%x\n", k, (unsigned long long)c.xmm[0], c.mxcsr);
            return 1;
        }
        printf("FMA3 case %u: %016llx mxcsr=%x\n", k, (unsigned long long)c.xmm[0], c.mxcsr);
    }
    return 0;
}
"#;
