//! A known-answer test of the 68000 frontend as emitted C: small programs
//! of our own words (no test data of anyone else's) found by recursive
//! descent, lifted with `relift-cpu-m68k`, emitted as C, linked with the
//! runtime's core and 68000 layer and run natively. The registers, SR,
//! clock and a hash of memory after each phase must equal those of the
//! same blocks run on the `relift-ir` interpreter.
//!
//! The programs run arithmetic, shifts by a register, a `DBRA` loop with
//! `MULU`, a `BSR` subroutine, `MOVEM` to and from the stack, `DIVU`,
//! `TAS`, `TRAP #0`, a divide by zero and an odd-address read (exception
//! sites whose handlers `RTE`), and then an autovector interrupt entry
//! block. Skipped with a note when neither clang nor zig is on `PATH`.

use std::cell::RefCell;
use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::fmt::Write as _;
use std::path::{Path, PathBuf};
use std::rc::Rc;

use relift_cpu_m68k::lift::rt::{SITE, XSITE};
use relift_cpu_m68k::{
    HALT, M68k, Options, TAS, autovector, lift_bytes, regs, site_addr, xsite_addr,
};
use relift_emit::{Function, Insn, Options as EmitOptions, emit};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{Block, Flow, IoMap, Next, Op};

/// Where the first phase returns to: no code, the end of the run.
const SENTINEL: u32 = 0xDE_AD00;
const MAIN: u32 = 0x1000;
const SUB: u32 = 0x1400;
const CONT: u32 = 0x1500;
const H_AE: u32 = 0x1800;
const H_DIV: u32 = 0x1840;
const H_TRAP: u32 = 0x1880;
const H_IRQ: u32 = 0x18C0;
const IRQ_LEVEL: u8 = 3;
const IMAGE: usize = 0x3000;

fn put(mem: &mut [u8], at: u32, words: &[u16]) {
    for (i, w) in words.iter().enumerate() {
        let a = at as usize + 2 * i;
        mem[a..a + 2].copy_from_slice(&w.to_be_bytes());
    }
}

fn put32(mem: &mut [u8], at: u32, v: u32) {
    mem[at as usize..at as usize + 4].copy_from_slice(&v.to_be_bytes());
}

/// The program: the vectors, the main routine and its handlers. Each
/// routine ends in a `BRA.s` to itself that never runs: a block that takes a
/// double fault exits to the halt or to the next word, and the barrier keeps
/// discovery from walking the empty memory after the routine.
fn image() -> Vec<u8> {
    let mut m = vec![0u8; 1 << 24];
    put32(&mut m, 3 * 4, H_AE);
    put32(&mut m, 5 * 4, H_DIV);
    put32(&mut m, 32 * 4, H_TRAP);
    put32(&mut m, (24 + u32::from(IRQ_LEVEL)) * 4, H_IRQ);
    let main: Vec<(&str, Vec<u16>)> = vec![
        ("moveq #5,d0", vec![0x7005]),
        ("moveq #3,d1", vec![0x7203]),
        ("add.l d1,d0", vec![0xD081]),
        ("move.l d0,d2", vec![0x2400]),
        ("lsl.l #2,d2", vec![0xE58A]),
        ("lea $2000.w,a0", vec![0x41F8, 0x2000]),
        ("move.l d0,(a0)+", vec![0x20C0]),
        ("bsr.w sub", vec![0x6100, 0]),
        ("move.w d1,(a0)+", vec![0x30C1]),
        ("lsl.l d1,d0", vec![0xE3A8]),
        ("cmp.w #8,d0", vec![0xB07C, 0x0008]),
        ("bne.s +2", vec![0x6602]),
        ("moveq #0x55,d5", vec![0x7A55]),
        ("movem.l d0-d1,-(a7)", vec![0x48E7, 0xC000]),
        ("moveq #9,d3", vec![0x7609]),
        ("add.l d3,d4", vec![0xD883]),
        ("mulu.w d1,d4", vec![0xC8C1]),
        ("dbra d3,-6", vec![0x51CB, 0xFFFA]),
        ("movem.l (a7)+,d0-d1", vec![0x4CDF, 0x0003]),
        ("divu.w d1,d0", vec![0x80C1]),
        ("trap #0", vec![0x4E40]),
        ("moveq #0,d7", vec![0x7E00]),
        ("divu.w d7,d7", vec![0x8EC7]),
        ("tas (a0)", vec![0x4AD0]),
        ("movea.l a0,a1", vec![0x2248]),
        ("addq.l #1,a1", vec![0x5289]),
        ("move.w (a1),d0", vec![0x3011]),
    ];
    let mut at = MAIN;
    for (what, w) in &main {
        let mut w = w.clone();
        if *what == "bsr.w sub" {
            w[1] = SUB.wrapping_sub(at + 2) as u16;
        }
        put(&mut m, at, &w);
        at += 2 * w.len() as u32;
    }
    assert!(at <= SUB);
    put(&mut m, SUB, &[0x4844, 0x4E75, 0x60FE]);
    put(&mut m, CONT, &[0x4E71, 0x4E75, 0x60FE]);
    put(
        &mut m,
        H_AE,
        &[
            0x2F7C,
            (CONT >> 16) as u16,
            CONT as u16,
            0x000A,
            0x508F,
            0x4E73,
            0x60FE,
        ],
    );
    put(&mut m, H_DIV, &[0x7C2A, 0x4E73, 0x60FE]);
    put(&mut m, H_TRAP, &[0x5286, 0x4E73, 0x60FE]);
    put(&mut m, H_IRQ, &[0x5287, 0x4E73, 0x60FE]);
    m
}

