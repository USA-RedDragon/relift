//! A hand-assembled 65C816 program, found by recursive descent over block
//! addresses that carry the processor mode, lifted with the 65C816 frontend
//! together with the interrupt entry blocks it takes, emitted as C, linked
//! with the runtime's core, its 65C816 layer (`runtime/cpus/w65c816`) and a
//! mock machine, and run natively. The program boots through the RESET
//! entry in emulation mode, switches to native mode (XCE, REP), sums 10 to
//! 1 with 16-bit registers, calls a bank 1 subroutine with JSL, narrows the
//! accumulator (SEP), waits with WAI and I clear until a timer's NMI and IRQ
//! have both been taken through the native entries, waits again with I set
//! (the IRQ resumes it without vectoring), returns to emulation mode and
//! stops with STP; a timed RESET restarts it, and on the second boot it
//! jumps through a pointer to an address that has no lifted block, which
//! stops with a miss report naming the address, E, M and X. Registers,
//! memory, the cycle count and the report are checked. Skipped with a note
//! when neither clang nor zig is on `PATH`.

use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::path::{Path, PathBuf};

use relift_cpu_w65c816::{
    ENTRY, Entry, MODE_SHIFT, Mode, Options, SyncPolicy, W65c816, block_addr, lift_bytes,
};
use relift_emit::{Function, Insn, Options as EmitOptions, Output, emit};
use relift_ir::{Block, Flow, IoMap, Next};

/// Address and bytes of each part of the program image.
const PARTS: &[(usize, &[u8])] = &[
    (
        0x8000,
        &[
            0xA5, 0x30, 0xD0, 0x32, 0x18, 0xFB, 0xC2, 0x30, 0xA2, 0xFF, 0x1F, 0x9A, 0xA9, 0x00,
            0x00, 0x85, 0x10, 0xA2, 0x0A, 0x00, 0x8A, 0x18, 0x65, 0x10, 0x85, 0x10, 0xCA, 0xD0,
            0xF7, 0x22, 0x00, 0x90, 0x01, 0xE2, 0x20, 0x58, 0xCB, 0xA5, 0x14, 0xF0, 0xFB, 0xA5,
            0x12, 0xF0, 0xF7, 0x78, 0xCB, 0xE6, 0x16, 0xE6, 0x30, 0x38, 0xFB, 0xDB, 0x6C, 0x32,
            0x00,
        ],
    ),
    (0x9100, &[0xE6, 0x12, 0x40]),
    (0x9200, &[0xE6, 0x14, 0x40]),
    (0x1_9000, &[0xEE, 0x40, 0x00, 0x6B]),
    (0x0032, &[0x00, 0xC0]),
    (0xFFEA, &[0x00, 0x92]),
    (0xFFEE, &[0x00, 0x91]),
    (0xFFFC, &[0x00, 0x80]),
];

/// The two XCE instructions and the mode each one leaves the CPU in (its
/// exit is computed from the flags), which discovery takes as given.
const XCE: &[(u32, Mode)] = &[
    (0x8005, Mode::native(true, true)),
    (0x8034, Mode::EMULATION),
];

const MACHINE: &str = r#"
#include <stdio.h>
#include <string.h>
#include <relift/w65c816/abi.h>
#include <w65c816.h>

extern const rl_unit w65c816_unit;

static const rl_guest_desc guest = {.name = "synthetic", .page_size = 0x1000, .address_bits = 29, .tick_hz = 3579545};
static uint8_t mem[0x1000000];
static uint8_t level, nmi, reset;
static rl_sched *sched;
static int acks;

static uint8_t pending(void *o)
{
    (void)o;
    return (uint8_t)((level ? RL_W65C816_PEND_IRQ : 0u) | (nmi ? RL_W65C816_PEND_NMI : 0u) |
                     (reset ? RL_W65C816_PEND_RESET : 0u));
}

static void ack(void *o, uint32_t bit)
{
    (void)o;
    acks++;
    if (bit == RL_W65C816_PEND_NMI) {
        nmi = 0;
        rl_sched_lower(sched, RL_W65C816_LINE_NMI);
    } else if (bit == RL_W65C816_PEND_RESET) {
        reset = 0;
        rl_sched_lower(sched, RL_W65C816_LINE_RESET);
    } else {
        level = 0;
        rl_sched_lower(sched, RL_W65C816_LINE_IRQ);
    }
}

static void both(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s; (void)e; (void)when;
    level = 1;
    nmi = 1;
    rl_sched_raise(sched, RL_W65C816_LINE_IRQ);
    rl_sched_raise(sched, RL_W65C816_LINE_NMI);
}

static void irq(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s; (void)e; (void)when;
    level = 1;
    rl_sched_raise(sched, RL_W65C816_LINE_IRQ);
}

