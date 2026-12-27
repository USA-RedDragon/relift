#![cfg(target_family = "unix")]

use std::collections::BTreeMap;
use std::fs;
use std::path::Path;
use std::process::Command;

use relift_emit::{Function, Insn, Options, emit};
use relift_guest::Frontend;
use relift_orbis::{Program, frontend};
use relift_orbis_formats::synth::{Spec, build};

const CODE: &[(u64, &[u8])] = &[
    (0, &[0x48, 0x89, 0xd3]),
    (3, &[0x48, 0x83, 0xf9, 0x00]),
    (7, &[0x48, 0x01, 0x1f]),
    (10, &[0x48, 0x01, 0x1e]),
    (13, &[0x48, 0x11, 0x5d, 0x00]),
    (17, &[0xff, 0xe0]),
];

const HARNESS: &str = r#"
#include <assert.h>
#include <stdlib.h>
#include <sys/mman.h>
#if defined(__linux__) && defined(__x86_64__)
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <relift/x64/abi.h>

extern const rl_unit rl_unit_module;
RL_LIFTED(retry_200);
#define ENTRY UINT64_C(0x200)
#define FIRST (ENTRY + 7)
#define SECOND (ENTRY + 10)
#define STACK (ENTRY + 13)
#define TARGET UINT64_C(0x240)
#define DONE UINT64_C(0x246)
#define A UINT64_C(0x1000)
#define B UINT64_C(0x2000)
#define C UINT64_C(0x3000)
#define BAD_A UINT64_C(0x0000800000001000)
#define BAD_B UINT64_C(0x0000800000002000)
#define BAD_C UINT64_C(0xffff7fffffff3000)

static unsigned traps, arrivals;
static int return_ok;
static uint64_t want_pc, want_address;
static unsigned want_vector, want_flags;

static unsigned flags(const rl_ctx *c)
{
    return c->cf | c->pf << 2 | c->af << 4 | c->zf << 6 | c->sf << 7 | c->of << 11;
}

static void stores(uint8_t *mem, uint64_t a, uint64_t b, uint64_t d, unsigned dirty)
{
    uint8_t *marks = mem - RL_DIRTY_OFF;
    assert(rl_ld64(mem, A) == a);
    assert(rl_ld64(mem, B) == b);
    assert(rl_ld64(mem, C) == d);
    assert(marks[A >> RL_DIRTY_SHIFT] == (dirty & 1));
    assert(marks[B >> RL_DIRTY_SHIFT] == ((dirty >> 1) & 1));
    assert(marks[C >> RL_DIRTY_SHIFT] == ((dirty >> 2) & 1));
}

int rl_x64_guard_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc)
{
    assert(++traps == 1);
    assert(pc == want_pc);
    assert(code == RL_X64_FAULT_BASE + want_vector);
    assert(c->r[3] == 1);
    assert(c->r[pc == FIRST ? 7 : pc == SECOND ? 6 : 5] == want_address);
    assert(flags(c) == want_flags);
    assert(arrivals == 0);
    if (pc == FIRST)
        stores(mem, UINT64_MAX, 1, 7, 0);
    else if (pc == SECOND)
        stores(mem, 0, 1, 7, 1);
    else
        stores(mem, 0, 2, 7, 3);
    c->pc = pc;
    if (return_ok) {
        assert(pc == SECOND);
        c->r[3] = 9;
        c->r[5] = C;
        c->cf = 1;
        return RL_OK;
    }
    c->pend.kind = RL_PEND_EXIT_PROCESS;
    c->pend.pc = pc;
    c->pend.code = code;
    return RL_PENDING;
}

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem) { (void)c; (void)mem; abort(); }
uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem) { return rl_dispatch_miss(c, mem); }
void rl_preempt(rl_ctx *c) { (void)c; abort(); }
_Noreturn void rl_bad_resume(rl_ctx *c, uint8_t *mem, uint64_t pc) { (void)c; (void)mem; (void)pc; abort(); }

static uint64_t arrived(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    assert(c->pc == TARGET);
    assert(c->pend.kind == RL_PEND_NONE);
    ++arrivals;
    return DONE;
}

static uint64_t dispatch(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    rl_fn f = rl_jump_find(c, pc);
    assert(f);
    return f(c, mem);
}

