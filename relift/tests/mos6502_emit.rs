//! A hand-assembled NMOS 6502 program, found by recursive descent, lifted
//! with the 6502 frontend together with the three interrupt entry blocks,
//! emitted as C, linked with the runtime's core, its 6502 layer
//! (`runtime/cpus/mos6502`) and a mock machine, and run natively. The
//! program boots through the RESET entry, sums 10 to 1 in a loop, calls a
//! subroutine, runs BRK (whose handler sees B set in the pushed P), waits
//! with I clear until a timer's NMI and IRQ have been taken (the IRQ
//! handler sees B clear), adds in decimal mode and ends at a JAM opcode,
//! which stops with a report. Registers, memory, the cycle count and the
//! report are checked. A second program runs the HuC6280 set the same way
//! over its 2 MiB physical space: RESET, CSH, TAM and TMA banking, SET with
//! ORA into zero page, a TII copy, BSR and RTS, CSL, and a JMP (abs) to an
//! address with no lifted code, which stops with a report. Skipped with a
//! note when neither clang nor zig is on `PATH`.

use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::path::{Path, PathBuf};

use relift_cpu_mos6502::{ENTRY, Entry, Mos6502, Options, SyncPolicy, Variant, lift_bytes};
use relift_emit::{Function, Insn, Options as EmitOptions, Output, emit};
use relift_ir::{Block, Flow, IoMap, Next};

/// Address and bytes of each part of the program image.
const PARTS: &[(usize, &[u8])] = &[
    (
        0x0400,
        &[
            0xA2, 0xFF, 0x9A, 0xD8, 0xA9, 0x00, 0x85, 0x10, 0xA2, 0x0A, 0x8A, 0x18, 0x65, 0x10,
            0x85, 0x10, 0xCA, 0xD0, 0xF7, 0x20, 0x00, 0x05, 0x00, 0xEA, 0x58, 0xA5, 0x12, 0xF0,
            0xFC, 0xA5, 0x15, 0xF0, 0xF8, 0xF8, 0xA9, 0x19, 0x18, 0x69, 0x28, 0x85, 0x13, 0xD8,
            0x02,
        ],
    ),
    (0x0500, &[0xE6, 0x11, 0x60]),
    (
        0x0600,
        &[
            0x48, 0xBA, 0xBD, 0x02, 0x01, 0x29, 0x10, 0xF0, 0x05, 0xE6, 0x14, 0x68, 0x40, 0xEA,
            0xE6, 0x12, 0x68, 0x40,
        ],
    ),
    (0x0700, &[0xE6, 0x15, 0x40]),
    (0xFFFA, &[0x00, 0x07, 0x00, 0x04, 0x00, 0x06]),
];

/// The address of the JAM that ends the program.
const JAM_AT: u64 = 0x042A;

const MACHINE: &str = r#"
#include <stdio.h>
#include <string.h>
#include <relift/mos6502/abi.h>
#include <mos6502.h>

extern const rl_unit mos6502_unit;

static const rl_guest_desc guest = {.name = "synthetic", .page_size = 0x1000, .address_bits = 26, .tick_hz = 1000000};
static uint8_t mem[0x10000];
static uint8_t level, nmi;
static rl_sched *sched;
static int acks;
static int repeat;

static uint8_t pending(void *o)
{
    (void)o;
    return (uint8_t)((level ? RL_MOS6502_PEND_IRQ : 0u) | (nmi ? RL_MOS6502_PEND_NMI : 0u));
}

static void ack(void *o, uint32_t bit)
{
    (void)o;
    acks++;
    if (bit == RL_MOS6502_PEND_NMI) {
        nmi = 0;
        rl_sched_lower(sched, RL_MOS6502_LINE_NMI);
    } else {
        level = 0;
        rl_sched_lower(sched, RL_MOS6502_LINE_IRQ);
    }
}

static void timer(rl_sched *s, rl_event *e, uint64_t when)
{
    if (repeat && acks < 99999)
        rl_sched_post(s, e, when + 17);
    level = 1;
    nmi = 1;
    rl_sched_raise(sched, RL_MOS6502_LINE_IRQ);
    rl_sched_raise(sched, RL_MOS6502_LINE_NMI);
}

