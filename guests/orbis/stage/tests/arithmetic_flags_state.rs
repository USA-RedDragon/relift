#![cfg(target_family = "unix")]

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::fs;
use std::path::Path;
use std::process::Command;

use relift_emit::{Function, Insn, Options, emit};
use relift_guest::Frontend;
use relift_orbis::{Program, frontend};
use relift_orbis_formats::synth::{Spec, build};

const HARNESS: &str = r#"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <relift/x64/abi.h>

extern const rl_unit rl_unit_stock, rl_unit_candidate;

#define DATA UINT64_C(0x1003)
#define SOURCE UINT64_C(0x2021)
#define BAD UINT64_C(0x0000800000001003)
#define TARGET UINT64_C(0xf000)
#define DONE UINT64_C(0xf001)
#define MEM_SIZE (3 * RL_DIRTY_PAGE)
#define GUEST_SIZE offsetof(rl_ctx, pend)

struct test_case {
    uint64_t entry, after_alu;
    unsigned bits, memory, subtract, carry, compare;
    const char *name;
};
#include "cases.h"

struct observation {
    rl_ctx ctx;
    uint64_t result, trap_pc;
    uint32_t trap_code;
    unsigned traps, arrivals;
    uint8_t at_trap[GUEST_SIZE];
};
static struct observation *observed;

int rl_x64_guard_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc)
{
    (void)mem;
    ++observed->traps;
    observed->trap_pc = pc;
    observed->trap_code = code;
    memcpy(observed->at_trap, c, GUEST_SIZE);
    c->pc = pc;
    c->pend = (rl_pending){ .pc = pc, .sp = RL_SP_NONE, .kind = RL_PEND_EXIT_PROCESS, .code = code };
    return RL_PENDING;
}

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem) { (void)c; (void)mem; abort(); }
uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem) { return rl_dispatch_miss(c, mem); }
void rl_preempt(rl_ctx *c) { (void)c; abort(); }
_Noreturn void rl_bad_resume(rl_ctx *c, uint8_t *mem, uint64_t pc) { (void)c; (void)mem; (void)pc; abort(); }

static uint64_t arrived(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    ++observed->arrivals;
    return DONE;
}

static rl_fn find(const rl_unit *unit, uint64_t pc)
{
    for (unsigned i = 0; i < unit->fn_count; ++i)
        if (unit->fns[i].guest_addr == pc) return unit->fns[i].fn;
    abort();
}

static void seed(rl_ctx *c, uint8_t *mem, const struct test_case *test,
                 uint64_t a, uint64_t b, unsigned cf, unsigned fault)
{
    memset(c, 0, sizeof *c);
    for (unsigned i = 0; i < 16; ++i) {
        c->r[i] = UINT64_C(0xdeadbeef01234567) ^ i;
        c->xmm[i] = ((rl_u128)c->r[i] << 64) | (i + 17);
        c->ymmh[i] = ((rl_u128)(i + 31) << 64) | c->r[i];
    }
    for (unsigned i = 0; i < 8; ++i) c->st[i] = ((rl_u128)i << 64) | c->r[i];
    for (unsigned i = 0; i < 6; ++i) c->seg[i] = (uint16_t)(3 + i * 8);
    c->fcw = RL_X64_FCW_DEFAULT;
    c->mxcsr = RL_X64_MXCSR_DEFAULT;
    c->fs_base = 0x1234;
    c->gs_base = 0x5678;
    c->cf = c->pf = (uint8_t)cf;
    c->af = (uint8_t)(cf ^ 1);
    c->of = c->df = c->ac = c->id = c->if_ = 1;
    c->r[1] = a;
    c->r[2] = b;
    c->r[6] = fault == 2 ? BAD : SOURCE;
    c->r[7] = fault == 1 ? BAD : DATA;
    c->r[11] = TARGET;
    c->pc = test->entry;
    c->time.budget = INT64_MAX;
    memset(mem, 0xa5, MEM_SIZE);
    memset(mem - RL_DIRTY_OFF, 0, 3);
    rl_st64(mem, DATA, a);
}

