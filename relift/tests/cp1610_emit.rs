//! Every template of the CP1610 lifter as emitted C against the IR
//! interpreter. Each template (every decle, the forms after SDBD, the jump
//! forms and both entries) is lifted at random addresses with random
//! operand words, every block is emitted as a function of its own with the
//! real emitter, and the C is compiled with the runtime's core and the CPU
//! layer (`runtime/cpus/cp1610`): memory is the layer's word window, the
//! device addresses reach the layer's word bus device through the
//! scheduler, BEXT, TCI and SIN reach the machine's pins and misses go to
//! the layer's miss hook. Each function runs from random initial states
//! (every register slot and the whole window), and the same states run
//! through `relift_ir::interp`. Every register, the changed bytes of the
//! window, the cycle count, the exit target, the pins and the ordered
//! device accesses (address, value, direction and cycle) must match. The
//! exit target of a return is not compared: the C returns to its caller.
//! A template that always continues at its own address (DECR R7, a branch
//! to itself) is entered at another address of its own, so it runs one step
//! and its exit, its own address, reaches the miss hook.
//!
//! A control lengthens the first tick of every block in the interpreter's
//! first run of it, and the C must disagree with that result.
//!
//! The C compiles in a pool of at most four compiler processes. Skipped
//! with a note when neither clang nor zig is on `PATH`.

use std::cell::RefCell;
use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;
use std::path::{Path, PathBuf};
use std::rc::Rc;

use relift_cpu_cp1610::{
    BEXT, Cp1610, DBD, ENTRY, Group, HLT, Options, SIN, TCI, lift::has_template, lift_words, regs,
};
use relift_emit::{Function, Insn, Options as EmitOptions, emit};
use relift_guest::Frontend;
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, Block, Flow, IoMap, IoRange, Next, Op, RegDecl};

const DEVICE: u64 = 0xC000;
const VARIANTS: u64 = 2;
const STATES: u64 = 8;
const POOL: usize = 4;
const BEXT_LINES: u16 = 0x5A3C;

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

fn base(seed: u64, i: u64) -> u8 {
    ((i.wrapping_mul(0x9e37_79b9_7f4a_7c15) ^ seed).wrapping_mul(0xbf58_476d_1ce4_e5b9) >> 56) as u8
}

fn dev_word(addr: u64, t: u64) -> u16 {
    (addr.wrapping_mul(31).wrapping_add(t.wrapping_mul(7)) >> 1) as u16
}

/// The window as the C sees it: the word at address a in bytes 2a and
/// 2a + 1, the bytes not written given by [`base`].
struct WordMem {
    seed: u64,
    written: BTreeMap<u64, u8>,
}

impl WordMem {
    fn byte(&self, i: u64) -> u8 {
        self.written
            .get(&i)
            .copied()
            .unwrap_or_else(|| base(self.seed, i))
    }
}

impl GuestMemory for WordMem {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let at = 2 * (addr & 0xFFFF);
        for (i, b) in buf.iter_mut().enumerate() {
            *b = self.byte(at + i as u64);
        }
        Ok(())
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let at = 2 * (addr & 0xFFFF);
        for (i, b) in data.iter().enumerate() {
            self.written.insert(at + i as u64, *b);
        }
        Ok(())
    }
}

#[derive(Default)]
struct Bus {
    clock: u64,
    log: Vec<(u64, u64, u64)>,
}

struct Dev<'a> {
    map: &'a IoMap,
    bus: Rc<RefCell<Bus>>,
}

impl Devices for Dev<'_> {
    fn tick(&mut self, cycles: u64) {
        self.bus.borrow_mut().clock += cycles;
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
        let mut b = self.bus.borrow_mut();
        let v = dev_word(addr, b.clock);
        buf[..2].copy_from_slice(&v.to_le_bytes());
        let t = b.clock;
        b.log.push((addr, u64::from(v), t));
        Ok(())
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut b = self.bus.borrow_mut();
        let v = u16::from_le_bytes([data[0], data[1]]);
        let t = b.clock;
        b.log.push((0x1_0000 | addr, u64::from(v), t));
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

struct Pins {
    bus: Rc<RefCell<Bus>>,
    halt: bool,
}

impl Intrinsics for Pins {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        let mut b = self.bus.borrow_mut();
        let t = b.clock;
        match name {
            HLT => self.halt = true,
            TCI => b.log.push((0x2_0000, 0, t)),
            SIN => b.log.push((0x2_0001, 0, t)),
            BEXT => return Ok(u128::from((BEXT_LINES >> (args[0] & 15)) & 1)),
            _ => return Err(Error::UnknownIntrinsic(name)),
        }
        Ok(0)
    }
}