int main(int argc, char **argv)
{
    if (rl_core_init(&guest, rl_mos6502_cpu()) != 0) return 10;
    rl_units_reset();
    const rl_unit *list[] = {&mos6502_unit};
    if (rl_units_register(list, 1) != 0) return 11;
    static const rl_mos6502_ints ints = {.pending = pending, .ack = ack};
    struct rl_thread *t = rl_thread_alloc();
    sched = rl_sched_create(NULL);
    rl_sched_cpu *k = rl_sched_add_cpu(sched, 1);
    if (!t || !sched || !k || rl_mos6502_attach(k, t, &ints) != 0) return 12;
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(sched, &dev);
    rl_event ev = {.fire = timer, .dev = &dev};
    char mode = argc > 1 ? argv[1][0] : 0;
    repeat = mode == 'E';
    if (!mode || mode == '9' || mode == 'A' || repeat)
        rl_sched_post(sched, &ev, mode ? 12 : 600);
    memcpy(mem, IMG, sizeof IMG);
    rl_sched_run(k);
    rl_ctx *c = t->ctx;
    uint64_t start = RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET;
    if (mode) {
        c->s = 0xff;
        start = (mode == 'A' || repeat) ? 0x900 : (unsigned)(mode >= 'A' ? mode - 'A' + 10 : mode - '0') << 8;
        mem[0xfffb] = (mode == 'A' || repeat) ? 0x0a : 0x0b;
    }
    int rc = rl_mos6502_run(c, mem, start);
    printf("rc=%d pend=%u state=%u a=%02x s=%02x p=%02x mem=%02x,%02x,%02x,%02x,%02x,%02x acks=%d irqs=%llu cycles=%llu\n",
           rc, c->pend.kind, c->state, c->a, c->s, rl_mos6502_p(c), mem[0x10], mem[0x11], mem[0x12], mem[0x13],
           mem[0x14], mem[0x15], acks, (unsigned long long)rl_sched_get_stats(sched)->irqs, (unsigned long long)rl_sched_cycles(k));
    return 0;
}
"#;

fn image() -> Vec<u8> {
    let mut mem = vec![0u8; 0x10000];
    for (at, bytes) in PARTS {
        mem[*at..*at + bytes.len()].copy_from_slice(bytes);
    }
    mem
}

fn c_array(mem: &[u8]) -> String {
    let body: Vec<String> = mem.iter().map(|b| format!("{b:#04x}")).collect();
    format!(
        "static const uint8_t IMG[{}] = {{{}}};\n",
        mem.len(),
        body.join(",")
    )
}

fn synthetic(a: u64) -> bool {
    a & !0xFFFF != 0
}

fn bytes_at(mem: &[u8], pc: u64) -> [u8; 8] {
    let a = (pc & 0xFFFF) as usize;
    std::array::from_fn(|k| mem[(a + k) & 0xFFFF])
}

