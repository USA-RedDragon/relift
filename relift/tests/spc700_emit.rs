//! A hand-assembled SPC700 program, found by recursive descent, lifted with
//! the SPC700 frontend, emitted as C, linked with the runtime's core, its
//! SPC700 layer (`runtime/cpus/spc700`) and a mock machine, and run
//! natively. The machine binds RESET to a scheduler line entering at 0x0400
//! and a wake line; the scheduler counts two ticks per CPU cycle, as the
//! SNES's 2.048 MHz clock gives each 1.024 MHz CPU cycle. The program sets
//! SP, sums 10 to 1 with DBNZ, calls a subroutine, takes BRK through the
//! vector at 0xFFDE and returns with RETI, and on the first boot stops with
//! STOP; a timed RESET restarts it, and on the second boot it sleeps with
//! SLEEP until a timed wake, then jumps through a pointer to an address that
//! has no lifted block, which stops with a miss report naming the address.
//! Registers, memory, the cycle count and the report are checked. Skipped
//! with a note when neither clang nor zig is on `PATH`.

use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};

use relift_cpu_spc700::{Options, Spc700, SyncPolicy, lift_bytes};
use relift_emit::{Function, Insn, Options as EmitOptions, Output, emit};
use relift_ir::{Block, Flow, IoMap, Next};

/// Address and bytes of each part of the program image.
const PARTS: &[(usize, &[u8])] = &[
    (
        0x0400,
        &[
            0xCD, 0xEF, 0xBD, 0xE8, 0x00, 0x8D, 0x0A, 0xCB, 0x10, 0x60, 0x84, 0x10, 0xFE, 0xF9,
            0xC4, 0x20, 0x3F, 0x00, 0x06, 0x0F, 0xAB, 0x22, 0xE4, 0x30, 0xD0, 0x05, 0xAB, 0x30,
            0xFF, 0x00, 0x00, 0xEF, 0xAB, 0x24, 0xCD, 0x00, 0x1F, 0x40, 0x00,
        ],
    ),
    (0x0600, &[0xAB, 0x26, 0x6F]),
    (0x0700, &[0xAB, 0x28, 0x7F]),
    (0x0040, &[0x00, 0xC0]),
    (0xFFDE, &[0x00, 0x07]),
];

const MACHINE: &str = r#"
#include <stdio.h>
#include <string.h>
#include <relift/spc700/abi.h>
#include <spc700.h>

extern const rl_unit spc700_unit;

static const rl_guest_desc guest = {.name = "synthetic", .page_size = 0x1000, .address_bits = 16, .tick_hz = 2048000};
static uint8_t mem[0x10000];
static rl_sched *sched;

static void rst(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)e; (void)when;
    rl_sched_raise(s, 0);
}

static void wake(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)e; (void)when;
    rl_sched_raise(s, 1);
}

int main(void)
{
    if (rl_core_init(&guest, rl_spc700_cpu()) != 0) return 10;
    rl_units_reset();
    const rl_unit *list[] = {&spc700_unit};
    if (rl_units_register_windows(RANGES, sizeof RANGES / sizeof RANGES[0] / 2, list, 1, NULL) != 0) return 11;
    static const rl_spc700_binding binding = {.line_reset = 0, .line_wake = 1, .reset_pc = 0x0400};
    struct rl_thread *t = rl_thread_alloc();
    sched = rl_sched_create(NULL);
    rl_sched_cpu *k = rl_sched_add_cpu(sched, 2);
    if (!t || !sched || !k || rl_spc700_attach(k, t, &binding) != 0) return 12;
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(sched, &dev);
    rl_event e1 = {.fire = rst, .dev = &dev};
    rl_event e2 = {.fire = wake, .dev = &dev};
    rl_sched_post(sched, &e1, 4000);
    rl_sched_post(sched, &e2, 9001);
    for (size_t i = 0; i < sizeof PARTS / sizeof PARTS[0]; i++)
        memcpy(mem + PARTS[i].at, PARTS[i].bytes, PARTS[i].n);
    rl_sched_run(k);
    rl_ctx *c = t->ctx;
    int rc = rl_spc700_run(c, mem, 0x0400);
    printf("rc=%d pend=%u state=%u a=%02x x=%02x y=%02x sp=%02x psw=%02x mem=%02x,%02x,%02x,%02x,%02x,%02x resets=%u cycles=%llu\n",
           rc, c->pend.kind, c->state, c->a, c->x, c->y, c->sp, rl_spc700_psw(c), mem[0x20], mem[0x22], mem[0x24],
           mem[0x26], mem[0x28], mem[0x30], (unsigned)rl_sched_get_stats(sched)->irqs,
           (unsigned long long)rl_sched_cycles(k));
    return 0;
}
"#;

