//! Every template of the MCS-48 and F8 lifters as emitted C against the IR
//! interpreter. Each opcode with a template (and each interrupt entry) is
//! lifted at random addresses with random operand bytes, every block is
//! emitted as a function of its own with the real emitter, and the C is
//! compiled with the runtime's core and the CPU layer
//! (`runtime/cpus/mcs48`, `runtime/cpus/f8`): the device addresses reach
//! the layer's bus device through the scheduler, misses go to the layer's
//! miss hook. Each function runs from random initial states (every register
//! slot and the whole memory window), and the same states run through
//! `relift_ir::interp`. Every register, the memory window, the cycle count,
//! the exit target and the ordered device accesses (address, value and
//! cycle) must match. The exit target of a return is not compared: the C
//! returns to its caller, and the target is the stack in memory, which is.
//!
//! A control lengthens the first tick of every block in the interpreter's
//! first run of it, and the C must disagree with that result.
//!
//! The C compiles in a pool of at most four compiler processes. Skipped
//! with a note when neither clang nor zig is on `PATH`.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;
use std::path::{Path, PathBuf};

use relift_emit::{Function, Insn, Options as EmitOptions, emit};
use relift_guest::Frontend;
use relift_ir::interp::{self, Devices, Error, Fault, FlatMemory, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, Block, Flow, IoMap, IoRange, Next, Op, RegDecl};

const EXTRA: usize = 64;
const VARIANTS: u64 = 4;
const STATES: u64 = 16;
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

fn vector(t: u64) -> u16 {
    (0x1357u64.wrapping_add(t.wrapping_mul(0x0243)) & 0xFFFF) as u16
}

/// The device side both runs see, by guest address.
#[derive(Clone, Copy)]
enum Machine {
    Mcs48,
    F8,
}

impl Machine {
    fn read(self, a: u64, t: u64) -> u8 {
        match self {
            Machine::Mcs48 => match a {
                0x1100..=0x1202 => dev_byte(a, t),
                0x1204..=0x1206 => dev_byte(a, t) & 1,
                _ => 0xFF,
            },
            Machine::F8 => match a {
                0x1_0100..=0x1_01FF => dev_byte(a, t),
                0x1_0200 => vector(t) as u8,
                0x1_0201 => (vector(t) >> 8) as u8,
                _ => 0xFF,
            },
        }
    }

    fn write(self, a: u64, v: u8) -> Option<u8> {
        match self {
            Machine::Mcs48 => match a {
                0x1100..=0x1203 => Some(v),
                0x1207 => Some(1),
                _ => None,
            },
            Machine::F8 => match a {
                0x1_0100..=0x1_01FF => Some(v),
                _ => None,
            },
        }
    }
}