/// Every block reachable from `roots` by recursive descent, grouped into
/// functions: call targets and roots are function entries, jumps and
/// fall-through join blocks into one function. The lifted JSR and JMP
/// absolute read their operand on the bus, so their exits are computed;
/// their targets come from the instruction bytes.
fn discover(mem: &[u8], roots: &[u64], opts: &Options) -> Vec<(u64, BTreeMap<u64, Block>)> {
    let mut blocks: BTreeMap<u64, Block> = BTreeMap::new();
    let mut jumps: Vec<(u64, u64)> = Vec::new();
    let mut entries: BTreeSet<u64> = roots.iter().copied().collect();
    let mut work = roots.to_vec();
    while let Some(key) = work.pop() {
        if blocks.contains_key(&key) {
            continue;
        }
        let bytes = if key & !0xFFFF == ENTRY {
            [0u8; 8]
        } else {
            bytes_at(mem, key)
        };
        let l = lift_bytes(&bytes, key, opts).unwrap_or_else(|e| panic!("{key:#x}: {e}"));
        let targets: Vec<u64> = match l.block.exit.next {
            Next::Const(n) => vec![n],
            Next::Select {
                taken, not_taken, ..
            } => vec![taken, not_taken],
            Next::Dynamic(_) if matches!(bytes[0], 0x20 | 0x4C) && !synthetic(key) => {
                vec![u64::from(bytes[1]) | u64::from(bytes[2]) << 8]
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
    let keys: Vec<u64> = blocks.keys().copied().collect();
    let index: HashMap<u64, usize> = keys.iter().enumerate().map(|(i, k)| (*k, i)).collect();
    let mut parent: Vec<usize> = (0..keys.len()).collect();
    fn find(p: &mut [usize], x: usize) -> usize {
        let mut r = x;
        while p[r] != r {
            r = p[r];
        }
        r
    }
    for (a, b) in &jumps {
        if entries.contains(b) {
            continue;
        }
        let (i, j) = (find(&mut parent, index[a]), find(&mut parent, index[b]));
        parent[i.max(j)] = i.min(j);
    }
    let mut groups: BTreeMap<usize, Vec<u64>> = BTreeMap::new();
    for (i, k) in keys.iter().enumerate() {
        groups.entry(find(&mut parent, i)).or_default().push(*k);
    }
    let mut out = Vec::new();
    for members in groups.into_values() {
        let here: Vec<u64> = members
            .iter()
            .copied()
            .filter(|k| entries.contains(k))
            .collect();
        assert_eq!(here.len(), 1, "one entry per function: {here:x?}");
        out.push((
            here[0],
            members.iter().map(|k| (*k, blocks[k].clone())).collect(),
        ));
    }
    out.sort_by_key(|f| f.0);
    out
}

fn functions(found: &[(u64, BTreeMap<u64, Block>)]) -> Vec<Function<'_>> {
    found
        .iter()
        .map(|(entry, blocks)| {
            let last = blocks
                .keys()
                .filter(|k| !synthetic(**k))
                .max()
                .copied()
                .unwrap_or(*entry);
            Function {
                entry: *entry,
                name: format!("F_{entry:x}"),
                guest_name: None,
                span: if synthetic(*entry) {
                    1
                } else {
                    last - entry + 3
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
/// runtime's core and 6502 layer, at most three compiles at once, and links
/// `dir/prog`.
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
    sources.push(rt.join("cpus/mos6502/mos6502.c"));
    let mut flags: Vec<String> = vec![
        "-std=gnu11".into(),
        "-O1".into(),
        "-w".into(),
        "-D_GNU_SOURCE".into(),
        "-DRL_BUILDING_RUNTIME".into(),
        format!("-I{}", rt.join("core/include").display()),
        format!("-I{}", rt.join("core").display()),
        format!("-I{}", rt.join("cpus/mos6502/include").display()),
        format!("-I{}", rt.join("cpus/mos6502").display()),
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
        for _ in 0..3 {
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
fn reset_brk_irq_nmi_decimal_and_jam_in_emitted_c() {
    let mem = image();
    let opts = Options {
        map: IoMap::memory(),
        sync: SyncPolicy::Every,
        variant: Variant::Nmos,
    };
    let mut roots = vec![0x0400u64, 0x0600, 0x0700];
    roots.extend([Entry::Irq, Entry::Nmi, Entry::Reset].map(Entry::addr));
    let started = std::time::Instant::now();
    let found = discover(&mem, &roots, &opts);
    assert!(found.iter().any(|f| f.1.contains_key(&JAM_AT)));
    let mut fe = Mos6502::new(IoMap::memory());
    fe.sync = SyncPolicy::Every;
    let fns = functions(&found);
    let out = emit(
        &fe,
        &fns,
        &[],
        &EmitOptions {
            enter_anywhere: Some(0xFFFF),
            io_map: IoMap::memory(),
            unit_symbol: "mos6502_unit".into(),
            ..EmitOptions::default()
        },
    );
    assert_eq!(out.undefined, 0, "every instruction is expressed");
    eprintln!(
        "[mos6502-emit] {} functions, {} blocks, lifted and emitted in {:.2} s",
        found.len(),
        found.iter().map(|f| f.1.len()).sum::<usize>(),
        started.elapsed().as_secs_f64()
    );

    let dir =
        Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("mos6502-emit-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    let mut img = mem[..0x0800].to_vec();
    img.resize(0x10000, 0);
    img[0xFFFA..].copy_from_slice(&mem[0xFFFA..]);
    let machine = MACHINE.replacen(
        "extern const rl_unit mos6502_unit;",
        &format!("extern const rl_unit mos6502_unit;\n{}", c_array(&img)),
        1,
    );
    let build_started = std::time::Instant::now();
    let Some(exe) = build(&dir, &out, &machine) else {
        return;
    };
    eprintln!(
        "[mos6502-emit] C compiled in {:.1} s",
        build_started.elapsed().as_secs_f64()
    );
    let run_started = std::time::Instant::now();
    let run = relift_proc::command(&exe).output().expect("runs");
    let text = String::from_utf8_lossy(&run.stdout).to_string();
    let err = String::from_utf8_lossy(&run.stderr).to_string();
    eprintln!(
        "{text}[mos6502-emit] ran in {:.3} s",
        run_started.elapsed().as_secs_f64()
    );
    assert!(run.status.success(), "{text}\n{err}");
    assert!(
        err.contains("JAM opcode 0x02 at guest pc 0x042a"),
        "{text}\n{err}"
    );
    assert_eq!(
        text.trim_end(),
        "rc=1 pend=3 state=3 a=47 s=ff p=30 mem=37,01,01,47,01,01 acks=2 irqs=3 cycles=679",
        "{text}\n{err}"
    );
    let _ = std::fs::remove_dir_all(&dir);
}

/// The HuC6280 program at logical 0xE000 (physical 0 through MPR7 after
/// RESET): CSH; MPR1 = 0xF8 and MPR2 = 0x10 by TAM; TMA of MPR2 into zero
/// page 0; zero page 5 = 0xF0, then SET and ORA #$0F with X = 5 into it;
/// TII of four bytes from logical 0x4000 to 0x4100; BSR to a subroutine
/// that increments zero page 1; CSL; JMP ($3000) to 0x1234, where nothing
/// is lifted.
const HUC: &[(usize, &[u8])] = &[
    (
        0xE000,
        &[
            0xD4, 0xA9, 0xF8, 0x53, 0x02, 0xA9, 0x10, 0x53, 0x04, 0x43, 0x04, 0x85, 0x00, 0xA9,
            0xF0, 0x85, 0x05, 0xA2, 0x05, 0xF4, 0x09, 0x0F, 0x73, 0x00, 0x40, 0x00, 0x41, 0x04,
            0x00, 0x44, 0x11, 0x54, 0x6C, 0x00, 0x30,
        ],
    ),
    (0xE030, &[0xE6, 0x01, 0x60]),
];

const HUC_MACHINE: &str = r#"
#include <stdio.h>
#include <string.h>
#include <relift/mos6502/abi.h>
#include <mos6502.h>

extern const rl_unit mos6502_unit;

static const rl_guest_desc guest = {.name = "synthetic-huc6280", .page_size = 0x1000, .address_bits = 26, .tick_hz = 7159090};
static uint8_t mem[0x200000];

static uint8_t pending(void *o)
{
    (void)o;
    return 0;
}

int main(void)
{
    if (rl_core_init(&guest, rl_mos6502_cpu()) != 0) return 10;
    rl_units_reset();
    const rl_unit *list[] = {&mos6502_unit};
    if (rl_units_register(list, 1) != 0) return 11;
    static const rl_mos6502_ints ints = {.pending = pending};
    struct rl_thread *t = rl_thread_alloc();
    rl_sched *sched = rl_sched_create(NULL);
    rl_sched_cpu *k = rl_sched_add_cpu(sched, 1);
    if (!t || !sched || !k || rl_huc6280_attach(k, t, &ints) != 0) return 12;
    memcpy(mem, CODE, sizeof CODE);
    mem[0x1FFE] = 0x00;
    mem[0x1FFF] = 0xE0;
    mem[0x1F1000] = 0x34;
    mem[0x1F1001] = 0x12;
    for (int i = 0; i < 4; i++) mem[0x20000 + i] = (uint8_t)(0xA0 + i);
    rl_sched_run(k);
    rl_ctx *c = t->ctx;
    c->mpr7 = 0x55;
    int rc = rl_mos6502_run(c, mem, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET);
    printf("rc=%d a=%02x x=%02x s=%02x spd=%u mpr1=%02x mpr2=%02x mpr7=%02x zp=%02x,%02x,%02x copy=%02x,%02x,%02x,%02x cycles=%llu clocks=%llu\n",
           rc, c->a, c->x, c->s, c->spd, c->mpr1, c->mpr2, c->mpr7, mem[0x1F0000], mem[0x1F0001], mem[0x1F0005],
           mem[0x20100], mem[0x20101], mem[0x20102], mem[0x20103], (unsigned long long)rl_sched_cycles(k),
           (unsigned long long)rl_huc6280_clocks(c, rl_sched_cycles(k)));
    return 0;
}
"#;

#[test]
fn huc6280_banking_set_tii_bsr_and_speed_in_emitted_c() {
    let mut mem = vec![0u8; 0x10000];
    for (at, bytes) in HUC {
        mem[*at..*at + bytes.len()].copy_from_slice(bytes);
    }
    let opts = Options {
        map: IoMap::memory(),
        sync: SyncPolicy::Every,
        variant: Variant::HuC6280,
    };
    let roots = vec![Entry::Reset.addr(), 0xE000];
    let found = discover(&mem, &roots, &opts);
    let mut fe = Mos6502::with_variant(IoMap::memory(), Variant::HuC6280);
    fe.sync = SyncPolicy::Every;
    let fns = functions(&found);
    let out = emit(
        &fe,
        &fns,
        &[],
        &EmitOptions {
            io_map: IoMap::memory(),
            unit_symbol: "mos6502_unit".into(),
            ..EmitOptions::default()
        },
    );
    assert_eq!(out.undefined, 0, "every instruction is expressed");
    let dir =
        Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("huc6280-emit-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    let code = mem[0xE000..0xE040].to_vec();
    let body: Vec<String> = code.iter().map(|b| format!("{b:#04x}")).collect();
    let arr = format!(
        "static const uint8_t CODE[{}] = {{{}}};\n",
        code.len(),
        body.join(",")
    );
    let machine = HUC_MACHINE.replacen(
        "extern const rl_unit mos6502_unit;",
        &format!("extern const rl_unit mos6502_unit;\n{arr}"),
        1,
    );
    let Some(exe) = build(&dir, &out, &machine) else {
        return;
    };
    let run = relift_proc::command(&exe).output().expect("runs");
    let text = String::from_utf8_lossy(&run.stdout).to_string();
    let err = String::from_utf8_lossy(&run.stderr).to_string();
    eprintln!("{text}");
    assert!(run.status.success(), "{text}\n{err}");
    assert!(err.contains("1234"), "{text}\n{err}");
    assert_eq!(
        text.trim_end(),
        "rc=1 a=f0 x=05 s=00 spd=0 mpr1=f8 mpr2=10 mpr7=00 zp=10,01,ff copy=a0,a1,a2,a3 cycles=120 clocks=1440",
        "{text}\n{err}"
    );
    let _ = std::fs::remove_dir_all(&dir);
}

/// A two-level escape with TSX/TXS, repeated discarded return words,
/// balanced recursion, manufactured RTS and RTI targets, and NMIs on the
/// last cycle of an RTS. Mode E repeats the NMI after every handler JSR
/// (7 entry cycles, 2 LDX, 2 TXS, 6 JSR) before discarding 17 * 65536
/// return words with PLA. Each path ends in a JAM; a stray host
/// continuation stops at the wrong JAM or with the wrong registers.
const STACK: &[(usize, &[u8])] = &[
    (0x0400, &[0x20, 0x10, 0x04, 0xE6, 0x10, 0x02]),
    (0x0410, &[0xBA, 0x86, 0x11, 0x20, 0x20, 0x04, 0x02]),
    (0x0420, &[0xA6, 0x11, 0x9A, 0x60]),
    (0x0500, &[0x20, 0x10, 0x05, 0x02]),
    (
        0x0510,
        &[
            0x68, 0x68, 0xE6, 0x10, 0xD0, 0x0C, 0xE6, 0x11, 0xD0, 0x08, 0xE6, 0x12, 0xA5, 0x12,
            0xC9, 0x11, 0xF0, 0x03, 0x20, 0x10, 0x05, 0x02,
        ],
    ),
    (0x0600, &[0xA2, 0x78, 0x20, 0x10, 0x06, 0x02]),
    (
        0x0610,
        &[0xCA, 0xF0, 0x03, 0x20, 0x10, 0x06, 0xE6, 0x10, 0x60],
    ),
    (0x0700, &[0xA9, 0x07, 0x48, 0xA9, 0x1F, 0x48, 0x60]),
    (0x0720, &[0xE6, 0x13, 0x02]),
    (0x0800, &[0x20, 0x10, 0x08, 0x02]),
    (0x0810, &[0xA9, 0x08, 0x48, 0xA9, 0x20, 0x48, 0x08, 0x40]),
    (0x0820, &[0xE6, 0x14, 0x02]),
    (0x0900, &[0x20, 0x10, 0x09, 0xE6, 0x15, 0x02]),
    (0x0910, &[0x60]),
    (0x0A00, &[0xA2, 0xFF, 0x9A, 0x20, 0x10, 0x05, 0x02]),
    (0x0B00, &[0xE6, 0x14, 0x40]),
    (
        0x0C00,
        &[
            0x20, 0x10, 0x04, 0xE6, 0x10, 0xD0, 0xF9, 0xE6, 0x13, 0xD0, 0xF5, 0xE6, 0x12, 0xA5,
            0x12, 0xC9, 0x11, 0xD0, 0xED, 0x02,
        ],
    ),
    (
        0x0D00,
        &[
            0x20, 0x10, 0x09, 0xE6, 0x10, 0xD0, 0xF9, 0xE6, 0x13, 0xD0, 0xF5, 0xE6, 0x12, 0xA5,
            0x12, 0xC9, 0x11, 0xD0, 0xED, 0x02,
        ],
    ),
];

#[test]
fn guest_stack_controls_calls_and_interrupts() {
    let mut mem = vec![0; 65536];
    for (pc, bytes) in STACK {
        mem[*pc..*pc + bytes.len()].copy_from_slice(bytes);
    }
    let opts = Options {
        map: IoMap::memory(),
        sync: SyncPolicy::Every,
        variant: Variant::Nmos,
    };
    let roots = [
        0x0400,
        0x0500,
        0x0600,
        0x0700,
        0x0720,
        0x0800,
        0x0820,
        0x0900,
        0x0A00,
        0x0B00,
        0x0C00,
        0x0D00,
        Entry::Nmi.addr(),
    ];
    let found = discover(&mem, &roots, &opts);
    let mut fe = Mos6502::new(IoMap::memory());
    fe.sync = SyncPolicy::Every;
    let out = emit(
        &fe,
        &functions(&found),
        &[],
        &EmitOptions {
            io_map: IoMap::memory(),
            enter_anywhere: Some(0xFFFF),
            unit_symbol: "mos6502_unit".into(),
            ..EmitOptions::default()
        },
    );
    assert_eq!(out.undefined, 0);
    let dir =
        Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("mos-stack-{}", std::process::id()));
    std::fs::create_dir_all(&dir).expect("scratch");
    let machine = MACHINE.replacen(
        "extern const rl_unit mos6502_unit;",
        &format!("extern const rl_unit mos6502_unit;\n{}", c_array(&mem)),
        1,
    );
    let Some(exe) = build(&dir, &out, &machine) else {
        return;
    };
    for (case, at, state) in [
        (
            "4",
            "0405",
            "rc=1 pend=3 state=3 a=00 s=ff p=34 mem=01,fd,00,00,00,00 acks=0 irqs=1 cycles=34",
        ),
        (
            "5",
            "0525",
            "rc=1 pend=3 state=3 a=11 s=ff p=37 mem=00,00,11,00,00,00 acks=0 irqs=1 cycles=24541117",
        ),
        (
            "6",
            "0605",
            "rc=1 pend=3 state=3 a=00 s=ff p=34 mem=78,00,00,00,00,00 acks=0 irqs=1 cycles=2524",
        ),
        (
            "7",
            "0722",
            "rc=1 pend=3 state=3 a=1f s=ff p=34 mem=00,00,00,01,00,00 acks=0 irqs=1 cycles=22",
        ),
        (
            "8",
            "0822",
            "rc=1 pend=3 state=3 a=20 s=fd p=34 mem=00,00,00,00,01,00 acks=0 irqs=1 cycles=31",
        ),
        (
            "9",
            "0905",
            "rc=1 pend=3 state=3 a=00 s=ff p=34 mem=00,00,00,00,01,01 acks=1 irqs=2 cycles=36",
        ),
        (
            "A",
            "0525",
            "rc=1 pend=3 state=3 a=11 s=ff p=37 mem=00,00,11,00,00,00 acks=1 irqs=2 cycles=24541140",
        ),
        (
            "C",
            "0c13",
            "rc=1 pend=3 state=3 a=11 s=ff p=37 mem=00,fd,11,00,00,00 acks=0 irqs=1 cycles=40138700",
        ),
        (
            "E",
            "0525",
            "rc=1 pend=3 state=3 a=11 s=ff p=37 mem=00,00,11,00,00,00 acks=100000 irqs=100001 cycles=26241123",
        ),
        (
            "D",
            "0d13",
            "rc=1 pend=3 state=3 a=11 s=ff p=37 mem=00,00,11,00,00,00 acks=0 irqs=1 cycles=22312908",
        ),
    ] {
        let run = relift_proc::command(&exe).arg(case).output().expect("run");
        let text = String::from_utf8_lossy(&run.stdout);
        let err = String::from_utf8_lossy(&run.stderr);
        eprintln!("{case}: {} {text}", run.status);
        assert!(
            run.status.success() && err.contains(&format!("JAM opcode 0x02 at guest pc 0x{at}")),
            "{case}: {} {text} {err}",
            run.status
        );
        assert_eq!(text.trim_end(), state);
    }
    let _ = std::fs::remove_dir_all(&dir);
}
