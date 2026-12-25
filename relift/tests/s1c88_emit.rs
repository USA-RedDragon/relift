//! Every template of the S1C88 lifter as emitted C against the IR
//! interpreter. Each opcode with a template on the base, 0xCE and 0xCF
//! pages and each of the 128 exception entries is lifted at random block
//! addresses (the common area, banks 1 to 255 and the bank area while CB is
//! 0) with random operand bytes, every block is emitted as a function of its
//! own with the real emitter, and the C is compiled with the runtime's core
//! and the CPU layer (`runtime/cpus/s1c88`): the device addresses reach the
//! layer's bus device through the scheduler, misses go to the layer's miss
//! hook, and `LEVEL`, `HALT` and `SLEEP` call the layer on a thread bound
//! with no interrupt sources. The taken halves of the conditional calls and
//! of DIV run in a second program, because a block's constant exit to the
//! half of its own instruction would be emitted as a call.
//!
//! Each function runs from random initial states (every register slot, SP
//! in page 0's low 4 KiB, and the whole memory window), and the same states
//! run through `relift_ir::interp`. The address space is memory up to
//! 0x0FFF (the vectors and the stack) and a device above, so most data
//! accesses are logged. Every register, the memory window, the cycle count,
//! the exit target and the ordered device writes (address, value and cycle)
//! must match; device reads return a function of address and cycle, so a
//! read at the wrong cycle changes a register. The exit target of a return
//! is not compared: the C returns to its caller, and the target is the
//! stack in memory, which is.
//!
//! The harness is built from the frontend's register homes, and asserts
//! that each context field of `relift/s1c88/abi.h` is as wide as its slot.
//!
//! A control lengthens the first tick of every block in the interpreter's
//! first run of it, and the C must disagree with that result.
//!
//! The C compiles in a pool of at most four compiler processes. Skipped
//! with a note when neither clang nor zig is on `PATH`.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;
use std::path::{Path, PathBuf};

use relift_cpu_s1c88::{
    ENTRIES, ENTRY, Group, HALF, HALT, LEVEL, Options, S1c88, SLEEP, has_template, lift_bytes,
    page, regs,
};
use relift_emit::{Function, Insn, Options as EmitOptions, emit};
use relift_guest::{Frontend, Home};
use relift_ir::interp::{self, Devices, Error, Fault, FlatMemory, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, Block, Flow, IoMap, IoRange, Next, Op, RegDecl};

const WINDOW: usize = 0x1000;
const EXTRA: usize = 64;
const VARIANTS: u64 = 3;
const STATES: u64 = 12;
const POOL: usize = 4;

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
}

fn fill(seed: u64, n: usize) -> Vec<u8> {
    let mut x = seed | 1;
    (0..n)
        .map(|_| {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            (x.wrapping_mul(0x2545_f491_4f6c_dd1d) >> 56) as u8
        })
        .collect()
}

fn fnv(bytes: &[u8]) -> u64 {
    bytes.iter().fold(0xcbf2_9ce4_8422_2325u64, |h, b| {
        (h ^ u64::from(*b)).wrapping_mul(0x0100_0000_01b3)
    })
}

fn dev_byte(addr: u64, t: u64) -> u8 {
    ((addr.wrapping_mul(31).wrapping_add(t.wrapping_mul(7))) >> 1) as u8
}

struct Dev<'a> {
    map: &'a IoMap,
    clock: u64,
    log: Vec<(u64, u8, u64)>,
}

impl Devices for Dev<'_> {
    fn tick(&mut self, cycles: u64) {
        self.clock += cycles;
    }

    fn map(&self) -> &IoMap {
        self.map
    }

    fn io_read(
        &mut self,
        _m: &mut dyn GuestMemory,
        addr: u64,
        buf: &mut [u8],
    ) -> Result<(), Fault> {
        for (i, b) in buf.iter_mut().enumerate() {
            *b = dev_byte(addr + i as u64, self.clock);
        }
        Ok(())
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        for (i, b) in data.iter().enumerate() {
            self.log.push((addr + i as u64, *b, self.clock));
        }
        Ok(())
    }

    fn sync(
        &mut self,
        _s: &mut State,
        _m: &mut dyn GuestMemory,
        _n: u64,
    ) -> Result<Option<u64>, Error> {
        Ok(None)
    }
}

