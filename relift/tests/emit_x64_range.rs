//! The range cut (`relift_emit` module `ranges`) keeps x86-64 faults
//! exact. The function at `CODE` is
//!
//! ```text
//! nop; pop rax; mov [rsp], rdx; pop rbx; pop rcx; ret
//! ```
//!
//! and its run from `pop rax` on has five stack accesses of one base, rsp.
//! Emitted with a cold copy (`Options::cold_unit`), they become one range
//! test at `pop rax`. With rsp at 0x7fff_ffff_fff0, `pop rcx` reads the
//! non-canonical 0x8000_0000_0000 and must fault #SS(0) there. The hot
//! function's range test fails at the run's start, before any of the run
//! has an effect, and leaves through dispatch at `pop rax`. The same blocks
//! emitted with every guard (as the cold copy is) then run from there and
//! fault at `pop rcx`, with `pop rax`, the store and `pop rbx` done. With rsp
//! far from the edge the hot function runs the whole run itself. Skipped
//! with a note when clang is not on `PATH`.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use relift_cpu_x86::X64;
use relift_emit::{Function, Insn, Options, emit};
use relift_guest::Frontend;
use relift_ir::Block;

const CODE: u64 = 0x2000_0000;

const BYTES: &[u8] = &[0x90, 0x58, 0x48, 0x89, 0x14, 0x24, 0x5B, 0x59, 0xC3];

const HARNESS: &str = r#"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <relift/x64/abi.h>

RL_LIFTED(F_hot);
RL_LIFTED(F_all);

static uint64_t jumped, trap_pc, trap_code;

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem) { (void)mem; jumped = c->pc; return c->pc; }
uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem) { return rl_dispatch_miss(c, mem); }
int rl_x64_trap(rl_ctx *c, uint8_t *mem, uint32_t code) { (void)mem; (void)code; c->pend.kind = RL_PEND_EXIT_PROCESS; return RL_PENDING; }
int rl_x64_guard_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc) { (void)mem; trap_pc = pc; trap_code = code; c->pend.kind = RL_PEND_EXIT_PROCESS; return RL_PENDING; }
int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn) { (void)mem; (void)pc; (void)insn; c->pend.kind = RL_PEND_EXIT_PROCESS; return RL_PENDING; }
uint64_t rl_x64_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc) { (void)c; (void)pc; return to; }
uint64_t rl_x64_load_seg(rl_ctx *c, unsigned seg, uint16_t sel) { (void)c; (void)seg; (void)sel; return 0; }
uint64_t rl_x64_str(uint8_t *mem, uint32_t spec, uint64_t rsi, uint64_t rdi, uint64_t rcx, uint64_t rax, uint64_t df) { (void)mem; (void)spec; (void)rsi; (void)rdi; (void)rcx; (void)rax; (void)df; abort(); }
uint64_t rl_x64_strv(uint8_t *mem, uint32_t spec, uint64_t rsi, uint64_t rdi, uint64_t n, uint64_t rax, uint64_t df) { (void)mem; (void)spec; (void)rsi; (void)rdi; (void)n; (void)rax; (void)df; abort(); }
void rl_preempt(rl_ctx *c) { c->time.budget = INT64_MAX; }
_Noreturn void rl_bad_resume(rl_ctx *c, uint8_t *mem, uint64_t fn) { (void)c; (void)mem; (void)fn; abort(); }

#define LO 0x7fffffffe000ull

static void show(const char *what, rl_ctx *c, uint8_t *mem, uint64_t r)
{
    printf("%s jumped=%llx trap_pc=%llx trap_code=%llx r=%llx rax=%llx rbx=%llx rcx=%llx rsp=%llx slot=%llx\n", what,
           (unsigned long long)jumped, (unsigned long long)trap_pc, (unsigned long long)trap_code,
           (unsigned long long)r, (unsigned long long)c->r[0], (unsigned long long)c->r[3],
           (unsigned long long)c->r[1], (unsigned long long)c->r[4],
           (unsigned long long)*(uint64_t *)(void *)(mem + 0x7ffffffffff8ull));
}

