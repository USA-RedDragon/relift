//! The emitted C of the IA-32 frontend's AVX and AVX2 instructions means
//! what the native CPU does: every vector of `cpus/x86/tests/kat-avx`
//! (this machine's CPU, `relift-cpu-x86-gen kat-avx`; the line format is in
//! `cpus/x86/gen/src/kat_avx.rs`) whose instruction lifts is emitted as a
//! one-instruction function, compiled with clang at the lifted-code flags
//! and run on the vector's state, with the page after the vector's memory
//! made inaccessible as it is natively. The general-purpose registers, the
//! status flags, MXCSR, the XMM registers and their upper halves, the
//! memory, the next address and whether the instruction faulted must equal
//! the native run's. This checks the masked loads and stores
//! (`x86.load_if`, `x86.store_if`) as compiled C. Skipped with a note when
//! clang is not on `PATH`.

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
#include <setjmp.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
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

static sigjmp_buf jb;
static void on_segv(int s) { (void)s; siglongjmp(jb, 1); }
#define WIN 0x10000FC0u

int main(void)
{
    /* The page after the window is no access, as natively. With host pages over 4 KiB (16 KiB on Apple silicon) the
     * guest space starts where guest 0x10001000 is a host page boundary, and the window's accesses reach no further
     * than that one host page. */
    size_t hp = (size_t)sysconf(_SC_PAGESIZE);
    uint8_t *raw = mmap(NULL, ((size_t)1 << 32) + hp, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    static rl_ctx ctx;
    if (raw == MAP_FAILED)
        return 2;
    uint8_t *mem = raw + (hp - 0x10001000u % hp) % hp;
    if (mprotect(mem + 0x10001000u, hp, PROT_NONE) != 0)
        return 4;
    signal(SIGSEGV, on_segv);
    signal(SIGBUS, on_segv); /* macOS raises SIGBUS for a no-access page */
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
        c->fsw = (uint16_t)fsw;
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
        list(c->ymmh, 8);
        static char hx[4096];
        if (scanf("%4095s", hx) != 1)
            return 3;
        int n = (int)strlen(hx) / 2;
        for (int i = 0; i < n; i++) {
            unsigned b;
            sscanf(hx + 2 * i, "%2x", &b);
            mem[WIN + i] = (uint8_t)b;
        }
        next_pc = 0;
        guard_code = 0;
        static volatile uint64_t r;
        if (sigsetjmp(jb, 1)) {
            printf("segv\n");
            signal(SIGSEGV, on_segv);
            signal(SIGBUS, on_segv);
            continue;
        }
        r = cases[k](c, mem);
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
        for (unsigned i = 0; i < 8; i++) {
            put128(c->ymmh[i]);
            putchar(i < 7 ? ',' : ' ');
        }
        for (int i = 0; i < n; i++)
            printf("%02x", mem[WIN + i]);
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
/// fields and whether it faulted natively.
struct Vector {
    case: usize,
    class: String,
    line: String,
    want: Vec<String>,
    segv: bool,
}

/// The C sources of the runtime the floating-point intrinsics call
/// (`fp.c` includes the vendored SoftFloat).
fn runtime_sources(rt: &Path) -> Vec<PathBuf> {
    vec![rt.join("cpus/x86/fp.c")]
}

#[test]
fn emitted_avx_c_matches_the_native_cpu() {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("..");
    let kat = root.join("cpus/x86/tests/kat-avx");
    let fe = X86;
    let mut cases: Vec<(u64, Vec<u8>, Block)> = Vec::new();
    let mut by_code: BTreeMap<Vec<u8>, usize> = BTreeMap::new();
    let mut vectors = Vec::new();
    let mut names: Vec<_> = std::fs::read_dir(&kat)
        .expect("kat-avx dir")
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
            let segv = o[9] == "b";
            if o[9] != "0" && !segv {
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
            if want[20] == "=" {
                want[20] = i[17].to_string();
            }
            for (k, from) in [(17, 14), (18, 15), (19, 16)] {
                if want[k] == "=" {
                    want[k] = i[from].to_string();
                }
            }
            vectors.push(Vector {
                case,
                class: class.clone(),
                line: format!("{case} {}\n", i[1..18].join(" ")),
                want,
                segv,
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
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("emit-x86-avx");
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
    let mut a = objs;
    a.extend(["-o".into(), exe.display().to_string()]);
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
        let (pc, _, b) = &cases[v.case];
        let mut errs = Vec::new();
        if (*l == "segv") != v.segv {
            errs.push(if v.segv { "no fault" } else { "fault" }.to_string());
        } else if !v.segv {
            let w: Vec<&str> = l.split(' ').collect();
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
            if num(w[13]) != num(&v.want[13]) {
                errs.push("mxcsr".into());
            }
            for (k, name) in [(18, "xmm"), (19, "ymmh")] {
                let g: Vec<u128> = w[k].split(',').map(num).collect();
                let n: Vec<u128> = v.want[k].split(',').map(num).collect();
                if g != n {
                    errs.push(name.into());
                }
            }
            if w[20] != v.want[20] {
                errs.push("mem".into());
            }
        }
        let e = ran.entry(v.class.clone()).or_default();
        e.0 += 1;
        if !errs.is_empty() {
            e.1 += 1;
            let code: String = cases[v.case].1.iter().map(|x| format!("{x:02x}")).collect();
            *kinds
                .entry(format!("{} {code} [{}]", v.class, errs.join(",")))
                .or_default() += 1;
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
}