/// The layer's intrinsics as a thread with no interrupt sources sees them:
/// `LEVEL` holds the next sync point, `HALT` and `SLEEP` return at once.
struct Layer;

impl Intrinsics for Layer {
    fn call(&mut self, name: &'static str, _args: &[u128]) -> Result<u128, Error> {
        match name {
            LEVEL | HALT | SLEEP => Ok(0),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

/// One program: its name and the template keys with their blocks.
struct Spec {
    name: &'static str,
    map: IoMap,
    frontend: S1c88,
    cases: Vec<(String, Block)>,
}

/// The harness before the generated part: the log, the clock origin and
/// the bus callbacks.
const HEAD: &str = r#"
#include <relift/s1c88/abi.h>
#include <s1c88.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <stdint.h>
#define MAX_LOG 64
static uint64_t t0;
static uint64_t logs[MAX_LOG][3];
static unsigned nlog;
static void note(uint64_t a, uint64_t v, uint64_t t)
{
    if (nlog < MAX_LOG) { logs[nlog][0] = a; logs[nlog][1] = v; logs[nlog][2] = t; nlog++; }
}
static uint8_t dev_byte(uint64_t a, uint64_t t) { return (uint8_t)((a * 31u + t * 7u) >> 1); }
static uint8_t b_read(void *o, uint32_t a, uint64_t now) { (void)o; return dev_byte(a, now - t0); }
static void b_write(void *o, uint32_t a, uint8_t v, uint64_t now) { (void)o; note(a, v, now - t0); }
static const rl_s1c88_bus bus = {.read = b_read, .write = b_write};
static rl_s1c88_bus_device busdev;
"#;

/// The harness after the generated part: reads `case seed regs...` lines,
/// runs each and prints what it left.
const MAIN: &str = r#"
static const rl_guest_desc guest = {.name = "emit-check", .page_size = 0x1000, .address_bits = 26, .tick_hz = 4000000};
static uint8_t *buf;
static int missed;
static uint64_t miss;
static rl_ctx *ctx;

static uint64_t on_miss(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    if (!missed) { missed = 1; miss = c->target; }
    return RL_OK;
}

static void fill(uint64_t seed)
{
    uint64_t x = seed | 1;
    for (size_t i = 0; i < WINDOW; i++) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        buf[i] = (uint8_t)((x * UINT64_C(0x2545f4914f6cdd1d)) >> 56);
    }
    memset(buf + WINDOW, 0, EXTRA);
}

static uint64_t fnv(void)
{
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0; i < WINDOW; i++) h = (h ^ buf[i]) * UINT64_C(0x100000001b3);
    return h;
}

static uint64_t now(void) { return ctx->time.deadline - (uint64_t)ctx->time.budget; }

int main(void)
{
    buf = calloc(1, WINDOW + EXTRA);
    if (!buf || rl_core_init(&guest, rl_s1c88_cpu()) != 0) return 10;
    rl_units_reset();
    struct rl_thread *t = rl_thread_alloc();
    rl_sched *sched = rl_sched_create(NULL);
    rl_sched_cpu *k = sched ? rl_sched_add_cpu(sched, 1) : NULL;
    if (!t || !k || rl_s1c88_attach(k, t, NULL) != 0) return 11;
    if (rl_s1c88_bus_map(sched, &busdev, &bus, WINDOW, RL_S1C88_WINDOW - WINDOW) != 0) return 12;
    rl_s1c88_set_miss(on_miss);
    ctx = t->ctx;
    rl_sched_run(k);
    unsigned long long idx, seed;
    while (scanf("%llx %llx", &idx, &seed) == 2) {
        if (idx >= case_count) return 3;
        unsigned long long r[NREGS];
        for (unsigned i = 0; i < NREGS; i++)
            if (scanf("%llx", &r[i]) != 1) return 4;
        set_regs(ctx, r);
        ctx->disp_count = 0;
        ctx->hold = 0;
        ctx->entry = 0;
        fill(seed);
        nlog = 0;
        missed = 0;
        miss = 0;
        t0 = now();
        uint64_t rc = cases[idx](ctx, buf);
        uint64_t spent = now() - t0;
        get_regs(ctx, r);
        printf("%llx", (unsigned long long)rc);
        for (unsigned i = 0; i < NREGS; i++) printf(" %llx", r[i]);
        printf(" c%" PRIx64 " m%016" PRIx64 " x%" PRIx64 " n%x", spent, fnv(), missed ? miss : UINT64_MAX, nlog);
        for (unsigned i = 0; i < nlog; i++) printf(" %" PRIx64 ":%" PRIx64 ":%" PRIx64, logs[i][0], logs[i][1], logs[i][2]);
        printf("\n");
    }
    return 0;
}
"#;

fn compiler() -> Option<(PathBuf, Vec<String>)> {
    if let Some(c) = relift_build::find_tool("clang") {
        return Some((c, Vec::new()));
    }
    relift_build::find_tool("zig").map(|z| (z, vec!["cc".to_string()]))
}

fn run_cc(cc: &(PathBuf, Vec<String>), args: &[String]) {
    let out = relift_proc::command(&cc.0)
        .args(&cc.1)
        .args(args)
        .output()
        .expect("the C compiler runs");
    assert!(
        out.status.success(),
        "{} {}:\n{}",
        cc.0.display(),
        args.join(" "),
        String::from_utf8_lossy(&out.stderr)
    );
}

/// Compiles `jobs` (source, object, flags) in a pool of at most [`POOL`].
fn compile_all(cc: &(PathBuf, Vec<String>), jobs: &[(PathBuf, PathBuf, Vec<String>)]) {
    let next = std::sync::atomic::AtomicUsize::new(0);
    std::thread::scope(|s| {
        for _ in 0..POOL.min(jobs.len()) {
            s.spawn(|| {
                loop {
                    let i = next.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                    let Some((src, obj, flags)) = jobs.get(i) else {
                        break;
                    };
                    if obj.exists() {
                        continue;
                    }
                    let mut a = flags.clone();
                    a.extend([
                        "-c".into(),
                        src.display().to_string(),
                        "-o".into(),
                        obj.display().to_string(),
                    ]);
                    run_cc(cc, &a);
                }
            });
        }
    });
}

fn rt() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime")
}