static void execute(struct observation *out, rl_fn fn, uint8_t *mem)
{
    static rl_fn table[] = { arrived };
    out->ctx.disp_lo = TARGET;
    out->ctx.disp_count = 1;
    out->ctx.disp_table = table;
    observed = out;
    out->result = fn(&out->ctx, mem);
}

static unsigned parity(uint64_t value)
{
    unsigned p = 1;
    for (unsigned bit = 0; bit < 8; ++bit) p ^= (value >> bit) & 1;
    return p;
}

static void check(const struct test_case *test, rl_fn stock, rl_fn candidate,
                  uint8_t *left, uint8_t *right, uint64_t a, uint64_t b,
                  unsigned cf, unsigned fault)
{
    struct observation x = {0}, y = {0};
    seed(&x.ctx, left, test, a, b, cf, fault);
    seed(&y.ctx, right, test, a, b, cf, fault);
    execute(&x, stock, left);
    execute(&y, candidate, right);

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "%s/%u mem=%u a=%016" PRIx64 " b=%016" PRIx64 \
                        " cf=%u fault=%u: %s\n", test->name, test->bits, test->memory, \
                        a, b, cf, fault, #cond); \
        exit(1); \
    } \
} while (0)
    CHECK(memcmp(&x.ctx, &y.ctx, GUEST_SIZE) == 0);
    CHECK(x.ctx.pend.pc == y.ctx.pend.pc && x.ctx.pend.sp == y.ctx.pend.sp);
    CHECK(x.ctx.pend.kind == y.ctx.pend.kind && x.ctx.pend.code == y.ctx.pend.code);
    CHECK(x.ctx.time.budget == y.ctx.time.budget);
    CHECK(x.result == y.result && x.traps == y.traps && x.arrivals == y.arrivals);
    CHECK(x.trap_pc == y.trap_pc && x.trap_code == y.trap_code);
    CHECK(memcmp(x.at_trap, y.at_trap, GUEST_SIZE) == 0);
    CHECK(memcmp(left, right, MEM_SIZE) == 0);
    CHECK(memcmp(left - RL_DIRTY_OFF, right - RL_DIRTY_OFF, 3) == 0);

    const uint64_t mask = UINT64_MAX >> (64 - test->bits);
    const unsigned carry = test->carry && cf;
    const uint64_t value = (test->subtract ? a - b - carry : a + b + carry) & mask;
    const unsigned af = test->subtract ? (a & 15) < (b & 15) + carry : (a & 15) + (b & 15) + carry > 15;
    const unsigned pf = parity(value);
    const unsigned store = test->memory && !test->compare && fault != 1;
    const uint64_t dest = test->memory || test->compare ? a :
                          test->bits == 32 ? value : (a & ~mask) | value;
    CHECK(y.ctx.r[1] == dest);
    CHECK(y.ctx.r[2] == b);
    CHECK(y.ctx.pf == (fault == 1 ? cf : pf));
    CHECK(y.ctx.af == (fault == 1 ? (cf ^ 1) : af));
    CHECK(rl_ld64(right, DATA) == (store ? (a & ~mask) | value : a));
    CHECK((right - RL_DIRTY_OFF)[DATA >> RL_DIRTY_SHIFT] == store);
    if (fault) {
        const uint64_t pc = fault == 1 ? test->entry : test->after_alu;
        CHECK(y.result == RL_PENDING && y.traps == 1 && y.arrivals == 0);
        CHECK(y.trap_pc == pc && y.trap_code == RL_X64_FAULT_BASE + 13);
        CHECK(y.ctx.pc == pc && y.ctx.pend.pc == pc && y.ctx.pend.sp == RL_SP_NONE);
        CHECK(y.ctx.pend.kind == RL_PEND_EXIT_PROCESS && y.ctx.pend.code == y.trap_code);
        CHECK(y.at_trap[offsetof(rl_ctx, pf)] == y.ctx.pf);
        CHECK(y.at_trap[offsetof(rl_ctx, af)] == y.ctx.af);
    } else {
        CHECK(y.result == DONE && y.traps == 0 && y.arrivals == 1);
        CHECK(y.ctx.pc == TARGET && y.ctx.pend.kind == RL_PEND_NONE);
        CHECK((y.ctx.r[9] & 255) == pf);
        CHECK(((y.ctx.r[0] >> 10) & 1) == pf);
        CHECK(((y.ctx.r[0] >> 12) & 1) == af);
    }