static void rst(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s; (void)e; (void)when;
    reset = 1;
    rl_sched_raise(sched, RL_W65C816_LINE_RESET);
}

int main(void)
{
    if (rl_core_init(&guest, rl_w65c816_cpu()) != 0) return 10;
    rl_units_reset();
    const rl_unit *list[] = {&w65c816_unit};
    if (rl_units_register_windows(RANGES, sizeof RANGES / sizeof RANGES[0] / 2, list, 1, NULL) != 0) return 11;
    static const rl_w65c816_ints ints = {.pending = pending, .ack = ack};
    struct rl_thread *t = rl_thread_alloc();
    sched = rl_sched_create(NULL);
    rl_sched_cpu *k = rl_sched_add_cpu(sched, 1);
    if (!t || !sched || !k || rl_w65c816_attach(k, t, &ints) != 0) return 12;
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(sched, &dev);
    rl_event e1 = {.fire = both, .dev = &dev};
    rl_event e2 = {.fire = irq, .dev = &dev};
    rl_event e3 = {.fire = rst, .dev = &dev};
    rl_sched_post(sched, &e1, 1500);
    rl_sched_post(sched, &e2, 3000);
    rl_sched_post(sched, &e3, 6000);
    for (size_t i = 0; i < sizeof PARTS / sizeof PARTS[0]; i++)
        memcpy(mem + PARTS[i].at, PARTS[i].bytes, PARTS[i].n);
    rl_sched_run(k);
    rl_ctx *c = t->ctx;
    int rc = rl_w65c816_run(c, mem, rl_w65c816_entry(RL_W65C816_ENTRY_RESET, RL_W65C816_EMULATION));
    printf("rc=%d pend=%u state=%u e=%u m=%u x=%u a=%04x s=%04x p=%02x mem=%02x%02x,%02x,%02x,%02x,%02x,%02x%02x acks=%d irqs=%u cycles=%llu\n",
           rc, c->pend.kind, c->state, c->fe, c->fm, c->fx, c->a, c->s, rl_w65c816_p(c), mem[0x11], mem[0x10],
           mem[0x12], mem[0x14], mem[0x16], mem[0x30], mem[0x41], mem[0x40], acks,
           (unsigned)rl_sched_get_stats(sched)->irqs, (unsigned long long)rl_sched_cycles(k));
    return 0;
}
"#;

fn image() -> Vec<u8> {
    let mut mem = vec![0u8; 0x2_0000];
    for (at, bytes) in PARTS {
        mem[*at..*at + bytes.len()].copy_from_slice(bytes);
    }
    mem
}

fn c_parts() -> String {
    let mut s = String::new();
    for (i, (_, bytes)) in PARTS.iter().enumerate() {
        let body: Vec<String> = bytes.iter().map(|b| format!("{b:#04x}")).collect();
        s.push_str(&format!(
            "static const uint8_t P{i}[] = {{{}}};\n",
            body.join(",")
        ));
    }
    s.push_str("static const struct { uint32_t at, n; const uint8_t *bytes; } PARTS[] = {\n");
    for (i, (at, bytes)) in PARTS.iter().enumerate() {
        s.push_str(&format!("    {{{at:#x}, {}, P{i}}},\n", bytes.len()));
    }
    s.push_str("};\n");
    s
}

fn c_ranges(found: &[(u64, BTreeMap<u64, Block>)]) -> String {
    let mut r: Vec<String> = Vec::new();
    for (_, blocks) in found {
        for k in blocks.keys() {
            r.push(format!("UINT64_C({k:#x}), UINT64_C({:#x})", k + 4));
        }
    }
    format!(
        "static const uint64_t RANGES[] = {{\n    {}\n}};\n",
        r.join(",\n    ")
    )
}

fn is_entry(a: u64) -> bool {
    a & ENTRY != 0
}

fn mode_of(a: u64) -> Mode {
    Mode::from_bits(((a >> MODE_SHIFT) & 7) as u8).expect("a block address with a mode field")
}

/// The mode REP (0xC2) or SEP (0xE2) with operand `b[1]` leaves `m` in.
fn flags(m: Mode, b: [u8; 4]) -> Mode {
    if m.e {
        return m;
    }
    let set = b[0] == 0xE2;
    let pick = |bit: u8, now: bool| if b[1] & bit != 0 { set } else { now };
    Mode::native(pick(0x20, m.m), pick(0x10, m.x))
}

fn bytes_at(mem: &[u8], pc: u64) -> [u8; 4] {
    let a = (pc & 0xFF_FFFF) as usize;
    std::array::from_fn(|k| mem.get(a + k).copied().unwrap_or(0))
}

