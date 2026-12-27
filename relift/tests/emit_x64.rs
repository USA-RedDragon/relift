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
    let out = emit(
        fe,
        &fns,
        &[],
        &Options {
            indexed_guards: true,
            ..Options::default()
        },
    );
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

#[test]
fn aes_emitted_c_matches_native_vectors() {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let fe = X64::zen2();
    let mut cases = Vec::new();
    for (map, opcode) in [
        (2, 0xdb),
        (2, 0xdc),
        (2, 0xdd),
        (2, 0xde),
        (2, 0xdf),
        (3, 0xdf),
    ] {
        for vex in [false, true] {
            for rm in [0xc2, 0x02] {
                let mut code = if vex {
                    vec![
                        0xc4,
                        0xe0 | map,
                        if map == 3 || opcode == 0xdb {
                            0x79
                        } else {
                            0x71
                        },
                        opcode,
                        rm,
                    ]
                } else {
                    vec![0x66, 0x0f, if map == 2 { 0x38 } else { 0x3a }, opcode, rm]
                };
                if map == 3 {
                    code.push(0x1b);
                }
                let pc = CODE + cases.len() as u64 * 0x1000;
                let block = fe.lift(&code, pc).expect("AES instruction lifts");
                cases.push((pc, code, block));
            }
        }
    }
    let mut harness = String::from("static const uint64_t aes_vectors[][7] = {\n");
    for line in include_str!("../../cpus/x86/tests/aes-native-vectors.txt").lines() {
        let [op, a, b, result]: [&str; 4] = line
            .split_whitespace()
            .collect::<Vec<_>>()
            .try_into()
            .unwrap();
        write!(harness, "{{{op},").unwrap();
        for word in [a, b, result] {
            let (hi, lo) = word.split_at(16);
            write!(harness, "UINT64_C(0x{hi}),UINT64_C(0x{lo}),").unwrap();
        }
        harness.push_str("},\n");
    }
    harness.push_str("};\n");
    harness.push_str(include_str!("emit_x64_aes.c"));
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("emit-x64-aes");
    let exe = compile(&cc, &fe, &cases, &dir, &harness, true);
    let out = relift_proc::command(exe)
        .output()
        .expect("AES harness runs");
    assert!(
        out.status.success(),
        "AES harness {:?}: {}",
        out.status,
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(out.stdout, b"576 emitted C AES vectors\n");
}

struct ApproxVectors(Vec<[u32; 3]>);

impl relift_ir::interp::Intrinsics for ApproxVectors {
    fn call(
        &mut self,
        name: &'static str,
        args: &[u128],
    ) -> Result<u128, relift_ir::interp::Error> {
        let col = match name {
            "x86.zen2_rcp_f32" => 1,
            "x86.zen2_rsqrt_f32" => 2,
            _ => panic!("unexpected intrinsic {name}"),
        };
        assert_eq!(args.len(), 1);
        let input = u32::try_from(args[0]).unwrap();
        let row = self
            .0
            .iter()
            .find(|row| row[0] == input)
            .expect("capture word");
        Ok(u128::from(row[col]))
    }
}

fn approx_pack(words: &[u32]) -> u128 {
    words
        .iter()
        .enumerate()
        .fold(0, |lo, (i, &word)| lo | (u128::from(word) << (i * 32)))
}

#[test]
fn zen2_approx_emits_c_matching_captured_bits_and_ir() {
    use relift_cpu_x86::regs64 as regs;
    use relift_ir::interp::{FlatMemory, State, run};

    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let fe = X64::zen2();
    let vectors: Vec<[u32; 3]> = include_str!("../../cpus/x86/tests/zen2_approx_vectors.txt")
        .lines()
        .map(|line| {
            let row: Vec<_> = line
                .split_whitespace()
                .map(|s| u32::from_str_radix(s, 16).unwrap())
                .collect();
            row.try_into().unwrap()
        })
        .collect();
    assert_eq!(vectors.len(), 28);
    let mut harness = String::from("static const uint32_t vectors[][3] = {\n");
    for [a, b, c] in &vectors {
        writeln!(harness, "{{0x{a:08x}, 0x{b:08x}, 0x{c:08x}}},").unwrap();
    }
    harness.push_str("};\n");
    harness.push_str(include_str!("emit_x64_zen2_approx.c"));

    let mut cases = Vec::new();
    let mut output = String::new();
    let mut intrinsics = ApproxVectors(vectors);
    for (opcode, col) in [(0x52, 2), (0x53, 1)] {
        for rm in [0xc2, 0x02] {
            for (f, bytes) in [
                &[0x0f, opcode, rm][..],
                &[0xf3, 0x0f, opcode, rm],
                &[0xc5, 0xf8, opcode, rm],
                &[0xc5, 0xfc, opcode, rm],
                &[0xc5, 0xf2, opcode, rm],
                &[0xc5, 0xf6, opcode, rm],
            ]
            .into_iter()
            .enumerate()
            {
                let pc = CODE + cases.len() as u64 * 0x1000;
                let block = fe.lift(bytes, pc).expect("Zen 2 approximation template");
                let lanes = match f {
                    1 | 4 | 5 => 1,
                    3 => 8,
                    _ => 4,
                };
                for mode in 0..4 {
                    for i in 0..intrinsics.0.len() {
                        let mut st = State::new(regs::regs().len());
                        let sticky = if i % 2 == 0 { 0 } else { 0x3f };
                        let seed =
                            sticky | (mode * 0x2000) | ((mode & 1) << 6) | ((mode & 2) << 14);
                        st.regs[regs::MXCSR.index()] = seed;
                        let address = 4096 - lanes as u64 * 4;
                        st.regs[regs::gpr(2).index()] = u128::from(address);
                        for r in [regs::CF, regs::DF, regs::OF] {
                            st.regs[r.index()] = 1;
                        }
                        let old: [u32; 8] = std::array::from_fn(|j| 0x1122_3300 + j as u32);
                        let merge: [u32; 8] = std::array::from_fn(|j| 0x5566_7700 + j as u32);
                        let rows: [[u32; 3]; 8] =
                            std::array::from_fn(|j| intrinsics.0[(i + j) % intrinsics.0.len()]);
                        let data = rows.map(|row| row[0]);
                        let other = rows.map(|row| {
                            if row[col] == 0xff80_0000 {
                                0
                            } else {
                                0x8000_0000
                            }
                        });
                        let (register, memory) = if rm == 0xc2 {
                            (data, other)
                        } else {
                            (other, data)
                        };
                        for (reg, v) in [(0, old), (1, merge), (2, register)] {
                            st.regs[regs::xmm(reg).index()] = approx_pack(&v[..4]);
                            st.regs[regs::ymmh(reg).index()] = approx_pack(&v[4..]);
                        }
                        let mut expected = st.regs.clone();
                        let mut words = if f >= 4 { merge } else { old };
                        if f >= 2 {
                            words[4..].fill(0);
                        }
                        for j in 0..lanes {
                            words[j] = rows[j][col];
                        }
                        expected[regs::xmm(0).index()] = approx_pack(&words[..4]);
                        expected[regs::ymmh(0).index()] = approx_pack(&words[4..]);
                        let mut mem = FlatMemory {
                            base: address,
                            bytes: memory[..lanes]
                                .iter()
                                .flat_map(|x| x.to_le_bytes())
                                .collect(),
                        };
                        let step = run(&block, &mut st, &mut mem, &mut intrinsics)
                            .expect("exact-width read and no FP trap");
                        assert_eq!(step.flow, Flow::Jump);
                        assert_eq!(step.next, pc + bytes.len() as u64);
                        assert_eq!(st.regs, expected, "{bytes:02x?} mode {mode} vector {i}");
                        write!(output, "{:x}", step.next).unwrap();
                        for word in words {
                            write!(output, " {word:08x}").unwrap();
                        }
                        output.push('\n');
                    }
                }
                cases.push((pc, bytes.to_vec(), block));
            }
        }
    }
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("emit-x64-zen2-approx");
    let exe = compile(&cc, &fe, &cases, &dir, &harness, true);
    let actual = relift_proc::command(exe)
        .output()
        .expect("approximation harness runs");
    assert!(
        actual.status.success(),
        "harness {:?}: {}",
        actual.status,
        String::from_utf8_lossy(&actual.stderr)
    );
    let text = String::from_utf8(actual.stdout).unwrap();
    let (native, body) = text.split_once('\n').unwrap();
    assert!(matches!(
        native,
        "native-zen2-approx=0" | "native-zen2-approx=1"
    ));
    assert_eq!(body.lines().count(), cases.len() * 4 * intrinsics.0.len());
    for (got, expected) in body.lines().zip(output.lines()) {
        assert_eq!(got, expected);
    }
    eprintln!(
        "{native}; {} emitted C/IR Zen 2 capture vectors",
        body.lines().count()
    );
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

#[test]
fn zen2_f16c_c_matches_the_interpreter_and_hardware() {
    use relift_cpu_x86::lift::EIP;
    use relift_cpu_x86::regs64 as regs;
    use relift_ir::interp::{Error, FlatMemory, Intrinsics, State, run};
    use std::process::Stdio;

    struct Eip;
    impl Intrinsics for Eip {
        fn call(&mut self, name: &'static str, _: &[u128]) -> Result<u128, Error> {
            if name == EIP {
                Ok(0)
            } else {
                Err(Error::UnknownIntrinsic(name))
            }
        }
    }

    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let fe = X64::zen2();
    let imms = [0, 1, 2, 3, 4, 0xfd];
    let mut cases = Vec::new();
    let mut input = String::new();
    let mut expected = String::new();
    let values = [
        [
            0,
            0x8000_0000,
            0x3f80_0000,
            0x3f80_1000,
            0x3f80_3000,
            0xbf80_1000,
            0x7f80_0000,
            0xff80_0000,
        ],
        [
            1,
            0x8000_0001,
            0x007f_ffff,
            0x0080_0000,
            0x32ff_ffff,
            0x3300_0000,
            0x3300_0001,
            0x3380_0000,
        ],
        [
            0x387f_dfff,
            0x387f_e000,
            0x387f_e001,
            0x387f_efff,
            0x387f_f000,
            0x387f_ffff,
            0xb87f_e001,
            0xb87f_f000,
        ],
        [
            0x477f_e000,
            0x477f_e001,
            0x477f_efff,
            0x477f_f000,
            0x4780_0000,
            0xc77f_e001,
            0xc77f_f000,
            0xc780_0000,
        ],
        [
            0x7f80_0001,
            0x7fbf_ffff,
            0x7fc0_0000,
            0x7fff_ffff,
            0xff80_0001,
            0xffbf_ffff,
            0xffc0_0001,
            0xffff_ffff,
        ],
    ];
    let mut rows = values.to_vec();
    for (i, value) in values.into_iter().flatten().enumerate() {
        let mut row = [0; 8];
        row[i % 4] = value;
        rows.push(row);
        let mut row = [0; 8];
        row[4 + i % 4] = value;
        rows.push(row);
    }
    for mode in 0..4u8 {
        for imm in imms {
            let code = vec![
                0xc4,
                0xe3,
                0x79 | (mode & 1) << 2,
                0x1d,
                if mode & 2 == 0 { 0xc1 } else { 0 },
                imm,
            ];
            let id = cases.len();
            let pc = CODE + id as u64 * 0x1000;
            let block = fe.lift(&code, pc).expect("Zen 2 VCVTPS2PH");
            if mode & 2 != 0 {
                let mut st = State::new(regs::regs().len());
                st.regs[regs::gpr(0).index()] = 3;
                st.regs[regs::MXCSR.index()] = 0x1f84;
                st.regs[regs::xmm(0).index()] = 0x7f80_0001;
                let initial = vec![0xa5; if mode & 1 == 0 { 10 } else { 18 }];
                let mut mem = FlatMemory {
                    base: 0,
                    bytes: initial.clone(),
                };
                assert!(matches!(
                    run(&block, &mut st, &mut mem, &mut Eip),
                    Err(Error::Fault(_))
                ));
                assert_eq!(st.regs[regs::MXCSR.index()], 0x1f84);
                assert_eq!(mem.bytes, initial);
            }
            for rc in 0..4u32 {
                for daz_ftz in [0, 0x40, 0x8000, 0x8040] {
                    for (row_idx, &row) in rows.iter().enumerate() {
                        let sticky = if row_idx < values.len() { 4 } else { 0 };
                        let mx = 0x1f80 | (rc << 13) | daz_ftz | sticky;
                        let mut st = State::new(regs::regs().len());
                        st.regs[regs::gpr(0).index()] = 3;
                        st.regs[regs::MXCSR.index()] = u128::from(mx);
                        let pack = |lanes: &[u32]| {
                            lanes
                                .iter()
                                .enumerate()
                                .fold(0u128, |a, (i, &v)| a | (u128::from(v) << (32 * i)))
                        };
                        st.regs[regs::xmm(0).index()] = pack(&row[..4]);
                        st.regs[regs::ymmh(0).index()] = pack(&row[4..]);
                        st.regs[regs::xmm(1).index()] = u128::MAX;
                        st.regs[regs::ymmh(1).index()] = u128::MAX;
                        let mut mem = FlatMemory {
                            base: 0,
                            bytes: vec![0xa5; 32],
                        };
                        let out =
                            run(&block, &mut st, &mut mem, &mut Eip).expect("interpret VCVTPS2PH");
                        assert_eq!(out.next, pc + code.len() as u64);
                        assert_eq!(out.flow, Flow::Jump);
                        write!(input, "{id} {mode} {imm:x} {mx:x}").unwrap();
                        for lane in row {
                            write!(input, " {lane:x}").unwrap();
                        }
                        input.push('\n');
                        write!(expected, "{:x} ", st.regs[regs::MXCSR.index()]).unwrap();
                        for n in [regs::xmm(1), regs::ymmh(1)] {
                            for byte in st.regs[n.index()].to_le_bytes() {
                                write!(expected, "{byte:02x}").unwrap();
                            }
                        }
                        expected.push(' ');
                        for byte in mem.bytes {
                            write!(expected, "{byte:02x}").unwrap();
                        }
                        expected.push('\n');
                    }
                }
            }
            cases.push((pc, code, block));
        }
    }
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("emit-x64-f16c");
    let exe = compile(
        &cc,
        &fe,
        &cases,
        &dir,
        include_str!("emit_x64_f16c.c"),
        false,
    );
    let mut child = relift_proc::command(exe)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("F16C harness runs");
    let mut stdin = child.stdin.take().unwrap();
    let writer = std::thread::spawn(move || {
        use std::io::Write as _;
        stdin.write_all(input.as_bytes())
    });
    let out = child.wait_with_output().unwrap();
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    writer.join().unwrap().unwrap();
    let out = String::from_utf8(out.stdout).unwrap();
    let (header, records) = out.split_once('\n').unwrap();
    assert!(matches!(header, "native-f16c=0" | "native-f16c=1"));
    let count = expected.lines().count();
    assert_eq!(records.lines().count(), count);
    for (i, (got, want)) in records.lines().zip(expected.lines()).enumerate() {
        assert_eq!(got, want, "emitted C versus IR: vector {i}");
    }
    eprintln!("{header}; {count} vectors");
}

#[test]
fn zen2_vptest_c_matches_the_interpreter_and_hardware() {
    use relift_cpu_x86::regs64 as regs;
    use relift_ir::interp::{FlatMemory, NoIntrinsics, State, run};
    use std::io::Write as _;
    use std::process::Stdio;

    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let fe = X64::zen2();
    let mut cases = Vec::new();
    let mut input = String::new();
    let mut expected = String::new();
    let flags = [regs::CF, regs::PF, regs::AF, regs::ZF, regs::SF, regs::OF];
    for (id, (vex, modrm)) in [(0x79, 0xc1), (0x79, 0), (0x7d, 0xc1), (0x7d, 0)]
        .into_iter()
        .enumerate()
    {
        let code = vec![0xc4, 0xe2, vex, 0x17, modrm];
        let pc = CODE + id as u64 * 0x1000;
        let block = fe.lift(&code, pc).expect("Zen 2 VPTEST");
        for a in 0..4u128 {
            for b in 0..4u128 {
                let (al, ah, bl, bh) = (a & 1, a >> 1, b & 1, b >> 1);
                let mut st = State::new(regs::regs().len());
                for flag in flags {
                    st.regs[flag.index()] = 1;
                }
                let vectors = [regs::xmm(0), regs::ymmh(0), regs::xmm(1), regs::ymmh(1)];
                let memory = modrm == 0;
                let poison = u128::from(memory);
                for (reg, value) in vectors.into_iter().zip([al, ah, bl ^ poison, bh ^ poison]) {
                    st.regs[reg.index()] = value;
                }
                st.regs[regs::MXCSR.index()] = 0x1fa5;
                st.regs[regs::gpr(0).index()] = 16;
                let before = st.regs.clone();
                let mut data = vec![0; 48];
                data[0] = (bl ^ 1) as u8;
                data[16] = bl as u8;
                data[32] = bh as u8;
                let mut mem = FlatMemory {
                    base: 0,
                    bytes: data.clone(),
                };
                let step =
                    run(&block, &mut st, &mut mem, &mut NoIntrinsics).expect("interpret VPTEST");
                assert_eq!(step.flow, Flow::Jump);
                assert_eq!(step.next, pc + code.len() as u64);
                assert_eq!(mem.bytes, data);
                for (index, val) in before.into_iter().enumerate() {
                    if !flags.iter().any(|f| f.index() == index) {
                        assert_eq!(st.regs[index], val, "case {id}, register {index}");
                    }
                }
                let m = if vex == 0x79 { 1 } else { 3 };
                let cf = (b & m & !a == 0) as u8;
                let zf = (b & m & a == 0) as u8;
                for (reg, want) in flags.into_iter().zip([cf, 0, 0, zf, 0, 0]) {
                    assert_eq!(st.regs[reg.index()], u128::from(want));
                }
                writeln!(input, "{id} {al:x} {ah:x} {bl:x} {bh:x}").unwrap();
                writeln!(expected, "{:x} {:x}", cf | zf << 6, step.next).unwrap();
            }
        }
        cases.push((pc, code, block));
    }
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("emit-x64-vptest");
    let exe = compile(
        &cc,
        &fe,
        &cases,
        &dir,
        include_str!("emit_x64_vptest.c"),
        false,
    );
    let mut child = relift_proc::command(exe)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("VPTEST harness runs");
    child
        .stdin
        .take()
        .unwrap()
        .write_all(input.as_bytes())
        .unwrap();
    let out = child.wait_with_output().unwrap();
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let stdout = String::from_utf8(out.stdout).unwrap();
    let (header, records) = stdout.split_once('\n').unwrap();
    assert!(matches!(header, "native-avx=0" | "native-avx=1"));
    assert_eq!(records, expected);
    eprintln!("{header}; {} vectors", expected.lines().count());
}

#[test]
fn xlat_c_matches_the_interpreter_and_hardware() {
    use relift_cpu_x86::regs64 as regs;
    use relift_ir::interp::{FlatMemory, NoIntrinsics, State, run};

    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let fe = X64::zen2();
    let mut cases = Vec::new();
    let mut expected = String::new();
    for (id, (bytes, address)) in [
        (&[0xd7][..], 0x191),
        (&[0x67, 0xd7][..], 0x71),
        (&[0x64, 0xd7][..], 0x2191),
        (&[0x65, 0xd7][..], 0x4191),
        (&[0x64, 0x67, 0xd7][..], 0x2071),
        (&[0x65, 0x67, 0xd7][..], 0x4071),
    ]
    .into_iter()
    .enumerate()
    {
        let pc = CODE + id as u64 * 0x1000;
        let block = fe.lift(bytes, pc).expect("XLATB template");
        let mut st = State::new(regs::regs().len());
        st.regs[regs::gpr(0).index()] = 0x1234_5678_9abc_de81;
        st.regs[regs::gpr(3).index()] = if id == 1 || id >= 4 {
            0xaaaa_bbbb_ffff_fff0
        } else {
            0x110
        };
        st.regs[regs::FS_BASE.index()] = 0x2000;
        st.regs[regs::GS_BASE.index()] = 0x4000;
        let flags = [
            regs::CF,
            regs::PF,
            regs::AF,
            regs::ZF,
            regs::SF,
            regs::DF,
            regs::OF,
        ];
        for f in flags {
            st.regs[f.index()] = 1;
        }
        let mut mem = FlatMemory {
            base: address,
            bytes: vec![0x2a],
        };
        let step = run(&block, &mut st, &mut mem, &mut NoIntrinsics).expect("interpret XLATB");
        assert_eq!(step.flow, Flow::Jump);
        let bits = flags
            .into_iter()
            .zip([0, 2, 4, 6, 7, 10, 11])
            .fold(0, |a, (f, n)| a | st.regs[f.index()] << n);
        writeln!(
            expected,
            "{:x} {bits:x} {:x}",
            st.regs[regs::gpr(0).index()],
            step.next
        )
        .unwrap();
        cases.push((pc, bytes.to_vec(), block));
    }
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("emit-x64-xlat");
    let exe = compile(
        &cc,
        &fe,
        &cases,
        &dir,
        include_str!("emit_x64_xlat.c"),
        false,
    );
    let output = relift_proc::command(exe)
        .output()
        .expect("XLATB harness runs");
    assert!(
        output.status.success(),
        "XLATB harness {:?}: {}",
        output.status,
        String::from_utf8_lossy(&output.stderr)
    );
    let stdout = String::from_utf8(output.stdout).unwrap();
    let (header, records) = stdout.split_once('\n').unwrap();
    assert!(matches!(header, "native-xlat=0" | "native-xlat=1"));
    assert_eq!(records, expected);
    eprintln!("{header}; 6 addressing cases and fault state");
}