fn base_flags() -> Vec<String> {
    let rt = rt();
    let mut f: Vec<String> = vec![
        "-std=gnu11".into(),
        "-O1".into(),
        "-w".into(),
        "-D_GNU_SOURCE".into(),
        "-DRL_BUILDING_RUNTIME".into(),
        format!("-I{}", rt.join("core/include").display()),
        format!("-I{}", rt.join("core").display()),
        format!("-I{}", rt.join("cpus/s1c88/include").display()),
        format!("-I{}", rt.join("cpus/s1c88").display()),
    ];
    if cfg!(target_arch = "x86_64") {
        f.push("-mcx16".into());
    }
    f
}

/// The core's objects and the layer's, compiled once into `dir/core`.
fn core_objs(cc: &(PathBuf, Vec<String>), dir: &Path) -> Vec<PathBuf> {
    let out = dir.join("core");
    std::fs::create_dir_all(&out).expect("the scratch dir is creatable");
    let mut srcs: Vec<PathBuf> = std::fs::read_dir(rt().join("core"))
        .expect("lists the core")
        .map(|e| e.expect("entry").path())
        .filter(|p| matches!(p.extension().and_then(|e| e.to_str()), Some("c" | "S")))
        .collect();
    srcs.sort();
    srcs.push(rt().join("cpus/s1c88/s1c88.c"));
    let mut flags = base_flags();
    if cc.0.ends_with("zig") {
        flags.push("-fno-sanitize=undefined".into());
    }
    let jobs: Vec<(PathBuf, PathBuf, Vec<String>)> = srcs
        .iter()
        .enumerate()
        .map(|(i, s)| (s.clone(), out.join(format!("c{i}.o")), flags.clone()))
        .collect();
    compile_all(cc, &jobs);
    jobs.into_iter().map(|j| j.1).collect()
}