fn vector(mem: &[u8], kind: u64, mode: Mode) -> u64 {
    let at = match (kind, mode.e) {
        (0, false) => 0xFFEE,
        (1, false) => 0xFFEA,
        (2, false) => 0xFFE8,
        (0, true) => 0xFFFE,
        (1, true) => 0xFFFA,
        (2, true) => 0xFFF8,
        _ => 0xFFFC,
    };
    let to = u32::from(mem[at]) | u32::from(mem[at + 1]) << 8;
    let after = if kind == 3 { Mode::EMULATION } else { mode };
    block_addr(to, after)
}

/// Every block reachable from `roots` by recursive descent, grouped into
/// functions: call targets and roots are function entries, jumps and
/// fall-through join blocks into one function, and a block two functions
/// reach becomes an entry of its own; the target of a computed
/// exit is a function entry, as lifted code reaches it through the
/// dispatch table. The computed exits of the
/// entry blocks (their vector pulls), of REP and SEP (their operand) and
/// of XCE come from the image and [`XCE`]; JMP (abs) through the pointer
/// is left unresolved.
fn discover(mem: &[u8], roots: &[u64], opts: &Options) -> Vec<(u64, BTreeMap<u64, Block>)> {
    let xce: HashMap<u32, Mode> = XCE.iter().copied().collect();
    let mut blocks: BTreeMap<u64, Block> = BTreeMap::new();
    let mut jumps: Vec<(u64, u64)> = Vec::new();
    let mut entries: BTreeSet<u64> = roots.iter().copied().collect();
    let mut work = roots.to_vec();
    while let Some(key) = work.pop() {
        if blocks.contains_key(&key) {
            continue;
        }
        let bytes = if is_entry(key) {
            [0u8; 4]
        } else {
            bytes_at(mem, key)
        };
        let l = lift_bytes(&bytes, key, opts).unwrap_or_else(|e| panic!("{key:#x}: {e}"));
        let at = (key & 0xFF_FFFF) as u32;
        let computed = matches!(l.block.exit.next, Next::Dynamic(_));
        let targets: Vec<u64> = match l.block.exit.next {
            Next::Const(n) => vec![n],
            Next::Select {
                taken, not_taken, ..
            } => vec![taken, not_taken],
            Next::Dynamic(_) if is_entry(key) => {
                vec![vector(mem, key & 3, mode_of(key))]
            }
            Next::Dynamic(_) => match (bytes[0], xce.get(&at)) {
                (_, Some(m)) => vec![block_addr(at + 1, *m)],
                (0xC2 | 0xE2, None) => vec![block_addr(at + 2, flags(mode_of(key), bytes))],
                _ => Vec::new(),
            },
        };
        match l.block.exit.flow {
            Flow::Call { ret } => {
                entries.extend(&targets);
                work.extend(&targets);
                jumps.push((key, ret));
                work.push(ret);
            }
            Flow::Return => {}
            _ if computed => {
                entries.extend(&targets);
                work.extend(&targets);
            }
            _ => {
                for t in targets {
                    jumps.push((key, t));
                    work.push(t);
                }
            }
        }
        blocks.insert(key, l.block);
    }
    let mut succ: BTreeMap<u64, Vec<u64>> = BTreeMap::new();
    for (a, b) in &jumps {
        succ.entry(*a).or_default().push(*b);
    }
    let owner = loop {
        let mut owner: BTreeMap<u64, u64> = BTreeMap::new();
        let mut shared = Vec::new();
        for e in &entries {
            let mut stack = vec![*e];
            let mut seen = BTreeSet::new();
            while let Some(k) = stack.pop() {
                if !seen.insert(k) || (k != *e && entries.contains(&k)) {
                    continue;
                }
                match owner.get(&k) {
                    Some(o) if o != e => shared.push(k),
                    _ => {
                        owner.insert(k, *e);
                    }
                }
                stack.extend(succ.get(&k).into_iter().flatten().copied());
            }
        }
        if shared.is_empty() {
            break owner;
        }
        entries.extend(shared);
    };
    let mut groups: BTreeMap<u64, BTreeMap<u64, Block>> = BTreeMap::new();
    for (k, e) in &owner {
        groups.entry(*e).or_default().insert(*k, blocks[k].clone());
    }
    let mut out: Vec<(u64, BTreeMap<u64, Block>)> = groups.into_iter().collect();
    out.sort_by_key(|f| f.0);
    out
}

