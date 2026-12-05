//! The emitted C of the IA-32 frontend's MMX, SSE and x87 instructions
//! means what the native CPU does: every vector of
//! `cpus/x86/tests/kat-fp` (`relift-cpu-x86-gen
//! kat-fp`; the line format is in `cpus/x86/gen/src/kat_fp.rs`) whose
//! instruction lifts is emitted as a one-instruction function, compiled with
//! clang at the lifted-code flags together with the runtime's
//! floating-point code, and run on the vector's state. The general-purpose
//! registers, the status flags, the x87 control, status and abridged tag
//! words, MXCSR, the x87 and XMM registers, the memory, the next address
//! and (for the x87 classes) the last-instruction opcode and pointers must
//! equal the native run's. Vectors whose instruction traps natively are
//! left out, and so are those run with a floating-point exception
//! unmasked, which relift does not lift yet (`TRAP_FP_UNMASKED`). Skipped
//! with a note when clang is not on `PATH`.
//!
//! Every field is compared exactly against `kat-fp`, recorded on an AMD Zen 4:
//! relift models one CPU (CPUID answers one fixed baseline), so its x87 last
//! opcode and data pointer, DPPS and the rest are that CPU's on every host.
//! The one exception is what the runtime computes with the host's own x87
//! instruction, the transcendentals (FPATAN, FYL2X, FYL2XP1, F2XM1, FSIN, FCOS,
//! FPTAN; `runtime/cpus/x86/fp.c`): their results differ between Intel and
//! AMD, so on an x86 host the ST registers and the status word (with C1) of the
//! `x87-trans` vectors are compared exactly against the set recorded on the
//! host's vendor (`kat-fp-intel/x87-trans.txt` on Intel); a vendor with no
//! recorded set fails. That lifted programs then differ between Intel and AMD
//! hosts while CPUID names one CPU is a known gap: the exact answer is a
//! software transcendental path that reproduces the modeled CPU on every host.

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::path::{Path, PathBuf};

use relift_cpu_x86::X86;
use relift_emit::{Function, Insn, Options, emit};
use relift_guest::Frontend;
use relift_ir::{Block, Flow};

/// The EFLAGS bits compared: CF, PF, AF, ZF, SF, DF and OF.
const FLAGS: u128 = 0xCD5;
/// The guest address of the first case; each case gets its own page.
const CODE: u64 = 0x2000_0000;

const HARNESS: &str = r#"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <relift/x86/abi.h>

extern const rl_fn cases[];
extern const unsigned case_count;
static uint32_t next_pc;

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem) { (void)mem; next_pc = c->pc; return c->pc; }
uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem) { return rl_dispatch_miss(c, mem); }
int rl_x86_trap(rl_ctx *c, uint8_t *mem, uint32_t code) { (void)mem; (void)code; c->pend.kind = RL_PEND_EXIT_PROCESS; return RL_PENDING; }
static uint32_t guard_code;
int rl_x86_guard_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc) { (void)mem; (void)pc; guard_code = code; c->pend.kind = RL_PEND_EXIT_PROCESS; return RL_PENDING; }
int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn) { (void)mem; (void)pc; (void)insn; c->pend.kind = RL_PEND_EXIT_PROCESS; return RL_PENDING; }
uint64_t rl_x86_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc) { (void)c; (void)pc; return to; }
void rl_preempt(rl_ctx *c) { c->time.budget = INT64_MAX; }
_Noreturn void rl_bad_resume(rl_ctx *c, uint8_t *mem, uint64_t fn) { (void)c; (void)mem; (void)fn; abort(); }

static rl_u128 hex128(const char *s)
{
    rl_u128 v = 0;
    for (; *s; s++) {
        int d = *s <= '9' ? *s - '0' : (*s | 32) - 'a' + 10;
        v = v << 4 | (rl_u128)d;
    }
    return v;
}

static void put128(rl_u128 v)
{
    char b[40];
    int n = 0;
    do {
        b[n++] = "0123456789abcdef"[(unsigned)(v & 15)];
        v >>= 4;
    } while (v);
    while (n)
        putchar(b[--n]);
}