fn bytes_at(mem: &[u8], key: u64) -> Vec<u8> {
    let a = (key & 0xFF_FFFF) as usize;
    mem[a..a + 10].to_vec()
}

/// Every block reachable from `roots`: both ways of a branch, the
/// instruction after a call, every exception site's block; blocks joined
/// by jumps would share a function, but each block is emitted as a function
/// of its own, so every transfer goes through the emitter's dispatch. The targets of
/// site and entry blocks are entries: the runtime runs those blocks.
fn discover(mem: &[u8], roots: &[u64], opts: &Options) -> Vec<(Vec<u64>, BTreeMap<u64, Block>)> {
    let mut blocks: BTreeMap<u64, Block> = BTreeMap::new();
    let mut work: Vec<u64> = roots.to_vec();
    let mut from: HashMap<u64, u64> = HashMap::new();
    while let Some(key) = work.pop() {
        if blocks.contains_key(&key) || key == u64::from(SENTINEL) || key == HALT {
            continue;
        }
        if key >> 24 == 0 && key as usize >= IMAGE {
            let mut chain = vec![key];
            while let Some(f) = from.get(chain.last().expect("nonempty")) {
                if chain.contains(f) || chain.len() > 4000 {
                    break;
                }
                chain.push(*f);
            }
            let tail: Vec<String> = chain
                .iter()
                .rev()
                .take(12)
                .map(|a| format!("{a:#x}"))
                .collect();
            panic!(
                "{key:#x} is outside the program, reached by {}",
                tail.join(" -> ")
            );
        }
        let l = lift_bytes(&bytes_at(mem, key), key, opts)
            .unwrap_or_else(|e| panic!("{key:#x} lifts: {e}"));
        let before = work.len();
        for i in &l.block.insts {
            if let Op::Guard(_, code) = i.op {
                let to = if code >= XSITE {
                    xsite_addr(key, code - XSITE)
                } else {
                    assert!(code >= SITE, "guard {code:#x}");
                    site_addr(key, code - SITE)
                };
                work.push(to);
            }
        }
        let targets: Vec<u64> = match l.block.exit.next {
            Next::Const(n) => vec![n],
            Next::Select {
                taken, not_taken, ..
            } => vec![taken, not_taken],
            Next::Dynamic(_) => Vec::new(),
        };
        work.extend(&targets);
        if let Flow::Call { ret } = l.block.exit.flow {
            work.push(ret);
        }
        for t in &work[before.min(work.len())..] {
            from.entry(*t).or_insert(key);
        }
        blocks.insert(key, l.block);
    }
    let mut out = Vec::new();
    for (k, b) in blocks {
        out.push((vec![k], BTreeMap::from([(k, b)])));
    }
    out
}

#[derive(Clone)]
struct Ram(Rc<RefCell<Vec<u8>>>);

impl GuestMemory for Ram {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let m = self.0.borrow();
        for (k, b) in buf.iter_mut().enumerate() {
            *b = m[(addr as usize + k) & 0xFF_FFFF];
        }
        Ok(())
    }
    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut m = self.0.borrow_mut();
        for (k, b) in data.iter().enumerate() {
            m[(addr as usize + k) & 0xFF_FFFF] = *b;
        }
        Ok(())
    }
}

struct Clock(IoMap, u64);