fn functions(found: &[(u64, BTreeMap<u64, Block>)]) -> Vec<Function<'_>> {
    found
        .iter()
        .map(|(entry, blocks)| {
            let last = blocks
                .keys()
                .filter(|k| *k >> MODE_SHIFT == *entry >> MODE_SHIFT && **k >= *entry)
                .max()
                .copied()
                .unwrap_or(*entry);
            Function {
                entry: *entry,
                name: format!("F_{entry:x}"),
                guest_name: None,
                span: if is_entry(*entry) {
                    1
                } else {
                    last - entry + 4
                },
                insts: blocks
                    .iter()
                    .map(|(k, b)| (*k, Insn::Lifted { block: b, raw: 0 }))
                    .collect(),
                tables: BTreeMap::new(),
                guesses: BTreeMap::new(),
                entries: BTreeMap::new(),
                pads: Default::default(),
            }
        })
        .collect()
}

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

/// Writes the emitted files and `machine` into `dir`, compiles them with the
/// runtime's core and 65C816 layer, at most four compiles at once, and
/// links `dir/prog`.
fn build(dir: &Path, out: &Output, machine: &str) -> Option<PathBuf> {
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
    sources.push(rt.join("cpus/w65c816/w65c816.c"));
    let mut flags: Vec<String> = vec![
        "-std=gnu11".into(),
        "-O1".into(),
        "-w".into(),
        "-D_GNU_SOURCE".into(),
        "-DRL_BUILDING_RUNTIME".into(),
        format!("-I{}", rt.join("core/include").display()),
        format!("-I{}", rt.join("core").display()),
        format!("-I{}", rt.join("cpus/w65c816/include").display()),
        format!("-I{}", rt.join("cpus/w65c816").display()),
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
    std::thread::scope(|s| {
        for _ in 0..4 {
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
fn modes_jsl_wai_nmi_irq_stp_reset_and_a_miss_in_emitted_c() {
    let mem = image();
    let opts = Options {
        map: IoMap::memory(),
        sync: SyncPolicy::Every,
        mode: Mode::EMULATION,
        trace: false,
    };
    let n10 = Mode::native(true, false);
    let roots = vec![
        Entry::Reset.addr(Mode::EMULATION),
        Entry::Irq.addr(n10),
        Entry::Nmi.addr(n10),
    ];
    let started = std::time::Instant::now();
    let found = discover(&mem, &roots, &opts);
    let all: BTreeSet<u64> = found.iter().flat_map(|f| f.1.keys().copied()).collect();
    for k in [
        block_addr(0x8006, Mode::native(true, true)),
        block_addr(0x8008, Mode::native(false, false)),
        block_addr(0x01_9000, Mode::native(false, false)),
        block_addr(0x8023, n10),
        block_addr(0x8035, Mode::EMULATION),
        block_addr(0x8036, Mode::EMULATION),
    ] {
        assert!(all.contains(&k), "{k:#x} is discovered: {all:x?}");
    }
    assert!(!all.contains(&block_addr(0xC000, Mode::EMULATION)));
    let mut fe = W65c816::new(IoMap::memory());
    fe.sync = SyncPolicy::Every;
    let fns = functions(&found);
    let out = emit(
        &fe,
        &fns,
        &[],
        &EmitOptions {
            io_map: IoMap::memory(),
            unit_symbol: "w65c816_unit".into(),
            ..EmitOptions::default()
        },
    );
    assert_eq!(out.undefined, 0, "every instruction is expressed");
    eprintln!(
        "[w65c816-emit] {} functions, {} blocks, lifted and emitted in {:.2} s",
        found.len(),
        all.len(),
        started.elapsed().as_secs_f64()
    );

    let dir =
        Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("w65c816-emit-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    let machine = MACHINE.replacen(
        "extern const rl_unit w65c816_unit;",
        &format!(
            "extern const rl_unit w65c816_unit;\n{}{}",
            c_parts(),
            c_ranges(&found)
        ),
        1,
    );
    let build_started = std::time::Instant::now();
    let Some(exe) = build(&dir, &out, &machine) else {
        return;
    };
    eprintln!(
        "[w65c816-emit] C compiled in {:.1} s",
        build_started.elapsed().as_secs_f64()
    );
    let run_started = std::time::Instant::now();
    let run = relift_proc::command(&exe).output().expect("runs");
    let text = String::from_utf8_lossy(&run.stdout).to_string();
    let err = String::from_utf8_lossy(&run.stderr).to_string();
    eprintln!(
        "{text}{err}[w65c816-emit] ran in {:.3} s",
        run_started.elapsed().as_secs_f64()
    );
    assert!(run.status.success(), "{text}\n{err}");
    assert!(
        err.contains("no lifted block for 00:c000 E1 M1 X1"),
        "{text}\n{err}"
    );
    assert_eq!(
        text.trim_end(),
        "rc=1 pend=3 state=0 e=1 m=1 x=1 a=0001 s=01fc p=34 mem=0037,01,01,01,01,0001 acks=3 irqs=3 cycles=6019",
        "{text}\n{err}"
    );
    let _ = std::fs::remove_dir_all(&dir);
}