fn image() -> Vec<u8> {
    let mut mem = vec![0u8; 0x1_0000];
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

/// The code windows: each block's first four bytes, merged where they meet.
fn c_ranges(found: &[(u64, BTreeMap<u64, Block>)]) -> String {
    let keys: BTreeSet<u64> = found.iter().flat_map(|f| f.1.keys().copied()).collect();
    let mut merged: Vec<(u64, u64)> = Vec::new();
    for k in keys {
        match merged.last_mut() {
            Some((_, hi)) if *hi >= k => *hi = (*hi).max(k + 4),
            _ => merged.push((k, k + 4)),
        }
    }
    let r: Vec<String> = merged
        .iter()
        .map(|(lo, hi)| format!("UINT64_C({lo:#x}), UINT64_C({hi:#x})"))
        .collect();
    format!(
        "static const uint64_t RANGES[] = {{\n    {}\n}};\n",
        r.join(",\n    ")
    )
}

fn bytes_at(mem: &[u8], pc: u64) -> [u8; 4] {
    std::array::from_fn(|k| mem[(pc as usize + k) & 0xFFFF])
}

/// Every block reachable from `roots` by recursive descent, grouped into
/// functions: call targets and roots are function entries, jumps and
/// fall-through join blocks into one function, and a block two functions
/// reach becomes an entry of its own. BRK's computed exit is its vector
/// from the image, a function entry as it is a call; the computed jump
/// through the pointer is left unresolved.
fn discover(mem: &[u8], roots: &[u64], opts: &Options) -> Vec<(u64, BTreeMap<u64, Block>)> {
    let mut blocks: BTreeMap<u64, Block> = BTreeMap::new();
    let mut jumps: Vec<(u64, u64)> = Vec::new();
    let mut entries: BTreeSet<u64> = roots.iter().copied().collect();
    let mut work = roots.to_vec();
    while let Some(key) = work.pop() {
        if blocks.contains_key(&key) {
            continue;
        }
        let bytes = bytes_at(mem, key);
        let l = lift_bytes(&bytes, key, opts).unwrap_or_else(|e| panic!("{key:#x}: {e}"));
        let targets: Vec<u64> = match l.block.exit.next {
            Next::Const(n) => vec![n],
            Next::Select {
                taken, not_taken, ..
            } => vec![taken, not_taken],
            Next::Dynamic(_) if bytes[0] == 0x0F => {
                vec![u64::from(mem[0xFFDE]) | u64::from(mem[0xFFDF]) << 8]
            }
            Next::Dynamic(_) => Vec::new(),
        };
        match l.block.exit.flow {
            Flow::Call { ret } => {
                entries.extend(&targets);
                work.extend(&targets);
                jumps.push((key, ret));
                work.push(ret);
            }
            Flow::Return => {}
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
    groups.into_iter().collect()
}

fn functions(found: &[(u64, BTreeMap<u64, Block>)]) -> Vec<Function<'_>> {
    found
        .iter()
        .map(|(entry, blocks)| {
            let last = blocks
                .keys()
                .filter(|k| **k >= *entry)
                .max()
                .copied()
                .unwrap_or(*entry);
            Function {
                entry: *entry,
                name: format!("F_{entry:x}"),
                guest_name: None,
                span: last - entry + 4,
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
/// runtime's core and SPC700 layer, at most four compiles at once, and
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
    sources.push(rt.join("cpus/spc700/spc700.c"));
    let mut flags: Vec<String> = vec![
        "-std=gnu11".into(),
        "-O1".into(),
        "-w".into(),
        "-D_GNU_SOURCE".into(),
        "-DRL_BUILDING_RUNTIME".into(),
        format!("-I{}", rt.join("core/include").display()),
        format!("-I{}", rt.join("core").display()),
        format!("-I{}", rt.join("cpus/spc700/include").display()),
        format!("-I{}", rt.join("cpus/spc700").display()),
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
fn call_brk_stop_reset_sleep_wake_and_a_miss_in_emitted_c() {
    let mem = image();
    let opts = Options {
        map: IoMap::memory(),
        sync: SyncPolicy::Every,
        trace: false,
    };
    let started = std::time::Instant::now();
    let found = discover(&mem, &[0x0400], &opts);
    let all: BTreeSet<u64> = found.iter().flat_map(|f| f.1.keys().copied()).collect();
    for k in [
        0x0407, 0x0413, 0x0414, 0x041C, 0x041F, 0x0424, 0x0600, 0x0700,
    ] {
        assert!(all.contains(&k), "{k:#x} is discovered: {all:x?}");
    }
    assert!(!all.contains(&0xC000));
    let mut fe = Spc700::new(IoMap::memory());
    fe.sync = SyncPolicy::Every;
    let fns = functions(&found);
    let out = emit(
        &fe,
        &fns,
        &[],
        &EmitOptions {
            io_map: IoMap::memory(),
            unit_symbol: "spc700_unit".into(),
            ..EmitOptions::default()
        },
    );
    assert_eq!(out.undefined, 0, "every instruction is expressed");
    eprintln!(
        "[spc700-emit] {} functions, {} blocks, lifted and emitted in {:.2} s",
        found.len(),
        all.len(),
        started.elapsed().as_secs_f64()
    );

    let dir =
        Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("spc700-emit-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    let machine = MACHINE.replacen(
        "extern const rl_unit spc700_unit;",
        &format!(
            "extern const rl_unit spc700_unit;\n{}{}",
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
        "[spc700-emit] C compiled in {:.1} s",
        build_started.elapsed().as_secs_f64()
    );
    let run_started = std::time::Instant::now();
    let run = relift_proc::command(&exe).output().expect("runs");
    let text = String::from_utf8_lossy(&run.stdout).to_string();
    let err = String::from_utf8_lossy(&run.stderr).to_string();
    eprintln!(
        "{text}{err}[spc700-emit] ran in {:.3} s",
        run_started.elapsed().as_secs_f64()
    );
    assert!(run.status.success(), "{text}\n{err}");
    assert!(err.contains("no lifted block for 0xc000"), "{text}\n{err}");
    assert_eq!(
        text.trim_end(),
        "rc=1 pend=3 state=0 a=01 x=00 y=00 sp=ef psw=02 mem=37,02,01,02,02,01 resets=1 cycles=4514",
        "{text}\n{err}"
    );
    let _ = std::fs::remove_dir_all(&dir);
}