impl Devices for Clock {
    fn tick(&mut self, cycles: u64) {
        self.1 += cycles;
    }
    fn map(&self) -> &IoMap {
        &self.0
    }
    fn io_read(
        &mut self,
        mem: &mut dyn GuestMemory,
        addr: u64,
        buf: &mut [u8],
    ) -> Result<(), Fault> {
        mem.read(addr, buf)
    }
    fn io_write(&mut self, mem: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        mem.write(addr, data)
    }
    fn sync(
        &mut self,
        _state: &mut State,
        _mem: &mut dyn GuestMemory,
        _next: u64,
    ) -> Result<Option<u64>, Error> {
        Ok(None)
    }
}

struct Tas(Ram);

impl Intrinsics for Tas {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        assert_eq!(name, TAS, "only TAS runs here");
        let a = args[0] as usize & 0xFF_FFFF;
        let mut m = self.0.0.borrow_mut();
        let v = m[a];
        m[a] = v | 0x80;
        Ok(u128::from(v))
    }
}

fn fnv(mem: &[u8]) -> u64 {
    mem.iter().fold(0xCBF2_9CE4_8422_2325u64, |h, b| {
        (h ^ u64::from(*b)).wrapping_mul(0x0100_0000_01B3)
    })
}

fn line(s: &State, mem: &[u8], cycles: u64) -> String {
    let r = |x: relift_ir::Reg| s.regs[usize::from(x.0)] as u32;
    let mut out = String::new();
    for k in 0..8 {
        let _ = write!(out, "d{k} {:08x} ", r(regs::dreg(k)));
    }
    for k in 0..7 {
        let _ = write!(out, "a{k} {:08x} ", r(regs::areg(k)));
    }
    let _ = write!(
        out,
        "usp {:08x} isp {:08x} sr {:04x} cyc {cycles} mem {:016x}",
        r(regs::USP),
        r(regs::ISP),
        regs::sr(&s.regs),
        fnv(&mem[..0x10000])
    );
    out
}

/// Runs the blocks on the IR interpreter from `pc` until the sentinel,
/// following each site guard to its block as the runtime does.
fn interpret(all: &BTreeMap<u64, Block>, s: &mut State, ram: &Ram, clock: &mut Clock, pc: u64) {
    let mut at = pc;
    let mut steps = 0;
    while at != u64::from(SENTINEL) {
        steps += 1;
        assert!(steps < 100_000, "runs away");
        let block = all
            .get(&at)
            .unwrap_or_else(|| panic!("no block at {at:#x}"));
        let mut mem = ram.clone();
        let o = interp::run_with(block, s, &mut mem, &mut Tas(ram.clone()), clock)
            .unwrap_or_else(|e| panic!("{at:#x}: {e}"));
        at = match o.flow {
            Flow::Trap(c) if (XSITE..XSITE + 0x100).contains(&c) => xsite_addr(at, c - XSITE),
            Flow::Trap(c) if (SITE..XSITE).contains(&c) => site_addr(at, c - SITE),
            _ => o.next,
        };
    }
}

fn reference(mem: &[u8], all: &BTreeMap<u64, Block>) -> String {
    let ram = Ram(Rc::new(RefCell::new(mem.to_vec())));
    let mut s = State::new(regs::file().len());
    regs::set_sr(&mut s.regs, 0x2700);
    s.regs[usize::from(regs::ISP.0)] = 0x7FFC;
    put32(&mut ram.0.borrow_mut(), 0x7FFC, SENTINEL);
    let mut clock = Clock(IoMap::memory(), 0);
    interpret(all, &mut s, &ram, &mut clock, u64::from(MAIN));
    let one = line(&s, &ram.0.borrow(), clock.1);
    s.regs[usize::from(regs::RET.0)] = u128::from(SENTINEL);
    s.regs[usize::from(regs::LEVEL.0)] = u128::from(IRQ_LEVEL);
    interpret(all, &mut s, &ram, &mut clock, autovector(IRQ_LEVEL));
    let two = line(&s, &ram.0.borrow(), clock.1);
    format!("{one}\n{two}\n")
}

const MACHINE: &str = r#"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <relift/m68k/abi.h>
#include <m68k.h>

extern const rl_unit m68k_unit;
/*DATA*/

static const rl_guest_desc guest = {.name = "kat", .page_size = 0x1000, .address_bits = 34, .tick_hz = 7670454};

static uint64_t fnv(const uint8_t *m, size_t n)
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < n; i++)
        h = (h ^ m[i]) * 0x100000001B3ull;
    return h;
}