static void run(uint8_t *mem, unsigned fault, int inline_resume)
{
    rl_fn table[TARGET - ENTRY + 1] = {0};
    for (unsigned i = 0; i < rl_unit_module.fn_count; ++i) {
        const rl_fn_entry *e = &rl_unit_module.fns[i];
        if (e->guest_addr >= ENTRY && e->guest_addr < TARGET)
            table[e->guest_addr - ENTRY] = e->fn;
    }
    table[SECOND - ENTRY] = retry_200;
    table[TARGET - ENTRY] = arrived;
    rl_ctx c = {0};
    c.disp_lo = ENTRY;
    c.disp_count = sizeof table / sizeof table[0];
    c.disp_table = table;
    c.time.budget = INT64_MAX;
    c.r[0] = TARGET;
    c.r[1] = c.r[2] = 1;
    c.r[3] = 42;
    c.r[7] = fault == 1 ? BAD_A : A;
    c.r[6] = fault == 1 || fault == 2 ? BAD_B : B;
    c.r[5] = fault != 0 ? BAD_C : C;
    return_ok = inline_resume;
    traps = arrivals = 0;
    rl_st64(mem, A, UINT64_MAX);
    rl_st64(mem, B, 1);
    rl_st64(mem, C, 7);
    memset(mem - RL_DIRTY_OFF, 0, 4);
    want_pc = fault == 1 ? FIRST : fault == 2 ? SECOND : STACK;
    want_address = fault == 1 ? BAD_A : fault == 2 ? BAD_B : BAD_C;
    want_vector = fault == 3 ? 12 : 13;
    want_flags = fault == 2 ? 0x55 : 0;

    uint64_t result = dispatch(&c, mem, ENTRY);
    assert(traps == (fault != 0));
    if (fault && !inline_resume) {
        assert(result == RL_PENDING);
        assert(c.pc == want_pc);
        assert(c.pend.kind == RL_PEND_EXIT_PROCESS);
        assert(c.pend.pc == want_pc);
        assert(c.pend.code == RL_X64_FAULT_BASE + want_vector);
        assert(arrivals == 0);
        if (fault != 2)
            return;
        c.pend = (rl_pending){0};
        c.r[6] = B;
        c.r[5] = C;
        result = dispatch(&c, mem, c.pc);
        assert(traps == 1);
    }
    assert(result == DONE && arrivals == 1);
    assert(c.r[3] == (inline_resume ? 9 : 1));
    assert(flags(&c) == (inline_resume ? 0x14 : 0));
    if (inline_resume)
        stores(mem, 0, 1, 17, 5);
    else
        stores(mem, 0, 2, 8, 7);
}

#if defined(__linux__) && defined(__x86_64__)
static uint8_t *fault_addr;

static void store_fault(int sig, siginfo_t *info, void *context)
{
    (void)context;
    _Exit(sig == SIGSEGV && info->si_code == SEGV_ACCERR && info->si_addr == fault_addr ? 31 : 32);
}

static void crossing_store(uint8_t *mem, int protect)
{
    const uint64_t crossing = C - 4;
    const uint64_t last = A + 16;
    rl_fn table[TARGET - ENTRY + 1] = {0};
    for (unsigned i = 0; i < rl_unit_module.fn_count; ++i) {
        const rl_fn_entry *e = &rl_unit_module.fns[i];
        if (e->guest_addr == ENTRY) table[0] = e->fn;
    }
    table[TARGET - ENTRY] = arrived;
    rl_ctx c = {0};
    c.disp_lo = ENTRY;
    c.disp_count = sizeof table / sizeof table[0];
    c.disp_table = table;
    c.time.budget = INT64_MAX;
    c.r[0] = TARGET;
    c.r[1] = c.r[2] = 1;
    c.r[5] = last;
    c.r[6] = crossing;
    c.r[7] = A;
    traps = arrivals = 0;
    uint8_t *marks = mem - RL_DIRTY_OFF;
    memset(marks, 0, 4);
    rl_st64(mem, A, UINT64_MAX);
    rl_st64(mem, crossing, UINT64_C(0x01234567ffffffff));
    rl_st64(mem, last, 7);
    if (protect) {
        assert(sysconf(_SC_PAGESIZE) == RL_DIRTY_PAGE);
        pid_t child = fork();
        assert(child >= 0);
        if (!child) {
            struct sigaction action = {0};
            action.sa_sigaction = store_fault;
            action.sa_flags = SA_SIGINFO;
            assert(sigemptyset(&action.sa_mask) == 0);
            assert(sigaction(SIGSEGV, &action, NULL) == 0);
            fault_addr = mem + C;
            assert(mprotect(fault_addr, RL_DIRTY_PAGE, PROT_READ) == 0);
            dispatch(&c, mem, ENTRY);
            _Exit(33);
        }
        int status;
        assert(waitpid(child, &status, 0) == child);
        assert(WIFEXITED(status) && WEXITSTATUS(status) == 31);
        assert(rl_ld64(mem, crossing) == UINT64_C(0x01234567ffffffff));
        assert(rl_ld64(mem, last) == 7);
        assert(marks[B >> RL_DIRTY_SHIFT] == 0 && marks[C >> RL_DIRTY_SHIFT] == 0);
    } else {
        assert(dispatch(&c, mem, ENTRY) == DONE);
        assert(traps == 0 && arrivals == 1);
        assert(rl_ld64(mem, crossing) == UINT64_C(0x0123456800000000));
        assert(rl_ld64(mem, last) == 8);
        assert(flags(&c) == 0);
        assert(marks[B >> RL_DIRTY_SHIFT] == 1 && marks[C >> RL_DIRTY_SHIFT] == 1);
    }
    assert(rl_ld64(mem, A) == 0 && marks[A >> RL_DIRTY_SHIFT] == 1);
}
#endif