static void list(rl_u128 *out, unsigned n)
{
    char w[1024];
    if (scanf("%1023s", w) != 1)
        exit(3);
    char *p = w;
    for (unsigned i = 0; i < n; i++) {
        char *e = strchr(p, ',');
        if (e)
            *e = 0;
        out[i] = hex128(p);
        p = e ? e + 1 : p + strlen(p);
    }
}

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
        c->seg[1] = 0x23;
        for (int i = 0; i < 8; i++)
            scanf("%x", &c->r[i]);
        unsigned fl, fcw, fsw, ftw, mx;
        scanf("%x %x %x %x %x", &fl, &fcw, &fsw, &ftw, &mx);
        c->cf = fl & 1; c->pf = fl >> 2 & 1; c->af = fl >> 4 & 1; c->zf = fl >> 6 & 1;
        c->sf = fl >> 7 & 1; c->df = fl >> 10 & 1; c->of = fl >> 11 & 1; c->if_ = 1;
        c->fcw = (uint16_t)fcw;
        c->fsw = (uint16_t)((fsw & ~fcw & 0x3Fu) ? (fsw | 0x8080u) : (fsw & ~0x8080u));
        c->mxcsr = mx;
        c->ftw = 0;
        for (int p = 0; p < 8; p++)
            if (!(ftw >> p & 1))
                c->ftw |= (uint16_t)(3u << (2 * p));
        rl_u128 st[8];
        list(st, 8);
        unsigned top = fsw >> 11 & 7;
        for (unsigned i = 0; i < 8; i++)
            c->st[(top + i) & 7] = st[i];
        list(c->xmm, 8);
        static char hx[4096];
        if (scanf("%4095s", hx) != 1)
            return 3;
        int n = (int)strlen(hx) / 2;
        for (int i = 0; i < n; i++) {
            unsigned b;
            sscanf(hx + 2 * i, "%2x", &b);
            mem[0x10000000u + i] = (uint8_t)b;
        }
        next_pc = 0;
        guard_code = 0;
        uint64_t r = cases[k](c, mem);
        if (guard_code == RL_X86_TRAP_FP_UNMASKED) {
            printf("unmasked\n");
            continue;
        }
        if (r != RL_PENDING || c->pend.kind == RL_PEND_NONE)
            next_pc = next_pc ? next_pc : (uint32_t)r;
        for (int i = 0; i < 8; i++)
            printf("%x ", c->r[i]);
        unsigned out = c->cf | c->pf << 2 | c->af << 4 | c->zf << 6 | c->sf << 7 | c->df << 10 | c->of << 11;
        unsigned abr = 0;
        for (int p = 0; p < 8; p++)
            if ((c->ftw >> (2 * p) & 3) != 3)
                abr |= 1u << p;
        printf("%x %x %x %x %x %x %x %x %x ", out, next_pc, c->fcw, c->fsw, abr, c->mxcsr, c->fop, c->fip, c->fdp);
        top = c->fsw >> 11 & 7;
        for (unsigned i = 0; i < 8; i++) {
            put128(c->st[(top + i) & 7] & (((rl_u128)1 << 80) - 1));
            putchar(i < 7 ? ',' : ' ');
        }
        for (unsigned i = 0; i < 8; i++) {
            put128(c->xmm[i]);
            putchar(i < 7 ? ',' : ' ');
        }
        for (int i = 0; i < n; i++)
            printf("%02x", mem[0x10000000u + i]);
        printf("\n");
    }
    return 0;
}
"#;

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

fn num(s: &str) -> u128 {
    u128::from_str_radix(s, 16).expect("hex number")
}

/// One vector: its case, input text for the harness, the native answer's
/// fields and whether the x87 pointers are compared.
struct Vector {
    case: usize,
    class: String,
    line: String,
    want: Vec<String>,
    /// The modeled CPU's (`kat-fp`'s) status word and ST registers, before the
    /// host vendor's transcendentals replace them in `want`.
    model: (String, String),
    x87: bool,
}