fn mask(d: &RegDecl) -> u64 {
    let b = d.width.bits();
    if b >= 64 { u64::MAX } else { (1u64 << b) - 1 }
}

/// The constant addresses `b` may continue at outside itself.
fn targets(b: &Block) -> Vec<u64> {
    let mut t = match b.exit.next {
        Next::Const(x) => vec![x],
        Next::Select {
            taken, not_taken, ..
        } => vec![taken, not_taken],
        Next::Dynamic(_) => Vec::new(),
    };
    if let Flow::Call { ret } = b.exit.flow {
        t.push(ret);
    }
    t
}

/// `b` with its first tick one cycle longer, the mutation control; `None`
/// without a tick.
fn broken(b: &Block) -> Option<Block> {
    let mut b = b.clone();
    let i = b.insts.iter().position(|i| matches!(i.op, Op::Tick(_)))?;
    if let Op::Tick(n) = b.insts[i].op {
        b.insts[i].op = Op::Tick(n + 1);
    }
    Some(b)
}

/// A random initial state: every slot random; SP in page 0's low 4 KiB in
/// three states of four, and in every other state the pages 0 and the
/// pointers in the window, so the data accesses reach memory too.
fn start(rng: &mut Rng, i: u64) -> Vec<u64> {
    let mut r: Vec<u64> = regs::DECLS.iter().map(|d| rng.next() & mask(d)).collect();
    if i % 4 != 3 {
        r[regs::SP.index()] &= 0x0FFF;
    }
    if i.is_multiple_of(2) {
        for p in [regs::BR, regs::EP, regs::XP, regs::YP] {
            r[p.index()] = 0;
        }
        for p in [regs::HL, regs::IX, regs::IY] {
            r[p.index()] &= 0x0FFF;
        }
    }
    r
}

/// What a run left, as the harness prints it; a return blanks the exit
/// target.
fn expect(spec: &Spec, block: &Block, seed: u64, regs_in: &[u64]) -> String {
    let decls = &regs::DECLS;
    let mut st = State::new(decls.len());
    for (i, r) in regs_in.iter().enumerate() {
        st.regs[i] = u128::from(*r);
    }
    let mut mem = FlatMemory {
        base: 0,
        bytes: fill(seed, WINDOW),
    };
    let mut dev = Dev {
        map: &spec.map,
        clock: 0,
        log: Vec::new(),
    };
    let out = match interp::run_verified(block, &mut st, &mut mem, &mut Layer, &mut dev) {
        Ok(o) => o,
        Err(e) => return format!("interp error {e}"),
    };
    let mut s = String::from("0");
    for (i, d) in decls.iter().enumerate() {
        let _ = write!(s, " {:x}", st.regs[i] as u64 & mask(d));
    }
    let next = if matches!(out.flow, Flow::Return) {
        "*".to_string()
    } else {
        format!("{:x}", out.next)
    };
    let _ = write!(
        s,
        " c{:x} m{:016x} x{next} n{:x}",
        dev.clock,
        fnv(&mem.bytes),
        dev.log.len()
    );
    for (a, v, t) in &dev.log {
        let _ = write!(s, " {a:x}:{v:x}:{t:x}");
    }
    s
}

fn same(got: &str, want: &str) -> bool {
    let (g, w): (Vec<&str>, Vec<&str>) = (got.split(' ').collect(), want.split(' ').collect());
    g.len() == w.len()
        && g.iter()
            .zip(&w)
            .all(|(a, b)| a == b || (*b == "x*" && a.starts_with('x')))
}