#undef CHECK
}

int main(void)
{
    const size_t len = RL_DIRTY_OFF + MEM_SIZE;
    uint8_t *a = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint8_t *b = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (a == MAP_FAILED || b == MAP_FAILED) { perror("mmap"); return 1; }
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        const struct test_case *t = &cases[i];
        rl_fn stock = find(&rl_unit_stock, t->entry), candidate = find(&rl_unit_candidate, t->entry);
        uint8_t *left = a + RL_DIRTY_OFF, *right = b + RL_DIRTY_OFF;
        const uint64_t sign = UINT64_C(1) << (t->bits - 1);
        const uint64_t edges[] = {0, 1, 7, 8, 15, 16, 127, 128, 255, 256,
                                  sign - 1, sign, sign + 1, 2 * sign - 1, UINT64_MAX};
        for (unsigned cf = 0; cf < 2; ++cf) {
            for (unsigned j = 0; j < sizeof edges / sizeof edges[0]; ++j)
                for (unsigned k = 0; k < sizeof edges / sizeof edges[0]; ++k)
                    check(t, stock, candidate, left, right, edges[j], edges[k], cf, 0);
            for (uint64_t n = 0; n < 256; ++n)
                check(t, stock, candidate, left, right, n, 255 - n, cf, 0);
            if (t->memory) check(t, stock, candidate, left, right, 15, 1, cf, 1);
            check(t, stock, candidate, left, right, 15, 1, cf, 2);
        }
    }
    return 0;
}
"#;

const ALU: &[(&str, u8, bool, bool, bool)] = &[
    ("add", 0x00, false, false, false),
    ("sub", 0x28, true, false, false),
    ("cmp", 0x38, true, false, true),
    ("adc", 0x10, false, true, false),
    ("sbb", 0x18, true, true, false),
];
const TAIL: &[&[u8]] = &[
    &[0x4c, 0x8b, 0x16],
    &[0x41, 0x0f, 0x9a, 0xc1],
    &[0x9f],
    &[0x41, 0xff, 0xe3],
];

fn run(command: &mut Command) {
    let output = command.output().expect("start clang or emitted-C harness");
    assert!(
        output.status.success(),
        "{command:?}: {}\n{}\n{}",
        output.status,
        String::from_utf8_lossy(&output.stdout),
        String::from_utf8_lossy(&output.stderr)
    );
}