/// The C sources of the runtime the floating-point intrinsics call
/// (`fp.c` includes the vendored SoftFloat).
fn runtime_sources(rt: &Path) -> Vec<PathBuf> {
    vec![rt.join("cpus/x86/fp.c")]
}

#[test]
fn emitted_simd_and_fp_c_matches_the_native_cpu() {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("..");
    let kat = root.join("cpus/x86/tests/kat-fp");
    // The host-computed transcendentals of this host's vendor (see `host_trans`).
    let host = host_trans(&root);
    let fe = X86;
    let mut cases: Vec<(u64, Vec<u8>, Block)> = Vec::new();
    let mut by_code: BTreeMap<Vec<u8>, usize> = BTreeMap::new();
    let mut vectors = Vec::new();
    let mut names: Vec<_> = std::fs::read_dir(&kat)
        .expect("kat-fp dir")
        .map(|e| e.expect("entry").path())
        .collect();
    names.sort();
    let mut totals: BTreeMap<String, usize> = BTreeMap::new();
    for path in names {
        let class = path
            .file_stem()
            .map(|s| s.to_string_lossy().into_owned())
            .unwrap_or_default();
        let text = std::fs::read_to_string(&path).expect("vectors");
        for l in text.lines().filter(|l| !l.starts_with('#')) {
            *totals.entry(class.clone()).or_default() += 1;
            let (i, o) = l.split_once(" -> ").expect("arrow");
            let i: Vec<&str> = i.split(' ').collect();
            let o: Vec<&str> = o.split(' ').collect();
            if o[9] != "0" {
                continue;
            }
            let code: Vec<u8> = (0..i[0].len() / 2)
                .map(|k| u8::from_str_radix(&i[0][2 * k..2 * k + 2], 16).expect("hex"))
                .collect();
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
                    cases.push((pc, code, b));
                    cases.len() - 1
                }
            };
            let mut want: Vec<String> = o.iter().map(|s| (*s).to_string()).collect();
            if want[19] == "=" {
                want[19] = i[16].to_string();
            }
            for (k, from) in [(17, 14), (18, 15)] {
                if want[k] == "=" {
                    want[k] = i[from].to_string();
                }
            }
            // The modeled CPU's status word and ST, which the software
            // fallback is measured against on every host.
            let model = (want[11].clone(), want[17].clone());
            if class == "x87-trans"
                && let Some(h) = host.as_ref().and_then(|h| h.get(i.join(" ").as_str()))
            {
                want[11] = h.0.clone();
                want[17] = h.1.clone();
            }
            vectors.push(Vector {
                case,
                class: class.clone(),
                line: format!("{case} {}\n", i[1..17].join(" ")),
                want,
                model,
                x87: class.starts_with("x87"),
            });
        }
    }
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
    let out = emit(&fe, &fns, &[], &Options::default());
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("emit-x86-fp");
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("scratch dir");
    let rt = root.join("runtime");
    let flags: Vec<String> = [
        "-std=c11".to_string(),
        "-O2".into(),
        "-ffp-contract=off".into(),
        "-w".into(),
        "-D_GNU_SOURCE".into(),
        format!("-I{}", rt.join("core/include").display()),
        format!("-I{}", rt.join("cpus/x86/include").display()),
    ]
    .to_vec();
    let mut objs = Vec::new();
    let mut table = String::from("#include <relift/x86/abi.h>\n");
    for f in &fns {
        let _ = writeln!(table, "RL_LIFTED({});", f.name);
    }
    table.push_str("const rl_fn cases[] = {\n");
    for f in &fns {
        let _ = writeln!(table, "    {},", f.name);
    }
    let _ = writeln!(table, "}};\nconst unsigned case_count = {}u;", fns.len());
    let mut sources = vec![
        ("harness.c".to_string(), HARNESS.to_string()),
        ("cases.c".to_string(), table),
    ];
    sources.extend(out.files.into_iter().map(|f| (f.name, f.text)));
    let mut compile = |src: &Path, name: &str| {
        let o = dir.join(format!("{name}.o"));
        let mut a = flags.clone();
        a.extend([
            "-c".into(),
            src.display().to_string(),
            "-o".into(),
            o.display().to_string(),
        ]);
        clang(&cc, &a);
        objs.push(o.display().to_string());
    };
    for (name, text) in &sources {
        let p = dir.join(name);
        relift_cache::write_if_changed(&p, text.as_bytes()).expect("write source");
        if name.ends_with(".c") {
            compile(&p, name);
        }
    }
    for (k, src) in runtime_sources(&rt).iter().enumerate() {
        compile(src, &format!("rt{k}"));
    }
    let exe = dir.join("harness");
    let mut a = objs.clone();
    a.extend(["-o".into(), exe.display().to_string()]);
    clang(&cc, &a);
    // The same harness with the x87 transcendentals on their binary128
    // fallback (RL_X87_SOFT), as on a host without an x87.
    let soft_obj = dir.join("rt-soft.o");
    let mut sa = flags.clone();
    sa.extend([
        "-DRL_X87_SOFT".into(),
        "-c".into(),
        rt.join("cpus/x86/fp.c").display().to_string(),
        "-o".into(),
        soft_obj.display().to_string(),
    ]);
    clang(&cc, &sa);
    let soft_exe = dir.join("harness-soft");
    let mut a: Vec<String> = objs
        .iter()
        .filter(|o| !o.ends_with("rt0.o"))
        .cloned()
        .collect();
    a.extend([
        soft_obj.display().to_string(),
        "-o".into(),
        soft_exe.display().to_string(),
    ]);
    clang(&cc, &a);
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
    let mut ran: BTreeMap<String, (usize, usize)> = BTreeMap::new();
    let mut unmasked = 0;
    let mut kinds: BTreeMap<String, usize> = BTreeMap::new();
    for (v, l) in vectors.iter().zip(&lines) {
        if *l == "unmasked" {
            unmasked += 1;
            continue;
        }
        let w: Vec<&str> = l.split(' ').collect();
        let (pc, _, b) = &cases[v.case];
        let mut errs = Vec::new();
        for (k, (g, n)) in w.iter().zip(&v.want).take(8).enumerate() {
            if num(g) != num(n) {
                errs.push(format!("r{k}"));
            }
        }
        if num(w[8]) & FLAGS != num(&v.want[8]) & FLAGS {
            errs.push("flags".into());
        }
        let want_next = (*pc as u32).wrapping_add(b.len);
        if num(w[9]) != u128::from(want_next) && matches!(b.exit.flow, Flow::Jump) {
            errs.push("next".into());
        }
        for (k, name) in [(10, "fcw"), (11, "fsw"), (12, "ftw"), (13, "mxcsr")] {
            if num(w[k]) != num(&v.want[k]) {
                errs.push(name.into());
            }
        }
        if v.x87 {
            if num(w[14]) != num(&v.want[14]) {
                errs.push("fop".into());
            }
            let abs = (num(&v.want[15]) + u128::from(CODE)) & 0xFFFF_FFFF;
            let rel = num(w[15]).wrapping_sub(u128::from(*pc)) & 0xFFFF_FFFF;
            if rel != num(&v.want[15]) && num(w[15]) != abs {
                errs.push("fip".into());
            }
            if num(w[16]) != num(&v.want[16]) {
                errs.push("fdp".into());
            }
        }
        for (k, name) in [(17, "st"), (18, "xmm")] {
            let g: Vec<u128> = w[k].split(',').map(num).collect();
            let n: Vec<u128> = v.want[k].split(',').map(num).collect();
            if g != n {
                errs.push(name.into());
            }
        }
        if w[19] != v.want[19] {
            errs.push("mem".into());
        }
        let e = ran.entry(v.class.clone()).or_default();
        e.0 += 1;
        // Off x86-64 the transcendentals always take the binary128 fallback, which
        // differs from the native CPU on the vectors `fallback` counts exactly below.
        let soft_only = !cfg!(target_arch = "x86_64") && {
            let code: String = cases[v.case].1.iter().map(|x| format!("{x:02x}")).collect();
            FALLBACK_MISMATCHES.iter().any(|(c, _)| *c == code)
        };
        if !errs.is_empty() && soft_only {
            e.1 += 1;
        } else if !errs.is_empty() {
            e.1 += 1;
            let code: String = cases[v.case].1.iter().map(|x| format!("{x:02x}")).collect();
            let key = format!("{} {code} [{}]", v.class, errs.join(","));
            if !kinds.contains_key(&key) {
                eprintln!(
                    "first of {key}: {}\n  got    {l}\n  native {}",
                    v.line.trim(),
                    v.want.join(" ")
                );
            }
            *kinds.entry(key).or_default() += 1;
            bad.push(format!(
                "{} {} [{}]: {l}\n  native {}",
                cases[v.case]
                    .1
                    .iter()
                    .map(|x| format!("{x:02x}"))
                    .collect::<String>(),
                v.line.trim(),
                errs.join(","),
                v.want.join(" ")
            ));
        }
    }
    for (k, n) in &kinds {
        eprintln!("{n:5} {k}");
    }
    for (class, total) in &totals {
        let (n, d) = ran.get(class).copied().unwrap_or_default();
        eprintln!("{class}: {n} of {total} compared, {d} differ");
    }
    eprintln!(
        "{} cases, {} vectors compared, {} differ, {unmasked} with an exception unmasked (not lifted)",
        cases.len(),
        vectors.len() - unmasked,
        bad.len()
    );
    assert!(
        bad.is_empty(),
        "{}",
        bad.iter().take(20).cloned().collect::<Vec<_>>().join("\n")
    );
    fallback(&soft_exe, &dir, &cases, &vectors);
}