const HEAD: &str = r#"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <stdint.h>
#include <relift/cp1610/abi.h>
#include <cp1610.h>
#define MAX_LOG 64
static uint64_t t0;
static uint64_t logs[MAX_LOG][3];
static unsigned nlog;
static rl_ctx *ctx;
static uint64_t now(void) { return ctx->time.deadline - (uint64_t)ctx->time.budget; }
static void note(uint64_t a, uint64_t v, uint64_t t)
{
    if (nlog < MAX_LOG) { logs[nlog][0] = a; logs[nlog][1] = v; logs[nlog][2] = t; nlog++; }
}
static uint16_t dev_word(uint64_t a, uint64_t t) { return (uint16_t)((a * 31u + t * 7u) >> 1); }
static uint16_t b_read(void *o, uint16_t a, uint64_t when)
{
    (void)o;
    uint16_t v = dev_word(a, when - t0);
    note(a, v, when - t0);
    return v;
}
static void b_write(void *o, uint16_t a, uint16_t v, uint64_t when) { (void)o; note(0x10000u | a, v, when - t0); }
static uint8_t p_bext(void *o, uint8_t line) { (void)o; return (uint8_t)((BEXT_LINES >> (line & 15u)) & 1u); }
static void p_tci(void *o) { (void)o; note(0x20000u, 0, now() - t0); }
static void p_sin(void *o) { (void)o; note(0x20001u, 0, now() - t0); }
static const rl_cp1610_bus bus = {.read = b_read, .write = b_write};
static const rl_cp1610_ints pins = {.bext = p_bext, .tci = p_tci, .sin = p_sin};
static rl_cp1610_bus_device busdev;
"#;

const MAIN: &str = r#"
static const rl_guest_desc guest = {.name = "emit-check", .page_size = 0x1000, .address_bits = 18, .tick_hz = 1000000};
static uint8_t *buf;
static int missed;
static uint64_t miss;

static uint64_t on_miss(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    if (!missed) { missed = 1; miss = c->target; }
    return RL_OK;
}

static uint8_t base(uint64_t seed, uint64_t i)
{
    return (uint8_t)(((i * UINT64_C(0x9e3779b97f4a7c15)) ^ seed) * UINT64_C(0xbf58476d1ce4e5b9) >> 56);
}