int main(void)
{
    void *area = mmap(NULL, RL_DIRTY_OFF + 4 * RL_DIRTY_PAGE, PROT_READ | PROT_WRITE,
                      MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    assert(area != MAP_FAILED);
    uint8_t *mem = (uint8_t *)area + RL_DIRTY_OFF;
    run(mem, 0, 0);
    run(mem, 1, 0);
    run(mem, 2, 0);
    run(mem, 3, 0);
    run(mem, 2, 1);
#if defined(__linux__) && defined(__x86_64__)
    crossing_store(mem, 0);
    crossing_store(mem, 1);
#endif
    return 0;
}
"#;

fn run(command: &mut Command) {
    let output = command.output().expect("start C tool or harness");
    assert!(
        output.status.success(),
        "{command:?}: {}\n{}\n{}",
        output.status,
        String::from_utf8_lossy(&output.stdout),
        String::from_utf8_lossy(&output.stderr)
    );
}

#[test]
fn indexed_guards_preserve_fault_and_resume_state() {
    exercise("indexed-guards", Options::default(), false);
}

#[test]
fn indexed_guard_resume_crosses_translation_units() {
    exercise(
        "indexed-guards-split",
        Options {
            piece_bytes: 1,
            shard_bytes: 1,
            ..Options::default()
        },
        true,
    );
}

fn exercise(name: &str, sizes: Options, split: bool) {
    let program = Program::parse(&build(&Spec::default())).expect("parse fixture profile");
    let fe = frontend(&program, false);
    let blocks: Vec<_> = [0x100, 0x200]
        .into_iter()
        .map(|entry| {
            CODE.iter()
                .map(|&(offset, bytes)| fe.lift(bytes, entry + offset).expect("lift fixture"))
                .collect::<Vec<_>>()
        })
        .collect();
    let functions: Vec<_> = blocks
        .iter()
        .map(|blocks| {
            let entry = blocks[0].pc;
            Function {
                entry,
                name: format!("fixture_{entry:x}"),
                guest_name: None,
                span: 19,
                insts: blocks
                    .iter()
                    .map(|block| (block.pc, Insn::Lifted { block, raw: 0 }))
                    .collect(),
                tables: BTreeMap::new(),
                pads: Default::default(),
                guesses: BTreeMap::new(),
                entries: BTreeMap::from([(entry + 10, format!("retry_{entry:x}"))]),
            }
        })
        .collect();
    let output = emit(
        &fe,
        &functions,
        &[],
        &Options {
            indexed_guards: true,
            write_marks: true,
            ..sizes
        },
    );
    assert_eq!(output.undefined, 0);
    let shards: Vec<_> = output
        .files
        .iter()
        .filter(|f| f.name.starts_with("shard") && f.name.ends_with(".c"))
        .collect();
    if split {
        let guarded_piece = |pc| {
            shards.iter().position(|f| {
                f.text.contains(&format!("L_{pc:x}: {{")) && f.text.contains("rl_guard_sites =")
            })
        };
        assert_ne!(guarded_piece(0x20a).unwrap(), guarded_piece(0x20d).unwrap());
    } else {
        assert_eq!(shards.len(), 1);
        assert_eq!(shards[0].text.matches("rl_x64_guard_trap(").count(), 1);
    }

    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join(name);
    fs::create_dir_all(&dir).expect("create scratch directory");
    relift_cache::write_if_changed(&dir.join("harness.c"), HARNESS.as_bytes())
        .expect("write harness");
    let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../runtime");
    let mut clang = relift_proc::command("clang");
    if cfg!(all(target_os = "linux", target_arch = "x86_64")) {
        clang.args([
            "-mcmodel=large",
            "-DRL_COLD_TEXT",
            "-fno-asynchronous-unwind-tables",
            "-fno-unwind-tables",
        ]);
    }
    clang
        .current_dir(&dir)
        .args(["-std=c11", "-D_GNU_SOURCE", "-O2", "-I"])
        .arg(rt.join("core/include"))
        .arg("-I")
        .arg(rt.join("cpus/x64/include"))
        .arg("harness.c");
    for f in output.files {
        relift_cache::write_if_changed(&dir.join(&f.name), f.text.as_bytes())
            .expect("write emitted C");
        if f.name.ends_with(".c") {
            clang.arg(f.name);
        }
    }
    run(clang.args(["-o", "harness"]));
    run(relift_proc::command(dir.join("harness")).current_dir(dir));
}