/// The x87 transcendentals whose fallback (no host x87) is checked, and the
/// number of their vectors it gets wrong against the modeled CPU (`kat-fp`,
/// on every host: the fallback is host-independent binary128 code, and its
/// target is the modeled CPU, not the host's vendor): a change in a count
/// fails the test.
/// F2XM1, FYL2X, FPATAN and FYL2XP1, measured on the AMD Ryzen 9 7950X that
/// recorded the vectors: each a last-bit or C1 difference where the CPU's
/// own result is not correctly rounded. FPTAN, FSINCOS, FSIN and FCOS
/// reduce by the CPU's 66-bit pi as the CPU does; most of their differences
/// are operands so small that the sine is the operand itself, where the
/// CPU gives it, or one unit less, with C1 set by a rule not measured yet.
const FALLBACK_MISMATCHES: &[(&str, usize)] = &[
    ("d9f0", 5),
    ("d9f1", 2),
    ("d9f3", 9),
    ("d9f9", 4),
    ("d9f2", 22),
    ("d9fb", 47),
    ("d9fe", 372),
    ("d9ff", 376),
];

/// Runs the vectors of [`FALLBACK_MISMATCHES`] through the harness built
/// with the binary128 fallback and checks each form's count of vectors
/// whose result, flags or C1 differ from the native CPU's.
fn fallback(exe: &Path, dir: &Path, cases: &[(u64, Vec<u8>, Block)], vectors: &[Vector]) {
    let hex = |c: &[u8]| c.iter().map(|x| format!("{x:02x}")).collect::<String>();
    let picked: Vec<&Vector> = vectors
        .iter()
        .filter(|v| {
            let code = hex(&cases[v.case].1);
            FALLBACK_MISMATCHES.iter().any(|(c, _)| *c == code)
        })
        .collect();
    let input: String = picked.iter().map(|v| v.line.as_str()).collect();
    let in_path = dir.join("in-soft.txt");
    relift_cache::write_if_changed(&in_path, input.as_bytes()).expect("write input");
    let run = relift_proc::command("sh")
        .arg("-c")
        .arg(format!("{} < {}", exe.display(), in_path.display()))
        .output()
        .expect("the fallback harness runs");
    let got = String::from_utf8(run.stdout).expect("text");
    let mut counts: BTreeMap<String, (usize, usize)> = BTreeMap::new();
    for (v, l) in picked.iter().zip(got.lines()) {
        let code = hex(&cases[v.case].1);
        let e = counts.entry(code).or_default();
        if l == "unmasked" {
            continue;
        }
        e.0 += 1;
        let w: Vec<&str> = l.split(' ').collect();
        let num = |t: &str| u128::from_str_radix(t, 16).unwrap_or(u128::MAX);
        let regs = |t: &str| t.split(',').map(num).collect::<Vec<_>>();
        let same = num(w[11]) == num(&v.model.0) && regs(w[17]) == regs(&v.model.1);
        if !same {
            e.1 += 1;
            if e.1 <= 100 {
                eprintln!(
                    "fallback {}: fcw {} st {} | got fsw {} st0 {} | native fsw {} st0 {}",
                    hex(&cases[v.case].1),
                    v.line.split(' ').nth(9).unwrap_or(""),
                    v.line.split(' ').nth(14).unwrap_or(""),
                    w[11],
                    w[17].split(',').next().unwrap_or(""),
                    v.model.0,
                    v.model.1.split(',').next().unwrap_or("")
                );
            }
        }
    }
    let mut wrong = Vec::new();
    for (code, want) in FALLBACK_MISMATCHES {
        let (n, d) = counts.get(*code).copied().unwrap_or_default();
        eprintln!("fallback {code}: {d} of {n} differ from the native CPU");
        if d != *want {
            wrong.push(format!("{code}: {d} differ, recorded {want}"));
        }
    }
    assert!(
        wrong.is_empty(),
        "fallback counts changed: {}",
        wrong.join(", ")
    );
}