static void dump(const rl_ctx *c, const uint8_t *m, uint64_t cyc)
{
    const uint32_t d[8] = {c->d0, c->d1, c->d2, c->d3, c->d4, c->d5, c->d6, c->d7};
    const uint32_t a[7] = {c->a0, c->a1, c->a2, c->a3, c->a4, c->a5, c->a6};
    for (int k = 0; k < 8; k++)
        printf("d%d %08x ", k, d[k]);
    for (int k = 0; k < 7; k++)
        printf("a%d %08x ", k, a[k]);
    printf("usp %08x isp %08x sr %04x cyc %llu mem %016llx\n", c->usp, c->isp, rl_m68k_sr(c), (unsigned long long)cyc,
           (unsigned long long)fnv(m, 0x10000));
}

int main(void)
{
    if (rl_core_init(&guest, rl_m68k_cpu()) != 0) return 10;
    rl_units_reset();
    const rl_unit *list[] = {&m68k_unit};
    if (rl_units_register_windows(RANGES, sizeof RANGES / sizeof RANGES[0] / 2, list, 1, NULL) != 0) return 11;
    struct rl_thread *t = rl_thread_alloc();
    rl_sched *sched = rl_sched_create(NULL);
    rl_sched_cpu *k = rl_sched_add_cpu(sched, 1);
    if (!t || !sched || !k || rl_m68k_attach(k, t, NULL) != 0) return 12;
    uint8_t *mem = calloc(1, (1u << 24) + 64);
    if (!mem) return 13;
    memcpy(mem, IMG, sizeof IMG);
    rl_sched_run(k);
    rl_ctx *c = t->ctx;
    uint64_t base = rl_sched_cycles(k);
    rl_m68k_set_sr(c, 0x2700);
    c->isp = 0x7FFC;
    mem[0x7FFC] = (uint8_t)(SENTINEL >> 24);
    mem[0x7FFD] = (uint8_t)(SENTINEL >> 16);
    mem[0x7FFE] = (uint8_t)(SENTINEL >> 8);
    mem[0x7FFF] = (uint8_t)SENTINEL;
    int rc = rl_m68k_run(c, mem, MAIN);
    dump(c, mem, rl_sched_cycles(k) - base);
    c->ret = SENTINEL;
    c->level = LEVEL;
    int rc2 = rl_m68k_run(c, mem, RL_M68K_ENTRY + 24 + LEVEL);
    dump(c, mem, rl_sched_cycles(k) - base);
    return rc | rc2;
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

/// Compiles the emitted files and `machine` with the runtime's core and
/// 68000 layer into `dir/prog`; `None` without a C compiler.
fn build(dir: &Path, out: &relift_emit::Output, machine: &str) -> Option<PathBuf> {
    let Some(cc) = compiler() else {
        relift_build::skip_test("no clang or zig on PATH");
        return None;
    };
    let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
    let mut sources = Vec::new();
    for file in &out.files {
        let p = dir.join(&file.name);
        relift_cache::write_if_changed(&p, file.text.as_bytes()).expect("writes");
        if file.name.ends_with(".c") {
            sources.push(p);
        }
    }
    let m = dir.join("machine.c");
    relift_cache::write_if_changed(&m, machine.as_bytes()).expect("writes");
    sources.push(m);
    for entry in std::fs::read_dir(rt.join("core")).expect("lists the core") {
        let p = entry.expect("entry").path();
        if matches!(p.extension().and_then(|e| e.to_str()), Some("c" | "S")) {
            sources.push(p);
        }
    }
    sources.push(rt.join("cpus/m68k/m68k.c"));
    let mut flags: Vec<String> = vec![
        "-std=gnu11".into(),
        "-O1".into(),
        "-w".into(),
        "-D_GNU_SOURCE".into(),
        "-DRL_BUILDING_RUNTIME".into(),
        "-DRL_CODE_WINDOWS".into(),
        format!("-I{}", rt.join("core/include").display()),
        format!("-I{}", rt.join("core").display()),
        format!("-I{}", rt.join("cpus/m68k/include").display()),
        format!("-I{}", rt.join("cpus/m68k").display()),
        format!("-I{}", dir.display()),
    ];
    if cfg!(target_arch = "x86_64") {
        flags.push("-mcx16".into());
    }
    if cc.0.ends_with("zig") {
        flags.push("-fno-sanitize=undefined".into());
    }
    let objs: Vec<PathBuf> = (0..sources.len())
        .map(|i| dir.join(format!("o{i}.o")))
        .collect();
    let next = std::sync::atomic::AtomicUsize::new(0);
    let threads = std::thread::available_parallelism().map_or(4, |n| n.get().min(16));
    std::thread::scope(|s| {
        for _ in 0..threads {
            s.spawn(|| {
                loop {
                    let i = next.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                    let Some(src) = sources.get(i) else { break };
                    let mut a = flags.clone();
                    a.extend([
                        "-c".into(),
                        src.display().to_string(),
                        "-o".into(),
                        objs[i].display().to_string(),
                    ]);
                    run_cc(&cc, &a);
                }
            });
        }
    });
    let exe = dir.join("prog");
    let mut a: Vec<String> = objs.iter().map(|o| o.display().to_string()).collect();
    a.extend([
        "-lm".into(),
        "-lpthread".into(),
        "-o".into(),
        exe.display().to_string(),
    ]);
    run_cc(&cc, &a);
    Some(exe)
}

#[test]
fn synthetic_68000_programs_match_the_ir_interpreter_as_emitted_c() {
    let started = std::time::Instant::now();
    let mem = image();
    let opts = Options::new(IoMap::memory());
    let roots = [
        u64::from(MAIN),
        u64::from(H_AE),
        u64::from(CONT),
        u64::from(H_DIV),
        u64::from(H_TRAP),
        u64::from(H_IRQ),
        autovector(IRQ_LEVEL),
    ];
    let found = discover(&mem, &roots, &opts);
    let all: BTreeMap<u64, Block> = found
        .iter()
        .flat_map(|(_, b)| b.iter().map(|(k, v)| (*k, v.clone())))
        .collect();
    let want = reference(&mem, &all);
    eprintln!(
        "[m68k-kat] {} functions, {} blocks; interpreter:\n{want}",
        found.len(),
        all.len()
    );
    assert!(want.contains(" d6 0000002a "), "{want}");

    let fns: Vec<Function<'_>> = found
        .iter()
        .map(|(heads, blocks)| {
            let entry = &heads[0];
            let low: Vec<u64> = blocks.keys().map(|k| k & 0xFF_FFFF).collect();
            let span = if entry >> 24 == 0 {
                low.iter().max().copied().unwrap_or(*entry) - entry + 10
            } else {
                1
            };
            Function {
                entry: *entry,
                name: format!("F_{entry:x}"),
                guest_name: None,
                span,
                insts: blocks
                    .iter()
                    .map(|(k, b)| (*k, Insn::Lifted { block: b, raw: 0 }))
                    .collect(),
                tables: BTreeMap::new(),
                guesses: BTreeMap::new(),
                entries: heads[1..]
                    .iter()
                    .map(|e| (*e, format!("E_{e:x}")))
                    .collect(),
                pads: Default::default(),
            }
        })
        .collect();
    let out = emit(
        &M68k::new(IoMap::memory()),
        &fns,
        &[],
        &EmitOptions {
            io_map: IoMap::memory(),
            unit_symbol: "m68k_unit".into(),
            ..EmitOptions::default()
        },
    );
    assert_eq!(out.undefined, 0, "every instruction is expressed");

    let windows: BTreeSet<u64> = all.keys().map(|k| k >> 22).collect();
    let mut data = String::from("static const uint64_t RANGES[] = {");
    for w in &windows {
        let _ = write!(data, "{:#x}ull, {:#x}ull, ", w << 22, (w + 1) << 22);
    }
    data.push_str("};\n");
    let body: Vec<String> = mem[..IMAGE].iter().map(|b| format!("{b:#04x}")).collect();
    let _ = writeln!(
        data,
        "static const uint8_t IMG[{IMAGE}] = {{{}}};\n#define SENTINEL {SENTINEL:#x}u\n#define MAIN {MAIN:#x}u\n#define LEVEL {IRQ_LEVEL}u",
        body.join(",")
    );
    let machine = MACHINE.replacen("/*DATA*/", &data, 1);
    let dir =
        Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("m68k-kat-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    let Some(exe) = build(&dir, &out, &machine) else {
        return;
    };
    let run = relift_proc::command(&exe).output().expect("runs");
    let got = String::from_utf8_lossy(&run.stdout).to_string();
    assert!(
        run.status.success(),
        "{got}\n{}",
        String::from_utf8_lossy(&run.stderr)
    );
    assert_eq!(got, want, "emitted C against the interpreter");
    eprintln!(
        "[m68k-kat] emitted C matches in {:.1} s",
        started.elapsed().as_secs_f64()
    );
    let _ = std::fs::remove_dir_all(&dir);
}