/// The C that moves the slots between the harness's array and the context
/// through the frontend's homes, and asserts each field holds its slot.
fn slots_c(fe: &S1c88) -> String {
    let mut set = String::from("static void set_regs(rl_ctx *c, const unsigned long long *r)\n{\n");
    let mut get = String::from("static void get_regs(const rl_ctx *c, unsigned long long *r)\n{\n");
    let mut asserts = String::new();
    for (i, d) in regs::DECLS.iter().enumerate() {
        let r = relift_ir::Reg(i as u16);
        match fe.home(r) {
            Home::Field(lv) => {
                let field = lv.trim_start_matches("c->");
                let _ = writeln!(
                    asserts,
                    "_Static_assert(sizeof(((rl_ctx *)0)->{field}) * 8 >= {}, \"{field}\");",
                    d.width.bits()
                );
                let _ = writeln!(set, "    {lv} = r[{i}];");
                let _ = writeln!(get, "    r[{i}] = {lv} & {:#x}ull;", mask(d));
            }
            Home::Flag { word, bit } => {
                let field = word.trim_start_matches("c->");
                let _ = writeln!(
                    asserts,
                    "_Static_assert(sizeof(((rl_ctx *)0)->{field}) * 8 > {bit}, \"{field} bit {bit}\");"
                );
                let _ = writeln!(
                    set,
                    "    {word} = ({word} & ~(1u << {bit})) | ((unsigned)(r[{i}] & 1u) << {bit});"
                );
                let _ = writeln!(get, "    r[{i}] = ({word} >> {bit}) & 1u;");
            }
        }
    }
    format!("{asserts}{set}}}\n{get}}}\n")
}