/// The ST registers and status word of every `x87-trans` vector as this host's
/// CPU vendor computes them, by the vector's input; `None` on an AMD host
/// (`kat-fp` is AMD's) or a host that is not x86-64. Panics for an x86
/// vendor with no recorded set.
fn host_trans(root: &Path) -> Option<std::collections::HashMap<String, (String, String)>> {
    let dir = host_vendor_dir()?;
    let path = root.join("cpus/x86/tests").join(dir).join("x87-trans.txt");
    let text = std::fs::read_to_string(&path).unwrap_or_else(|e| panic!("{}: {e}", path.display()));
    let mut m = std::collections::HashMap::new();
    for l in text.lines().filter(|l| !l.starts_with('#')) {
        let (i, o) = l.split_once(" -> ").expect("arrow");
        let o: Vec<&str> = o.split(' ').collect();
        let fi: Vec<&str> = i.split(' ').collect();
        let st = if o[17] == "=" { fi[14] } else { o[17] };
        m.insert(i.to_string(), (o[11].to_string(), st.to_string()));
    }
    Some(m)
}

/// The vector folder of this host's CPU vendor's transcendentals, `None` for
/// AMD (the main set) or a host that is not x86-64.
fn host_vendor_dir() -> Option<&'static str> {
    #[cfg(target_arch = "x86_64")]
    {
        let r = std::arch::x86_64::__cpuid(0);
        let mut v = [0u8; 12];
        v[..4].copy_from_slice(&r.ebx.to_le_bytes());
        v[4..8].copy_from_slice(&r.edx.to_le_bytes());
        v[8..].copy_from_slice(&r.ecx.to_le_bytes());
        match &v {
            b"AuthenticAMD" => None,
            b"GenuineIntel" => Some("kat-fp-intel"),
            _ => panic!(
                "no x87 transcendental vectors recorded on a {} CPU: record cpus/x86/tests/kat-fp-<vendor>/x87-trans.txt with relift-cpu-x86-gen kat-fp",
                String::from_utf8_lossy(&v)
            ),
        }
    }
    #[cfg(not(target_arch = "x86_64"))]
    {
        None
    }
}