fn exercise(ps5: bool, ordered: bool) {
    let program = Program::parse(&build(&Spec {
        ps5_tags: ps5,
        ..Spec::default()
    }))
    .expect("parse synthetic Orbis profile");
    assert_eq!(program.ps5, ps5);
    let candidate = frontend(&program, ordered);
    let stock = candidate.compact_arithmetic_flags(false);
    let locked = &[0xf0, 0x48, 0x01, 0x17];
    assert_eq!(
        candidate.lift(locked, 0x100).expect("lift locked ADD"),
        stock.lift(locked, 0x100).expect("lift stock locked ADD")
    );
    let mut fixtures = Vec::new();
    let mut cases = String::from("static const struct test_case cases[] = {\n");
    for &(op, opcode, subtract, carry, compare) in ALU {
        for bits in [8, 16, 32, 64] {
            for memory in [false, true] {
                let pc = 0x100 + 0x20 * fixtures.len() as u64;
                let mut bytes = match bits {
                    16 => vec![0x66],
                    64 => vec![0x48],
                    _ => Vec::new(),
                };
                bytes.extend([
                    opcode + u8::from(bits != 8),
                    if memory { 0x17 } else { 0xd1 },
                ]);
                let next = pc + bytes.len() as u64;
                writeln!(
                    cases,
                    "    {{ {pc}, {next}, {bits}, {}, {}, {}, {}, \"{op}\" }},",
                    u8::from(memory),
                    u8::from(subtract),
                    u8::from(carry),
                    u8::from(compare),
                )
                .expect("write case row");
                let mut end = pc;
                let blocks: Vec<_> = std::iter::once(bytes.as_slice())
                    .chain(TAIL.iter().copied())
                    .map(|insn| {
                        let pair = (
                            stock.lift(insn, end).expect("lift stock instruction"),
                            candidate.lift(insn, end).expect("lift Orbis instruction"),
                        );
                        if end != pc || carry {
                            assert_eq!(pair.0, pair.1, "{op}/{bits}, memory={memory}, pc={end:#x}");
                        } else {
                            assert_ne!(
                                pair.0, pair.1,
                                "Orbis must compact {op}/{bits}, memory={memory}"
                            );
                        }
                        end += insn.len() as u64;
                        pair
                    })
                    .collect();
                fixtures.push((pc, end - pc, blocks));
            }
        }
    }
    cases.push_str("};\n");

    let dir = Path::new(env!("CARGO_TARGET_TMPDIR"))
        .join(format!("orbis-arithmetic-state-{ps5}-{ordered}"));
    fs::create_dir_all(&dir).expect("create scratch directory");
    relift_cache::write_if_changed(&dir.join("harness.c"), HARNESS.as_bytes())
        .expect("write C harness");
    relift_cache::write_if_changed(&dir.join("cases.h"), cases.as_bytes()).expect("write C cases");
    let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../runtime");
    let mut clang = relift_proc::command("clang");
    clang
        .current_dir(&dir)
        .args(["-std=c11", "-D_GNU_SOURCE", "-O2", "-I"])
        .arg(rt.join("core/include"))
        .arg("-I")
        .arg(rt.join("cpus/x64/include"))
        .arg("harness.c");
    for (name, fe) in [("stock", stock), ("candidate", candidate)] {
        let functions: Vec<_> = fixtures
            .iter()
            .map(|(entry, span, blocks)| Function {
                entry: *entry,
                name: format!("{name}_{entry:x}"),
                guest_name: None,
                span: *span,
                insts: blocks
                    .iter()
                    .map(|(stock, candidate)| {
                        let block = if name == "stock" { stock } else { candidate };
                        (block.pc, Insn::Lifted { block, raw: 0 })
                    })
                    .collect(),
                tables: BTreeMap::new(),
                pads: Default::default(),
                guesses: BTreeMap::new(),
                entries: BTreeMap::new(),
            })
            .collect();
        let output = emit(
            &fe,
            &functions,
            &[],
            &Options {
                unit_name: name.into(),
                unit_symbol: format!("rl_unit_{name}"),
                indexed_guards: true,
                write_marks: true,
                ..Options::default()
            },
        );
        assert_eq!(output.undefined, 0, "{name}");
        let unit = dir.join(name);
        fs::create_dir_all(&unit).expect("create unit directory");
        for file in output.files {
            let path = unit.join(file.name);
            relift_cache::write_if_changed(&path, file.text.as_bytes()).expect("write emitted C");
            if path.extension().is_some_and(|ext| ext == "c") {
                clang.arg(path);
            }
        }
    }
    run(clang.args(["-o", "harness"]));
    run(relift_proc::command(dir.join("harness")).current_dir(dir));
}

#[test]
fn arithmetic_flags_preserve_guest_state() {
    for ps5 in [false, true] {
        for ordered in [false, true] {
            exercise(ps5, ordered);
        }
    }
}