static void setup(rl_ctx *c, uint8_t *mem, uint64_t rsp)
{
    memset(c, 0, sizeof *c);
    c->time.budget = INT64_MAX;
    c->r[0] = 0xa0; c->r[1] = 0xc1; c->r[2] = 0xd2; c->r[3] = 0xb3; c->r[4] = rsp;
    for (uint64_t a = LO; a < LO + 0x2000; a += 8)
        *(uint64_t *)(void *)(mem + a) = 0x1111000000000000ull | a;
    jumped = trap_pc = trap_code = 0;
}

int main(void)
{
    uint8_t *page = mmap(NULL, 0x2000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED)
        return 2;
    uint8_t *mem = (uint8_t *)((uintptr_t)page - (uintptr_t)LO);
    static rl_ctx ctx;
    rl_ctx *c = &ctx;
    setup(c, mem, 0x7ffffffffff0ull);
    uint64_t r = F_hot(c, mem);
    show("edge-hot", c, mem, r);
    jumped = 0;
    c->pend.kind = RL_PEND_NONE;
    r = F_all(c, mem);
    show("edge-cold", c, mem, r);
    setup(c, mem, LO);
    r = F_hot(c, mem);
    show("far-hot", c, mem, r);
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

/// The instructions of `BYTES` from `from` on, lifted at their addresses.
fn lift() -> Vec<(u64, u64, Block)> {
    let fe = X64;
    let mut out = Vec::new();
    let mut off = 0usize;
    while off < BYTES.len() {
        let pc = CODE + off as u64;
        let b = fe.lift(&BYTES[off..], pc).expect("lifts");
        let n = b.len as usize;
        let mut raw = [0u8; 8];
        raw[..n.min(8)].copy_from_slice(&BYTES[off..off + n.min(8)]);
        out.push((pc, u64::from_be_bytes(raw), b));
        off += n;
    }
    out
}

fn function<'a>(name: &str, blocks: &'a [(u64, u64, Block)]) -> Function<'a> {
    Function {
        entry: blocks[0].0,
        name: name.into(),
        guest_name: None,
        span: blocks.iter().map(|(_, _, b)| u64::from(b.len)).sum(),
        insts: blocks
            .iter()
            .map(|(pc, raw, b)| {
                (
                    *pc,
                    Insn::Lifted {
                        block: b,
                        raw: *raw,
                    },
                )
            })
            .collect(),
        tables: BTreeMap::new(),
        pads: Default::default(),
        guesses: Default::default(),
        entries: Default::default(),
    }
}

fn field(line: &str, name: &str) -> u64 {
    let w = line
        .split(' ')
        .find_map(|w| w.strip_prefix(&format!("{name}=")))
        .unwrap_or_else(|| panic!("{name} in {line}"));
    u64::from_str_radix(w, 16).expect("hex")
}