/// Emits, compiles and runs every case of `spec`; gives (template, runs,
/// passes, first failure) per template, and the count of broken blocks the
/// control caught.
fn check(
    spec: &Spec,
    cc: &(PathBuf, Vec<String>),
    core: &[PathBuf],
    dir: &Path,
) -> (BTreeMap<String, (u64, u64, String)>, usize) {
    let dir = dir.join(spec.name);
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    let fns: Vec<Function<'_>> = spec
        .cases
        .iter()
        .enumerate()
        .map(|(k, (_, b))| Function {
            entry: b.pc,
            name: format!("F_{k}"),
            guest_name: None,
            span: 1,
            insts: BTreeMap::from([(b.pc, Insn::Lifted { block: b, raw: 0 })]),
            tables: BTreeMap::new(),
            pads: Default::default(),
            guesses: Default::default(),
            entries: Default::default(),
        })
        .collect();
    let out = emit(
        &spec.frontend,
        &fns,
        &[],
        &EmitOptions {
            io_map: spec.map.clone(),
            unit_symbol: format!("{}_unit", spec.name),
            ..EmitOptions::default()
        },
    );
    assert_eq!(out.undefined, 0, "every block is expressed");
    let mut harness = String::from(HEAD);
    let _ = writeln!(
        harness,
        "#define WINDOW {WINDOW:#x}u\n#define EXTRA {EXTRA}\n#define NREGS {}u",
        regs::DECLS.len()
    );
    for f in &fns {
        let _ = writeln!(harness, "RL_LIFTED({});", f.name);
    }
    harness.push_str("static const rl_fn cases[] = {\n");
    for f in &fns {
        let _ = writeln!(harness, "    {},", f.name);
    }
    let _ = writeln!(
        harness,
        "}};\nstatic const unsigned case_count = {}u;",
        fns.len()
    );
    harness.push_str(&slots_c(&spec.frontend));
    harness.push_str(MAIN);
    let mut sources = vec![dir.join("harness.c")];
    relift_cache::write_if_changed(&sources[0], harness.as_bytes()).expect("writes");
    for f in &out.files {
        let p = dir.join(&f.name);
        relift_cache::write_if_changed(&p, f.text.as_bytes()).expect("writes");
        if f.name.ends_with(".c") {
            sources.push(p);
        }
    }
    let mut flags = base_flags();
    flags.push(format!("-I{}", dir.display()));
    if cc.0.ends_with("zig") {
        flags.push("-fno-sanitize=undefined".into());
    }
    let jobs: Vec<(PathBuf, PathBuf, Vec<String>)> = sources
        .iter()
        .enumerate()
        .map(|(i, s)| (s.clone(), dir.join(format!("o{i}.o")), flags.clone()))
        .collect();
    compile_all(cc, &jobs);
    let exe = dir.join("harness");
    let mut a: Vec<String> = jobs.iter().map(|j| j.1.display().to_string()).collect();
    a.extend(core.iter().map(|o| o.display().to_string()));
    a.extend([
        "-lm".into(),
        "-lpthread".into(),
        "-o".into(),
        exe.display().to_string(),
    ]);
    run_cc(cc, &a);

    let mut rng = Rng(0x5eed_1c88 ^ spec.cases.len() as u64);
    let mut input = String::new();
    let mut want = Vec::new();
    let mut starts = Vec::new();
    for (k, (_, b)) in spec.cases.iter().enumerate() {
        for i in 0..STATES {
            let seed = rng.next();
            let regs_in = start(&mut rng, i);
            let _ = write!(input, "{k:x} {seed:x}");
            for r in &regs_in {
                let _ = write!(input, " {r:x}");
            }
            input.push('\n');
            want.push((k, expect(spec, b, seed, &regs_in)));
            starts.push((seed, regs_in));
        }
    }
    relift_cache::write_if_changed(&dir.join("in.txt"), input.as_bytes()).expect("writes");
    let run = relift_proc::command(&exe)
        .stdin(std::fs::File::open(dir.join("in.txt")).expect("opens"))
        .output()
        .expect("runs");
    let got = String::from_utf8_lossy(&run.stdout).to_string();
    assert!(
        run.status.success(),
        "{} harness: {}\n{}",
        spec.name,
        run.status,
        String::from_utf8_lossy(&run.stderr)
    );
    let lines: Vec<&str> = got.lines().collect();
    assert_eq!(lines.len(), want.len(), "one line per run");
    let mut caught = 0;
    for (i, (k, w)) in want.iter().enumerate().step_by(STATES as usize) {
        let Some(broken) = broken(&spec.cases[*k].1) else {
            continue;
        };
        let (seed, regs_in) = &starts[i];
        let b = expect(spec, &broken, *seed, regs_in);
        assert_ne!(&b, w, "a broken tick changes the interpreter's result");
        caught += usize::from(!same(lines[i], &b));
    }
    assert!(caught > 0, "{}: no broken block was caught", spec.name);
    let mut table: BTreeMap<String, (u64, u64, String)> = BTreeMap::new();
    for ((k, w), g) in want.iter().zip(&lines) {
        let row = table.entry(spec.cases[*k].0.clone()).or_default();
        row.0 += 1;
        if same(g, w) {
            row.1 += 1;
        } else if row.2.is_empty() {
            row.2 = format!("got  {g}\nwant {w}");
        }
    }
    let _ = std::fs::remove_dir_all(&dir);
    (table, caught)
}

/// The address space: memory up to `WINDOW`, a device above.
fn map() -> IoMap {
    IoMap {
        ranges: vec![IoRange {
            first: 0,
            last: WINDOW as u64 - 1,
            read: AddrClass::Memory,
            write: AddrClass::Memory,
        }],
        default: AddrClass::Device,
    }
}

/// The opcodes with a template, as (key, bytes before the operands).
fn ops() -> Vec<(String, Vec<u8>)> {
    let mut v = Vec::new();
    for g in Group::PAGES {
        for code in 0..=255u8 {
            if !has_template(g, code) || (g == Group::Base && page(code) != Group::Base) {
                continue;
            }
            v.push(match g {
                Group::Base => (format!("b{code:02x}"), vec![code]),
                Group::Ce => (format!("ce{code:02x}"), vec![0xCE, code]),
                Group::Cf => (format!("cf{code:02x}"), vec![0xCF, code]),
                Group::Accept => unreachable!(),
            });
        }
    }
    v
}