int main(void)
{
    buf = calloc(1, RL_CP1610_WINDOW);
    if (!buf || rl_core_init(&guest, rl_cp1610_cpu()) != 0) return 10;
    rl_units_reset();
    struct rl_thread *t = rl_thread_alloc();
    rl_sched *sched = rl_sched_create(NULL);
    rl_sched_cpu *k = sched ? rl_sched_add_cpu(sched, 1) : NULL;
    if (!t || !k || rl_cp1610_attach(k, t, &pins) != 0) return 11;
    if (rl_cp1610_bus_map(sched, &busdev, &bus, DEVICE, 0x10000u - DEVICE) != 0) return 12;
    rl_cp1610_set_miss(on_miss);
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
        ctx->halt = 0;
        for (size_t i = 0; i < RL_CP1610_WINDOW; i++) buf[i] = base(seed, i);
        nlog = 0;
        missed = 0;
        miss = 0;
        t0 = now();
        uint64_t rc = cases[idx](ctx, buf);
        uint64_t spent = now() - t0;
        get_regs(ctx, r);
        printf("%llx", (unsigned long long)rc);
        for (unsigned i = 0; i < NREGS; i++) printf(" %llx", r[i]);
        uint64_t h = UINT64_C(0xcbf29ce484222325);
        unsigned changed = 0;
        for (size_t i = 0; i < RL_CP1610_WINDOW; i++) {
            if (buf[i] == base(seed, i)) continue;
            changed++;
            h = (h ^ i) * UINT64_C(0x100000001b3);
            h = (h ^ buf[i]) * UINT64_C(0x100000001b3);
        }
        printf(" c%" PRIx64 " m%x:%016" PRIx64 " x%" PRIx64 " h%u n%u", spent, changed, h, missed ? miss : UINT64_MAX,
               ctx->halt != 0, nlog);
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

const CHILD_TIMEOUT: std::time::Duration = std::time::Duration::from_secs(120);

fn drain(
    mut pipe: impl std::io::Read + Send + 'static,
) -> std::sync::mpsc::Receiver<std::io::Result<Vec<u8>>> {
    let (send, recv) = std::sync::mpsc::sync_channel(1);
    std::thread::spawn(move || {
        let mut bytes = Vec::new();
        let result = pipe.read_to_end(&mut bytes).map(|_| bytes);
        let _ = send.send(result);
    });
    recv
}

fn child_output(
    command: &mut std::process::Command,
    timeout: std::time::Duration,
) -> std::io::Result<std::process::Output> {
    use std::io::{Error, ErrorKind};
    use std::process::{Output, Stdio};
    use std::sync::mpsc::RecvTimeoutError;
    use std::time::{Duration, Instant};

    #[cfg(unix)]
    {
        use std::os::unix::process::CommandExt;
        command.process_group(0);
    }

    let started = Instant::now();
    let remaining = || timeout.saturating_sub(started.elapsed());
    let label = format!("{command:?}");
    let expired = || Error::new(ErrorKind::TimedOut, format!("{label} exceeded {timeout:?}"));
    let mut child = command
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()?;
    let stdout = drain(child.stdout.take().expect("stdout is piped"));
    let stderr = drain(child.stderr.take().expect("stderr is piped"));
    let receive = |pipe: std::sync::mpsc::Receiver<std::io::Result<Vec<u8>>>| {
        pipe.recv_timeout(remaining()).map_err(|err| match err {
            RecvTimeoutError::Timeout => expired(),
            RecvTimeoutError::Disconnected => Error::other("output reader disconnected"),
        })?
    };
    let result = (|| {
        let status = loop {
            if let Some(status) = child.try_wait()? {
                break status;
            }
            let left = remaining();
            if left.is_zero() {
                return Err(expired());
            }
            std::thread::sleep(left.min(Duration::from_millis(10)));
        };
        Ok(Output {
            status,
            stdout: receive(stdout)?,
            stderr: receive(stderr)?,
        })
    })();
    if result.is_err() {
        #[cfg(unix)]
        if let Some(group) = rustix::process::Pid::from_raw(child.id() as i32) {
            let _ = rustix::process::kill_process_group(group, rustix::process::Signal::KILL);
        }
        if child.try_wait()?.is_none() {
            if let Err(err) = child.kill()
                && child.try_wait()?.is_none()
            {
                return Err(err);
            }
            child.wait()?;
        }
    }
    result
}

#[test]
fn child_that_never_exits_reaches_its_deadline() {
    const MARKER: &str = "RELIFT_CP1610_DEADLINE_CHILD";
    if let Some(marker) = std::env::var_os(MARKER) {
        relift_cache::write_if_changed(Path::new(&marker), b"ready").unwrap();
        loop {
            std::thread::park();
        }
    }
    let root = Path::new(env!("CARGO_TARGET_TMPDIR"));
    std::fs::create_dir_all(root).unwrap();
    let marker = root.join(format!("cp1610-deadline-{}", std::process::id()));
    let _ = std::fs::remove_file(&marker);
    let err = child_output(
        relift_proc::command(std::env::current_exe().unwrap())
            .args(["--exact", "child_that_never_exits_reaches_its_deadline"])
            .env(MARKER, &marker),
        std::time::Duration::from_secs(3),
    )
    .expect_err("an infinite child must time out");
    assert_eq!(err.kind(), std::io::ErrorKind::TimedOut);
    assert_eq!(std::fs::read(&marker).unwrap(), b"ready");
    std::fs::remove_file(marker).unwrap();
}

#[cfg(unix)]
#[test]
fn inherited_pipes_do_not_extend_the_deadline() {
    let err = child_output(
        relift_proc::command("sh").args(["-c", "printf ready; sleep 15 &"]),
        std::time::Duration::from_secs(1),
    )
    .expect_err("an inherited output pipe must reach the deadline");
    assert_eq!(err.kind(), std::io::ErrorKind::TimedOut);
}

fn run_cc(cc: &(PathBuf, Vec<String>), args: &[String]) {
    let out = child_output(
        relift_proc::command(&cc.0)
            .args(&cc.1)
            .args(args)
            .stdin(std::process::Stdio::null()),
        CHILD_TIMEOUT,
    )
    .unwrap_or_else(|e| panic!("the C compiler failed: {e}"));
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

fn flags(cc: &(PathBuf, Vec<String>)) -> Vec<String> {
    let rt = rt();
    let mut f: Vec<String> = vec![
        "-std=gnu11".into(),
        "-O0".into(),
        "-w".into(),
        "-D_GNU_SOURCE".into(),
        "-DRL_BUILDING_RUNTIME".into(),
        format!("-I{}", rt.join("core/include").display()),
        format!("-I{}", rt.join("core").display()),
        format!("-I{}", rt.join("cpus/cp1610/include").display()),
        format!("-I{}", rt.join("cpus/cp1610").display()),
    ];
    if cfg!(target_arch = "x86_64") {
        f.push("-mcx16".into());
    }
    if cc.0.ends_with("zig") {
        f.push("-fno-sanitize=undefined".into());
    }
    f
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

fn map() -> IoMap {
    IoMap {
        ranges: vec![IoRange {
            first: 0,
            last: DEVICE - 1,
            read: AddrClass::Memory,
            write: AddrClass::Memory,
        }],
        default: AddrClass::Device,
    }
}

/// The template keys with their blocks: each template at [`VARIANTS`]
/// unique addresses, no constant target of any case at an entry (the
/// emitter would call that case by name), sorted by entry.
fn cases(opts: &Options) -> Vec<(String, Block)> {
    let mut rng = Rng(0xC1610);
    let mut cases: Vec<(String, Block)> = (0..2u64)
        .map(|e| {
            let l = lift_words(&[0; 3], ENTRY + e, opts).expect("an entry lifts");
            (format!("entry{e}"), l.block)
        })
        .collect();
    let mut ops: Vec<(String, Group, u16)> = Vec::new();
    for code in 0..0x400u16 {
        if has_template(Group::Base, code) {
            ops.push((format!("{code:03x}"), Group::Base, code));
        }
    }
    for code in 0x280..0x400u16 {
        if has_template(Group::Double, code) {
            ops.push((format!("sdbd {code:03x}"), Group::Double, code));
        }
    }
    for code in 0..16u16 {
        if has_template(Group::Jump, code) {
            ops.push((format!("jump {code:x}"), Group::Jump, code));
        }
    }
    let mut used: BTreeSet<u64> = cases.iter().map(|(_, b)| b.pc).collect();
    let mut aimed: BTreeSet<u64> = cases.iter().flat_map(|(_, b)| targets(b)).collect();
    let (mut placed, mut selfish) = (0u64, 0u64);
    for (key, group, code) in &ops {
        for _ in 0..VARIANTS {
            for attempt in 0.. {
                assert!(attempt < 4096, "{key}: no free address after 4096 tries");
                let real = rng.next() & 0xFFFF;
                let pc = if *group == Group::Double {
                    DBD | real
                } else {
                    real
                };
                if used.contains(&pc) || aimed.contains(&pc) {
                    continue;
                }
                let (w1, w2) = (rng.next() as u16, rng.next() as u16);
                let words = match group {
                    Group::Jump => [0x004, (w1 & !0x303) | ((code & 0xC) << 6) | (code & 3), w2],
                    _ => [*code, w1, w2],
                };
                let mut b = lift_words(&words, pc, opts)
                    .expect("a template lifts")
                    .block;
                let t = targets(&b);
                if t.iter().any(|x| used.contains(x)) {
                    continue;
                }
                if t.contains(&pc) {
                    let own = loop {
                        let q = (pc & !0xFFFF) | (rng.next() & 0xFFFF);
                        if q != pc && !used.contains(&q) && !aimed.contains(&q) {
                            break q;
                        }
                    };
                    b.pc = own;
                    used.insert(own);
                    aimed.insert(pc);
                    aimed.extend(t);
                    selfish += 1;
                    cases.push((key.clone(), b));
                    break;
                }
                used.insert(pc);
                aimed.extend(t);
                placed += 1;
                cases.push((key.clone(), b));
                break;
            }
        }
    }
    let total = ops.len() as u64 * VARIANTS;
    println!(
        "[cp1610-emit] {} templates and 2 entries: {placed} placed runs, {selfish} runs of a template that continues at itself (entered at an address of its own, one step, the exit must be its own address), {total} in all",
        ops.len()
    );
    assert_eq!(placed + selfish, total, "every template is covered");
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

/// What a run left, as the harness prints it.
fn expect(map: &IoMap, block: &Block, seed: u64, start: &[u64]) -> String {
    let decls = &regs::DECLS;
    let mut st = State::new(decls.len());
    for (i, r) in start.iter().enumerate() {
        st.regs[i] = u128::from(*r);
    }
    let mut mem = WordMem {
        seed,
        written: BTreeMap::new(),
    };
    let bus = Rc::new(RefCell::new(Bus::default()));
    let mut dev = Dev {
        map,
        bus: bus.clone(),
    };
    let mut pins = Pins {
        bus: bus.clone(),
        halt: false,
    };
    let out = match interp::run_verified(block, &mut st, &mut mem, &mut pins, &mut dev) {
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
    let mut h = 0xcbf2_9ce4_8422_2325u64;
    let mut changed = 0u32;
    for (i, v) in &mem.written {
        if *v == base(seed, *i) {
            continue;
        }
        changed += 1;
        h = (h ^ i).wrapping_mul(0x0100_0000_01b3);
        h = (h ^ u64::from(*v)).wrapping_mul(0x0100_0000_01b3);
    }
    let b = bus.borrow();
    let _ = write!(
        s,
        " c{:x} m{changed:x}:{h:016x} x{next} h{} n{}",
        b.clock,
        u8::from(pins.halt),
        b.log.len()
    );
    for (a, v, t) in &b.log {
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

#[test]
fn every_cp1610_template_matches_the_interpreter_as_emitted_c() {
    let Some(cc) = compiler() else {
        relift_build::skip_test("no clang or zig on PATH");
        return;
    };
    let started = std::time::Instant::now();
    let dir =
        Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("cp1610-emit-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    let map = map();
    let opts = Options::new(map.clone());
    let cases = cases(&opts);
    println!(
        "[cp1610-emit] placed at {:.1} s",
        started.elapsed().as_secs_f64()
    );
    let frontend = Cp1610::new(map.clone());
    let decls = &regs::DECLS;
    let fns: Vec<Function<'_>> = cases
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
        &frontend as &dyn Frontend,
        &fns,
        &[],
        &EmitOptions {
            io_map: map.clone(),
            unit_symbol: "cp1610_unit".to_string(),
            ..EmitOptions::default()
        },
    );
    assert_eq!(out.undefined, 0, "every block is expressed");
    println!(
        "[cp1610-emit] emitted at {:.1} s",
        started.elapsed().as_secs_f64()
    );
    let mut harness = String::new();
    let _ = writeln!(
        harness,
        "#define DEVICE {DEVICE:#x}u\n#define BEXT_LINES {BEXT_LINES:#x}u\n#define NREGS {}u",
        decls.len()
    );
    harness.push_str(HEAD);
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
    for (i, d) in decls.iter().enumerate() {
        let _ = writeln!(harness, "    c->{} = r[{i}];", d.name);
    }
    harness.push_str("}\nstatic void get_regs(const rl_ctx *c, unsigned long long *r)\n{\n");
    for (i, d) in decls.iter().enumerate() {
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
    sources.push(rt().join("cpus/cp1610/cp1610.c"));
    let mut core: Vec<PathBuf> = std::fs::read_dir(rt().join("core"))
        .expect("lists the core")
        .map(|e| e.expect("entry").path())
        .filter(|p| matches!(p.extension().and_then(|e| e.to_str()), Some("c" | "S")))
        .collect();
    core.sort();
    sources.extend(core);
    let mut fl = flags(&cc);
    fl.push(format!("-I{}", dir.display()));
    let jobs: Vec<(PathBuf, PathBuf, Vec<String>)> = sources
        .iter()
        .enumerate()
        .map(|(i, s)| (s.clone(), dir.join(format!("o{i}.o")), fl.clone()))
        .collect();
    println!(
        "[cp1610-emit] {} compiles, at most {POOL} at once",
        jobs.len()
    );
    compile_all(&cc, &jobs);
    println!(
        "[cp1610-emit] objects built at {:.1} s",
        started.elapsed().as_secs_f64()
    );
    let exe = dir.join("harness");
    let mut a: Vec<String> = jobs.iter().map(|j| j.1.display().to_string()).collect();
    a.extend([
        "-lm".into(),
        "-lpthread".into(),
        "-o".into(),
        exe.display().to_string(),
    ]);
    run_cc(&cc, &a);
    println!(
        "[cp1610-emit] {} cases compiled in {:.1} s",
        cases.len(),
        started.elapsed().as_secs_f64()
    );

    let mut rng = Rng(0x5eed_1610);
    let mut input = String::new();
    let mut want = Vec::new();
    let mut starts = Vec::new();
    for (k, (_, b)) in cases.iter().enumerate() {
        for _ in 0..STATES {
            let seed = rng.next();
            let start: Vec<u64> = decls.iter().map(|d| rng.next() & mask(d)).collect();
            let _ = write!(input, "{k:x} {seed:x}");
            for r in &start {
                let _ = write!(input, " {r:x}");
            }
            input.push('\n');
            want.push((k, expect(&map, b, seed, &start)));
            starts.push((seed, start));
        }
    }
    relift_cache::write_if_changed(&dir.join("in.txt"), input.as_bytes()).expect("writes");
    let run = child_output(
        relift_proc::command(&exe).stdin(std::fs::File::open(dir.join("in.txt")).expect("opens")),
        CHILD_TIMEOUT,
    )
    .unwrap_or_else(|e| panic!("the CP1610 harness failed: {e}"));
    let got = String::from_utf8_lossy(&run.stdout).to_string();
    println!(
        "[cp1610-emit] harness ran in {:.1} s",
        started.elapsed().as_secs_f64()
    );
    assert!(
        run.status.success(),
        "cp1610 harness: {}\n{}",
        run.status,
        String::from_utf8_lossy(&run.stderr)
    );
    let lines: Vec<&str> = got.lines().collect();
    assert_eq!(lines.len(), want.len(), "one line per run");
    let mut caught = 0;
    for (i, (k, w)) in want.iter().enumerate().step_by(STATES as usize) {
        let Some(broken) = broken(&cases[*k].1) else {
            continue;
        };
        let (seed, start) = &starts[i];
        let b = expect(&map, &broken, *seed, start);
        assert_ne!(&b, w, "a broken tick changes the interpreter's result");
        caught += usize::from(!same(lines[i], &b));
    }
    assert!(caught > 0, "no broken block was caught");
    println!("[cp1610-emit] control: {caught} broken blocks caught");
    let mut table: BTreeMap<String, (u64, u64, String)> = BTreeMap::new();
    for ((k, w), g) in want.iter().zip(&lines) {
        let row = table.entry(cases[*k].0.clone()).or_default();
        row.0 += 1;
        if same(g, w) {
            row.1 += 1;
        } else if row.2.is_empty() {
            row.2 = format!("got  {g}\nwant {w}");
        }
    }
    let _ = std::fs::remove_dir_all(&dir);
    let (mut runs, mut pass, mut all) = (0, 0, 0);
    let mut failing = Vec::new();
    for (key, (n, p, first)) in &table {
        runs += n;
        pass += p;
        if n == p {
            all += 1;
        } else {
            failing.push(format!("{key}: {p}/{n}\n{first}"));
        }
    }
    println!(
        "[cp1610-emit] {pass}/{runs} runs, {all} of {} templates all pass, done in {:.1} s",
        table.len(),
        started.elapsed().as_secs_f64()
    );
    for f in failing.iter().take(40) {
        println!("{f}");
    }
    assert!(failing.is_empty(), "{} templates fail", failing.len());
}