#[test]
fn a_range_test_that_fails_faults_at_the_exact_instruction() {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let blocks = lift();
    let pop_rax = blocks[1].0;
    let pop_rcx = blocks[4].0;
    let hot = emit(
        &X64,
        &[function("F_hot", &blocks)],
        &[],
        &Options {
            cold_unit: true,
            unit_symbol: "rl_unit_hot".into(),
            ..Options::default()
        },
    );
    let all = emit(
        &X64,
        &[function("F_all", &blocks[1..])],
        &[],
        &Options {
            unit_symbol: "rl_unit_all".into(),
            ..Options::default()
        },
    );
    let hot_c: String = hot.files.iter().map(|f| f.text.as_str()).collect();
    let all_c: String = all.files.iter().map(|f| f.text.as_str()).collect();
    let guards = |c: &str| c.matches("RL_UNLIKELY(").count();
    assert_eq!(
        hot_c
            .matches(&format!("RL_JUMP(UINT64_C({pop_rax:#x})"))
            .count(),
        1,
        "one range test leaving at pop rax:\n{hot_c}"
    );
    assert!(
        guards(&hot_c) < guards(&all_c),
        "the cut keeps fewer guards ({} hot, {} with all)",
        guards(&hot_c),
        guards(&all_c)
    );
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("..");
    let rt = root.join("runtime");
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("emit-x64-range");
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("scratch dir");
    let flags: Vec<String> = vec![
        "-std=c11".into(),
        "-O2".into(),
        "-w".into(),
        "-D_GNU_SOURCE".into(),
        format!("-I{}", rt.join("core/include").display()),
        format!("-I{}", rt.join("cpus/x64/include").display()),
    ];
    let mut sources = vec![(String::new(), "harness.c".to_string(), HARNESS.to_string())];
    for (tag, out) in [("hot", hot), ("all", all)] {
        std::fs::create_dir_all(dir.join(tag)).expect("unit dir");
        sources.extend(
            out.files
                .into_iter()
                .map(|f| (tag.to_string(), f.name, f.text)),
        );
    }
    let mut objs = Vec::new();
    for (tag, name, text) in &sources {
        let p = dir.join(tag).join(name);
        relift_cache::write_if_changed(&p, text.as_bytes()).expect("write source");
        if name.ends_with(".c") && !name.ends_with("unit.c") {
            let o = dir.join(format!("{tag}-{name}.o"));
            let mut a = flags.clone();
            a.extend([
                "-c".into(),
                p.display().to_string(),
                "-o".into(),
                o.display().to_string(),
            ]);
            clang(&cc, &a);
            objs.push(o.display().to_string());
        }
    }
    let exe = dir.join("harness");
    let mut a = objs;
    a.extend(["-o".into(), exe.display().to_string()]);
    clang(&cc, &a);
    let run = relift_proc::command(&exe)
        .output()
        .expect("the harness runs");
    assert!(run.status.success(), "harness {}", run.status);
    let got = String::from_utf8(run.stdout).expect("text");
    let line = |tag: &str| {
        got.lines()
            .find(|l| l.starts_with(tag))
            .unwrap_or_else(|| panic!("{tag} in {got}"))
            .to_string()
    };
    let edge = 0x7fff_ffff_fff0u64;
    let fill = |a: u64| 0x1111_0000_0000_0000 | a;
    let h = line("edge-hot");
    assert_eq!(field(&h, "jumped"), pop_rax, "{h}");
    assert_eq!(field(&h, "trap_pc"), 0, "{h}");
    assert_eq!(field(&h, "rsp"), edge, "nothing of the run ran: {h}");
    assert_eq!(field(&h, "rax"), 0xa0, "{h}");
    assert_eq!(field(&h, "slot"), fill(edge + 8), "{h}");
    let c = line("edge-cold");
    assert_eq!(field(&c, "trap_pc"), pop_rcx, "{c}");
    assert_eq!(field(&c, "trap_code"), 0x10c, "#SS: {c}");
    assert_eq!(field(&c, "rax"), fill(edge), "pop rax ran: {c}");
    assert_eq!(field(&c, "slot"), 0xd2, "the store ran: {c}");
    assert_eq!(field(&c, "rbx"), 0xd2, "pop rbx ran: {c}");
    assert_eq!(field(&c, "rcx"), 0xc1, "pop rcx did not: {c}");
    assert_eq!(field(&c, "rsp"), edge + 16, "{c}");
    let lo = 0x7fff_ffff_e000u64;
    let f = line("far-hot");
    assert_eq!(field(&f, "trap_pc"), 0, "{f}");
    assert_ne!(field(&f, "jumped"), pop_rax, "{f}");
    assert_eq!(field(&f, "rax"), fill(lo), "{f}");
    assert_eq!(field(&f, "rbx"), 0xd2, "{f}");
    assert_eq!(field(&f, "rcx"), fill(lo + 16), "{f}");
    assert_eq!(field(&f, "rsp"), lo + 32, "{f}");
}