/// A random block address: the common area, a bank from 1 to 255, or the
/// bank area while CB is 0.
fn pick(rng: &mut Rng) -> u64 {
    let lo = rng.next() & 0x7FFF;
    match rng.next() % 3 {
        0 => lo,
        1 => relift_cpu_s1c88::BANK0 | lo,
        _ => (1 + rng.next() % 255) << 15 | lo,
    }
}

/// The two programs: every opcode at `VARIANTS` addresses with the 128
/// entries, each entry unique and no constant target at an entry (the
/// emitter would call that case by name); and the taken halves of the
/// conditional calls and of DIV among them.
fn specs() -> (Spec, Spec, usize) {
    let map = map();
    let opts = Options::new(map.clone());
    let mut cases: Vec<(String, Block)> = (0..ENTRIES)
        .map(|n| {
            let l = lift_bytes(&[], ENTRY + u64::from(n), &opts).expect("an entry lifts");
            (format!("irq{n:02x}"), l.block)
        })
        .collect();
    let mut used: BTreeSet<u64> = cases.iter().map(|(_, b)| b.pc).collect();
    let mut aimed: BTreeSet<u64> = cases.iter().flat_map(|(_, b)| targets(b)).collect();
    let mut rng = Rng(0x0005_1c88);
    let mut halves = Vec::new();
    let all = ops();
    for (key, head) in &all {
        for _ in 0..VARIANTS {
            loop {
                let pc = pick(&mut rng);
                if used.contains(&pc) || aimed.contains(&pc) {
                    continue;
                }
                let mut bytes = head.clone();
                while bytes.len() < 4 {
                    bytes.push(rng.next() as u8);
                }
                let l = lift_bytes(&bytes, pc, &opts).expect("a template lifts");
                let t = targets(&l.block);
                if t.iter().any(|x| used.contains(x) || *x == pc) {
                    continue;
                }
                used.insert(pc);
                aimed.extend(t);
                if l.split {
                    let h = lift_bytes(&bytes, HALF | pc, &opts).expect("a taken half lifts");
                    halves.push((format!("{key}+half"), h.block));
                }
                cases.push((key.clone(), l.block));
                break;
            }
        }
    }
    cases.sort_by_key(|(_, b)| b.pc);
    halves.sort_by_key(|(_, b)| b.pc);
    let templates = all.len() + usize::from(ENTRIES);
    let spec = |name, cases| Spec {
        name,
        frontend: S1c88::new(map.clone()),
        map: map.clone(),
        cases,
    };
    (spec("s1c88", cases), spec("s1c88_half", halves), templates)
}

#[test]
fn every_s1c88_template_matches_the_interpreter_as_emitted_c() {
    let Some(cc) = compiler() else {
        relift_build::skip_test("no clang or zig on PATH");
        return;
    };
    let started = std::time::Instant::now();
    let dir =
        Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("s1c88-emit-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    let core = core_objs(&cc, &dir);
    let (plain, halves, templates) = specs();
    assert_eq!(templates, 736, "608 opcodes and 128 entries");
    let mut failing = Vec::new();
    let mut keys = BTreeSet::new();
    for spec in [plain, halves] {
        let (table, caught) = check(&spec, &cc, &core, &dir);
        let (mut runs, mut pass, mut all) = (0, 0, 0);
        for (key, (n, p, first)) in &table {
            runs += n;
            pass += p;
            keys.insert(key.trim_end_matches("+half").to_string());
            if n == p {
                all += 1;
            } else {
                failing.push(format!("{} {key}: {p}/{n}\n{first}", spec.name));
            }
        }
        println!(
            "[{}-emit] {} blocks, {pass}/{runs} runs, {all} of {} keys all pass, control: {caught} broken blocks caught",
            spec.name,
            spec.cases.len(),
            table.len()
        );
    }
    let _ = std::fs::remove_dir_all(&dir);
    println!(
        "[s1c88-emit] {} of {templates} templates run; done in {:.1} s",
        keys.len(),
        started.elapsed().as_secs_f64()
    );
    for f in failing.iter().take(40) {
        println!("{f}");
    }
    assert_eq!(keys.len(), templates, "every template runs");
    assert!(failing.is_empty(), "{} templates fail", failing.len());
}