struct Dev<'a> {
    machine: Machine,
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
            *b = self.machine.read(addr + i as u64, self.clock);
        }
        Ok(())
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        for (i, b) in data.iter().enumerate() {
            let a = addr + i as u64;
            if let Some(v) = self.machine.write(a, *b) {
                self.log.push((a, v, self.clock));
            }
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

struct NoIntr;

impl Intrinsics for NoIntr {
    fn call(&mut self, name: &'static str, _args: &[u128]) -> Result<u128, Error> {
        Err(Error::UnknownIntrinsic(name))
    }
}

/// One CPU: its register file, map, window, frontend and the C of its bus.
struct Spec {
    name: &'static str,
    machine: Machine,
    decls: &'static [RegDecl],
    map: IoMap,
    window: usize,
    frontend: Box<dyn Frontend>,
    /// The template keys with their blocks.
    cases: Vec<(String, Block)>,
    bus_c: &'static str,
}

/// The device callbacks the C side registers with the CPU layer's bus.
const MCS48_BUS: &str = r#"
#include <relift/mcs48/abi.h>
#include <mcs48.h>
static uint8_t dev_byte(uint64_t a, uint64_t t) { return (uint8_t)((a * 31u + t * 7u) >> 1); }
static uint8_t b_movx_read(void *o, uint8_t a, uint64_t now) { (void)o; return dev_byte(RL_MCS48_XRAM + a, now - t0); }
static void b_movx_write(void *o, uint8_t a, uint8_t v, uint64_t now) { (void)o; note(RL_MCS48_XRAM + a, v, now - t0); }
static uint8_t b_in(void *o, unsigned p, uint64_t now) { (void)o; return dev_byte(RL_MCS48_BUS + p, now - t0); }
static void b_out(void *o, unsigned p, uint8_t v, uint64_t now) { (void)o; note(RL_MCS48_BUS + p, v, now - t0); }
static void b_prog(void *o, uint8_t v, uint64_t now) { (void)o; note(RL_MCS48_PROG, v, now - t0); }
static uint8_t b_test(void *o, unsigned pin, uint64_t now) { (void)o; return dev_byte(RL_MCS48_T0 + pin, now - t0) & 1u; }
static uint8_t b_int(void *o, uint64_t now) { (void)o; return dev_byte(RL_MCS48_INT, now - t0) & 1u; }
static void b_t0clk(void *o, uint64_t now) { (void)o; note(RL_MCS48_T0CLK, 1, now - t0); }
static const rl_mcs48_bus bus = {.movx_read = b_movx_read, .movx_write = b_movx_write, .port_in = b_in, .port_out = b_out,
                                 .prog = b_prog, .test = b_test, .int_pin = b_int, .t0_clock = b_t0clk};
static rl_mcs48_bus_device busdev;
static const rl_cpu_desc *cpu(void) { return rl_mcs48_cpu(); }
static int map_bus(rl_sched *s) { return rl_mcs48_bus_map(s, &busdev, &bus); }
static void set_miss(rl_fn f) { rl_mcs48_set_miss(f); }
#define WINDOW RL_MCS48_WINDOW
"#;

const F8_BUS: &str = r#"
#include <relift/f8/abi.h>
#include <f8.h>
static uint8_t dev_byte(uint64_t a, uint64_t t) { return (uint8_t)((a * 31u + t * 7u) >> 1); }
static uint8_t b_in(void *o, uint8_t p, uint64_t now) { (void)o; return dev_byte(RL_F8_PORT + p, now - t0); }
static void b_out(void *o, uint8_t p, uint8_t v, uint64_t now) { (void)o; note(RL_F8_PORT + p, v, now - t0); }
static uint16_t b_vec(void *o, uint64_t now) { (void)o; return (uint16_t)(0x1357u + (now - t0) * 0x0243u); }
static const rl_f8_bus bus = {.port_in = b_in, .port_out = b_out, .vector = b_vec};
static rl_f8_bus_device busdev;
static const rl_cpu_desc *cpu(void) { return rl_f8_cpu(); }
static int map_bus(rl_sched *s) { return rl_f8_bus_map(s, &busdev, &bus); }
static void set_miss(rl_fn f) { rl_f8_set_miss(f); }
#define WINDOW RL_F8_WINDOW
"#;

/// The harness before the bus: the log and the clock origin the callbacks use.
const HEAD: &str = r#"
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
"#;

/// The harness after the bus: reads `case seed regs...` lines, runs each and
/// prints what it left.
const MAIN: &str = r#"
static const rl_guest_desc guest = {.name = "emit-check", .page_size = 0x1000, .address_bits = 17, .tick_hz = 1000000};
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
    if (!buf || rl_core_init(&guest, cpu()) != 0) return 10;
    rl_units_reset();
    struct rl_thread *t = rl_thread_alloc();
    rl_sched *sched = rl_sched_create(NULL);
    rl_sched_cpu *k = sched ? rl_sched_add_cpu(sched, 1) : NULL;
    if (!t || !k || rl_sched_attach(k, t) != 0 || map_bus(sched) != 0) return 11;
    set_miss(on_miss);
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
        printf(" c%" PRIx64 " m%016" PRIx64 " x%" PRIx64 " n%u", spent, fnv(), missed ? miss : UINT64_MAX, nlog);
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

fn base_flags(cpu: &str) -> Vec<String> {
    let rt = rt();
    let mut f: Vec<String> = vec![
        "-std=gnu11".into(),
        "-O1".into(),
        "-w".into(),
        "-D_GNU_SOURCE".into(),
        "-DRL_BUILDING_RUNTIME".into(),
        format!("-I{}", rt.join("core/include").display()),
        format!("-I{}", rt.join("core").display()),
        format!("-I{}", rt.join(format!("cpus/{cpu}/include")).display()),
        format!("-I{}", rt.join(format!("cpus/{cpu}")).display()),
    ];
    if cfg!(target_arch = "x86_64") {
        f.push("-mcx16".into());
    }
    f
}

/// The core's objects, compiled once into `dir/core`.
fn core_objs(cc: &(PathBuf, Vec<String>), dir: &Path) -> Vec<PathBuf> {
    let out = dir.join("core");
    std::fs::create_dir_all(&out).expect("the scratch dir is creatable");
    let mut srcs: Vec<PathBuf> = std::fs::read_dir(rt().join("core"))
        .expect("lists the core")
        .map(|e| e.expect("entry").path())
        .filter(|p| matches!(p.extension().and_then(|e| e.to_str()), Some("c" | "S")))
        .collect();
    srcs.sort();
    let mut flags = base_flags("mcs48");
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

/// Places the cases: each lifted by `lift` at an address `pick` gives,
/// with every entry unique and no constant target of any case at an entry
/// (the emitter would call that case by name), sorted by entry.
fn place(
    fixed: Vec<(String, Block)>,
    ops: &[(String, u64)],
    pick: &mut dyn FnMut() -> u64,
    lift: &mut dyn FnMut(u64, u64) -> Block,
) -> Vec<(String, Block)> {
    let mut used: BTreeSet<u64> = fixed.iter().map(|(_, b)| b.pc).collect();
    let mut aimed: BTreeSet<u64> = fixed.iter().flat_map(|(_, b)| targets(b)).collect();
    let mut cases = fixed;
    for (key, op) in ops {
        for _ in 0..VARIANTS {
            loop {
                let pc = pick();
                if used.contains(&pc) || aimed.contains(&pc) {
                    continue;
                }
                let b = lift(*op, pc);
                let t = targets(&b);
                if t.iter().any(|x| used.contains(x) || *x == pc) {
                    continue;
                }
                used.insert(pc);
                aimed.extend(t);
                cases.push((key.clone(), b));
                break;
            }
        }
    }
    cases.sort_by_key(|(_, b)| b.pc);
    cases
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

/// What a run left, as the harness prints it; `ret` blanks the exit target.
fn expect(spec: &Spec, block: &Block, seed: u64, regs: &[u64]) -> String {
    let mut st = State::new(spec.decls.len());
    for (i, r) in regs.iter().enumerate() {
        st.regs[i] = u128::from(*r);
    }
    let mut mem = FlatMemory {
        base: 0,
        bytes: fill(seed, spec.window),
    };
    let mut dev = Dev {
        machine: spec.machine,
        map: &spec.map,
        clock: 0,
        log: Vec::new(),
    };
    let out = match interp::run_verified(block, &mut st, &mut mem, &mut NoIntr, &mut dev) {
        Ok(o) => o,
        Err(e) => return format!("interp error {e}"),
    };
    let mut s = String::from("0");
    for (i, d) in spec.decls.iter().enumerate() {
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

/// Emits, compiles and runs every case of `spec`; gives (template, runs,
/// passes, first failure) per template.
fn check(
    spec: &Spec,
    cc: &(PathBuf, Vec<String>),
    core: &[PathBuf],
    dir: &Path,
) -> BTreeMap<String, (u64, u64, String)> {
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
        spec.frontend.as_ref(),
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
    harness.push_str(spec.bus_c);
    let _ = writeln!(
        harness,
        "#define EXTRA {EXTRA}\n#define NREGS {}u",
        spec.decls.len()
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
    harness.push_str("static void set_regs(rl_ctx *c, const unsigned long long *r)\n{\n");
    for (i, d) in spec.decls.iter().enumerate() {
        let _ = writeln!(harness, "    c->{} = r[{i}];", d.name);
    }
    harness.push_str("}\nstatic void get_regs(const rl_ctx *c, unsigned long long *r)\n{\n");
    for (i, d) in spec.decls.iter().enumerate() {
        let _ = writeln!(harness, "    r[{i}] = c->{} & {:#x}ull;", d.name, mask(d));
    }
    harness.push_str("}\n");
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
    sources.push(rt().join(format!("cpus/{0}/{0}.c", spec.name)));
    let mut flags = base_flags(spec.name);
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

    let mut rng = Rng(0x5eed_0048 ^ spec.window as u64);
    let mut input = String::new();
    let mut want = Vec::new();
    let mut starts = Vec::new();
    for (k, (_, b)) in spec.cases.iter().enumerate() {
        for _ in 0..STATES {
            let seed = rng.next();
            let regs: Vec<u64> = spec.decls.iter().map(|d| rng.next() & mask(d)).collect();
            let _ = write!(input, "{k:x} {seed:x}");
            for r in &regs {
                let _ = write!(input, " {r:x}");
            }
            input.push('\n');
            want.push((k, expect(spec, b, seed, &regs)));
            starts.push((seed, regs));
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
        let (seed, regs) = &starts[i];
        let b = expect(spec, &broken, *seed, regs);
        assert_ne!(&b, w, "a broken tick changes the interpreter's result");
        caught += usize::from(!same(lines[i], &b));
    }
    assert!(caught > 0, "{}: no broken block was caught", spec.name);
    println!(
        "[{}-emit] control: {caught} broken blocks caught",
        spec.name
    );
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
    table
}

fn mcs48_spec() -> Spec {
    use relift_cpu_mcs48::{ENTRY, Group, Mcs48, Options, has_template, lift_bytes, regs};
    let r = |first, last, class| IoRange {
        first,
        last,
        read: class,
        write: class,
    };
    let map = IoMap {
        ranges: vec![r(0x0000, 0x10FF, AddrClass::Memory)],
        default: AddrClass::Device,
    };
    let opts = Options::new(map.clone());
    let fixed: Vec<(String, Block)> = (0..2u64)
        .map(|e| {
            let l = lift_bytes(&[0, 0], ENTRY + e, &opts).expect("an entry lifts");
            (format!("irq{e}"), l.block)
        })
        .collect();
    let ops: Vec<(String, u64)> = (0..=255u8)
        .filter(|op| has_template(Group::Base, *op))
        .map(|op| (format!("{op:02x}"), u64::from(op)))
        .collect();
    let rng = std::cell::RefCell::new(Rng(0x8048));
    let cases = place(
        fixed,
        &ops,
        &mut || rng.borrow_mut().next() & 0xFFF,
        &mut |op, pc| {
            let bytes = [op as u8, rng.borrow_mut().next() as u8];
            lift_bytes(&bytes, pc, &opts)
                .expect("a template lifts")
                .block
        },
    );
    Spec {
        name: "mcs48",
        machine: Machine::Mcs48,
        decls: &regs::DECLS,
        frontend: Box::new(Mcs48::new(map.clone())),
        map,
        window: 0x2000,
        cases,
        bus_c: MCS48_BUS,
    }
}

fn f8_spec() -> Spec {
    use relift_cpu_f8::{ENTRY, F8, Group, Options, has_template, lift_bytes, regs};
    let r = |first, last, class| IoRange {
        first,
        last,
        read: class,
        write: class,
    };
    let map = IoMap {
        ranges: vec![r(0x0000, 0x1_003F, AddrClass::Memory)],
        default: AddrClass::Device,
    };
    let opts = Options::new(map.clone());
    let l = lift_bytes(&[0, 0, 0], ENTRY, &opts).expect("the entry lifts");
    let fixed = vec![("irq0".to_string(), l.block)];
    let ops: Vec<(String, u64)> = (0..=255u8)
        .filter(|op| has_template(Group::Base, *op))
        .map(|op| (format!("{op:02x}"), u64::from(op)))
        .collect();
    let rng = std::cell::RefCell::new(Rng(0xF8));
    let cases = place(
        fixed,
        &ops,
        &mut || rng.borrow_mut().next() & 0xFFFF,
        &mut |op, pc| {
            let mut r = rng.borrow_mut();
            let bytes = [op as u8, r.next() as u8, r.next() as u8];
            lift_bytes(&bytes, pc, &opts)
                .expect("a template lifts")
                .block
        },
    );
    Spec {
        name: "f8",
        machine: Machine::F8,
        decls: &regs::DECLS,
        frontend: Box::new(F8::new(map.clone())),
        map,
        window: 0x1_0300,
        cases,
        bus_c: F8_BUS,
    }
}

#[test]
fn every_mcs48_and_f8_template_matches_the_interpreter_as_emitted_c() {
    let Some(cc) = compiler() else {
        relift_build::skip_test("no clang or zig on PATH");
        return;
    };
    let started = std::time::Instant::now();
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR"))
        .join(format!("mcs48-f8-emit-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    let core = core_objs(&cc, &dir);
    let mut failing = Vec::new();
    for spec in [mcs48_spec(), f8_spec()] {
        let table = check(&spec, &cc, &core, &dir);
        let (mut runs, mut pass, mut all) = (0, 0, 0);
        for (key, (n, p, first)) in &table {
            runs += n;
            pass += p;
            if n == p {
                all += 1;
            } else {
                failing.push(format!("{} {key}: {p}/{n}\n{first}", spec.name));
            }
        }
        println!(
            "[{}-emit] {pass}/{runs} runs, {all} of {} templates all pass",
            spec.name,
            table.len()
        );
    }
    let _ = std::fs::remove_dir_all(&dir);
    println!(
        "[mcs48-f8-emit] done in {:.1} s",
        started.elapsed().as_secs_f64()
    );
    for f in failing.iter().take(40) {
        println!("{f}");
    }
    assert!(failing.is_empty(), "{} templates fail", failing.len());
}
