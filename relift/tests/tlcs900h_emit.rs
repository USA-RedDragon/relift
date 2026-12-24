//! A hand-assembled TLCS-900/H program lifted with the TLCS-900/H frontend
//! (a sync point after every instruction) together with the interrupt entry
//! blocks it can take, emitted as C, linked with the runtime's core, the
//! TLCS-900/H layer and a mock machine, and run. Two runs: a timer raises a
//! level-3 interrupt while the CPU waits in `HALT`; and a micro-DMA start
//! ends the `HALT`, moves one byte and its end-of-transfer interrupt runs the
//! handler. Registers, the bank RFP selects, memory, the stacked return
//! address, IFF and the clock count are checked. Skipped with a note when
//! neither clang nor zig is on `PATH`.

use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::path::{Path, PathBuf};

use relift_cpu_tlcs900h::{ENTRY, HALF, Options, SyncPolicy, Tlcs900h, lift_bytes};
use relift_emit::{Function, Insn, Options as EmitOptions, Output, emit};
use relift_ir::{Block, Flow, IoMap, Next};

const MAIN: usize = 0x2000;
const HANDLER: usize = 0x3000;

/// Address and bytes of each part of the program image.
const PARTS: &[(usize, &[u8])] = &[
    (
        MAIN,
        &[
            0x47, 0x00, 0x60, 0x00, 0x00, 0x40, 0x11, 0x11, 0x11, 0x11, 0x0C, 0x40, 0x22, 0x22,
            0x22, 0x22, 0x06, 0x00, 0x05, 0xC1, 0x30, 0x80, 0x21, 0xF1, 0x10, 0x80, 0x41, 0x0E,
        ],
    ),
    (
        HANDLER,
        &[
            0xC1, 0x20, 0x80, 0x21, 0xF1, 0x30, 0x80, 0x41, 0x40, 0x33, 0x33, 0x33, 0x33, 0x07,
        ],
    ),
    (0x8020, &[0x5A]),
    (0x9000, &[0xC3]),
    (0xFF_FF28, &[0x00, 0x30, 0x00, 0x00]),
    (0xFF_FF74, &[0x00, 0x30, 0x00, 0x00]),
];

const MACHINE: &str = r#"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <relift/tlcs900h/abi.h>
#include <tlcs900h.h>

extern const rl_unit tlcs900h_unit;

static const rl_guest_desc guest = {.name = "synthetic", .page_size = 0x1000, .address_bits = 26, .tick_hz = 6144000};
static uint8_t *mem;
static rl_ctx *ctx;
static uint8_t on_timer, on_dma, on_tc0;
static int acks, ends;

static unsigned pending(void *o, rl_tlcs900h_source *out, unsigned max)
{
    (void)o;
    unsigned n = 0;
    if (on_timer && n < max) out[n++] = (rl_tlcs900h_source){0x28, 3, 0};
    if (on_dma && n < max) out[n++] = (rl_tlcs900h_source){0x2C, 0, 0};
    if (on_tc0 && n < max) out[n++] = (rl_tlcs900h_source){0x74, 3, 0};
    return n;
}
static void ack(void *o, uint8_t v)
{
    (void)o;
    acks++;
    if (v == 0x28) on_timer = 0;
    if (v == 0x2C) on_dma = 0;
    if (v == 0x74) on_tc0 = 0;
}
static void dma_end(void *o, unsigned ch) { (void)o; (void)ch; ends++; on_tc0 = 1; }

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s; (void)when;
    if (e->opaque) on_dma = 1; else on_timer = 1;
    rl_tlcs900h_update(ctx);
}

int main(int argc, char **argv)
{
    int dma = argc > 1 && !strcmp(argv[1], "dma");
    mem = calloc(1, 0x1000000);
    if (!mem) return 9;
    if (rl_core_init(&guest, rl_tlcs900h_cpu()) != 0) return 10;
    rl_units_reset();
    const rl_unit *list[] = {&tlcs900h_unit};
    if (rl_units_register(list, 1) != 0) return 11;
    static const rl_tlcs900h_ints ints = {.pending = pending, .ack = ack, .dma_end = dma_end};
    struct rl_thread *t = rl_thread_alloc();
    rl_sched *sched = rl_sched_create(NULL);
    rl_sched_cpu *k = rl_sched_add_cpu(sched, 1);
    if (!t || !sched || !k || rl_tlcs900h_attach(k, t, &ints) != 0) return 12;
    ctx = t->ctx;
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(sched, &dev);
    rl_event ev = {.fire = fire, .dev = &dev, .opaque = dma ? &dev : NULL};
    rl_sched_post(sched, &ev, 1000);
    for (size_t i = 0; i < sizeof PARTS_AT / sizeof PARTS_AT[0]; i++)
        memcpy(mem + PARTS_AT[i], PARTS[i], PARTS_LEN[i]);
    if (dma) {
        ctx->dmas0 = 0x9000;
        ctx->dmad0 = 0x9100;
        ctx->dmam0 = 1u;
        rl_tlcs900h_set_dmav(ctx, 0, 0x2C);
    }
    rl_sched_run(k);
    rl_ctx *c = ctx;
    int rc = rl_tlcs900h_run(c, mem, 0x2000);
    printf("rc=%d xwa=%08x b0xwa=%08x rfp=%u iff=%u xsp=%06x ret=%08x sr=%04x intnest=%u mem=%02x,%02x,%02x dmad0=%06x dmam0=%08x dmav0=%02x acks=%d ends=%d cycles=%llu irqs=%u\n",
           rc, c->xwa, c->b0xwa, c->rfp, c->iff, c->xsp, (unsigned)(mem[0x5FFC] | mem[0x5FFD] << 8 | mem[0x5FFE] << 16 | (unsigned)mem[0x5FFF] << 24),
           (unsigned)(mem[0x5FFA] | mem[0x5FFB] << 8), c->intnest, mem[0x8010], mem[0x8030], mem[0x9100], c->dmad0, c->dmam0,
           c->dmav[0], acks, ends, (unsigned long long)rl_sched_cycles(k), rl_sched_get_stats(sched)->irqs);
    return 0;
}
"#;

struct Found {
    entry: u64,
    blocks: BTreeMap<u64, Block>,
}

fn bytes_at(mem: &[u8], pc: u64) -> [u8; 12] {
    let a = (pc & 0xFF_FFFF) as usize;
    let mut w = [0u8; 12];
    for (k, b) in w.iter_mut().enumerate() {
        *b = mem[(a + k) & 0xFF_FFFF];
    }
    w
}

fn root(sets: &mut [usize], x: usize) -> usize {
    let mut r = x;
    while sets[r] != r {
        r = sets[r];
    }
    sets[x] = r;
    r
}

/// Lifts every block reachable from `roots` by recursive descent; call
/// targets and the vectors of entries are function entries, jumps and
/// fall-through join blocks into one function.
fn discover(mem: &[u8], roots: &[u64], opts: &Options) -> Vec<Found> {
    let mut blocks: BTreeMap<u64, Block> = BTreeMap::new();
    let mut jumps: Vec<(u64, u64)> = Vec::new();
    let mut entries: BTreeSet<u64> = roots.iter().copied().collect();
    let mut work: Vec<u64> = roots.to_vec();
    while let Some(key) = work.pop() {
        if blocks.contains_key(&key) {
            continue;
        }
        let entry_block = key & !0xFF_FFFF == ENTRY;
        let l =
            lift_bytes(&bytes_at(mem, key), key, opts).unwrap_or_else(|e| panic!("{key:#x}: {e}"));
        let targets: Vec<u64> = match l.block.exit.next {
            Next::Const(n) => vec![n],
            Next::Select {
                taken, not_taken, ..
            } => vec![taken, not_taken],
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
            _ if entry_block => {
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
    let keys: Vec<u64> = blocks.keys().copied().collect();
    let index: HashMap<u64, usize> = keys.iter().enumerate().map(|(i, k)| (*k, i)).collect();
    let mut sets: Vec<usize> = (0..keys.len()).collect();
    for (a, b) in &jumps {
        if entries.contains(b) {
            continue;
        }
        if let (Some(i), Some(j)) = (index.get(a), index.get(b)) {
            let (x, y) = (root(&mut sets, *i), root(&mut sets, *j));
            sets[x.max(y)] = x.min(y);
        }
    }
    let mut groups: BTreeMap<usize, Vec<u64>> = BTreeMap::new();
    for (i, k) in keys.iter().enumerate() {
        groups.entry(root(&mut sets, i)).or_default().push(*k);
    }
    let mut out = Vec::new();
    for (_, members) in groups {
        let heads: Vec<u64> = members
            .iter()
            .copied()
            .filter(|k| entries.contains(k))
            .collect();
        assert!(heads.len() <= 1, "{heads:x?} share a function");
        let Some(&entry) = heads.first() else {
            continue;
        };
        out.push(Found {
            entry,
            blocks: members.iter().map(|k| (*k, blocks[k].clone())).collect(),
        });
    }
    out.sort_by_key(|f| f.entry);
    out
}

fn functions(found: &[Found]) -> Vec<Function<'_>> {
    found
        .iter()
        .map(|f| {
            let last = f
                .blocks
                .keys()
                .filter(|k| **k & !0xFF_FFFF == 0)
                .max()
                .copied()
                .unwrap_or(f.entry);
            Function {
                entry: f.entry,
                name: format!("F_{:x}", f.entry),
                guest_name: None,
                span: last.saturating_sub(f.entry & 0xFF_FFFF) + 12,
                insts: f
                    .blocks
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
    sources.push(rt.join("cpus/tlcs900h/tlcs900h.c"));
    let mut flags: Vec<String> = vec![
        "-std=gnu11".into(),
        "-O1".into(),
        "-w".into(),
        "-D_GNU_SOURCE".into(),
        "-DRL_BUILDING_RUNTIME".into(),
        format!("-I{}", rt.join("core/include").display()),
        format!("-I{}", rt.join("core").display()),
        format!("-I{}", rt.join("cpus/tlcs900h/include").display()),
        format!("-I{}", rt.join("cpus/tlcs900h").display()),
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

fn parts_c() -> String {
    let mut s = String::new();
    let at: Vec<String> = PARTS.iter().map(|(a, _)| format!("{a:#x}")).collect();
    let len: Vec<String> = PARTS.iter().map(|(_, b)| b.len().to_string()).collect();
    s.push_str(&format!(
        "static const size_t PARTS_AT[] = {{{}}};\nstatic const size_t PARTS_LEN[] = {{{}}};\nstatic const uint8_t *const PARTS[] = {{",
        at.join(","),
        len.join(",")
    ));
    for (_, bytes) in PARTS {
        let body: Vec<String> = bytes.iter().map(|b| format!("{b:#04x}")).collect();
        s.push_str(&format!("(const uint8_t[]){{{}}},", body.join(",")));
    }
    s.push_str("};\n");
    s
}

#[test]
fn halt_interrupt_and_micro_dma_in_emitted_c() {
    let mut mem = vec![0u8; 0x100_0000];
    for (at, bytes) in PARTS {
        mem[*at..*at + bytes.len()].copy_from_slice(bytes);
    }
    let opts = Options {
        map: IoMap::memory(),
        sync: SyncPolicy::Every,
        prefetch: false,
    };
    let mut roots = vec![MAIN as u64, ENTRY + 0x28 / 4, ENTRY + 0x74 / 4];
    for v in [0xFF_FF28usize, 0xFF_FF74] {
        roots.push(u64::from(u32::from_le_bytes(
            mem[v..v + 4].try_into().expect("4 bytes"),
        )));
    }
    let found = discover(&mem, &roots, &opts);
    assert!(found.iter().any(|f| f.entry == HANDLER as u64));
    assert!(found.iter().all(|f| f.entry & HALF == 0));

    let mut fe = Tlcs900h::new(IoMap::memory());
    fe.sync = SyncPolicy::Every;
    let fns = functions(&found);
    let out = emit(
        &fe,
        &fns,
        &[],
        &EmitOptions {
            io_map: IoMap::memory(),
            unit_symbol: "tlcs900h_unit".into(),
            ..EmitOptions::default()
        },
    );
    assert_eq!(out.undefined, 0, "every instruction is expressed");

    let dir = Path::new(env!("CARGO_TARGET_TMPDIR"))
        .join(format!("tlcs900h-emit-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    let machine = MACHINE.replacen(
        "extern const rl_unit tlcs900h_unit;",
        &format!("extern const rl_unit tlcs900h_unit;\n{}", parts_c()),
        1,
    );
    let Some(exe) = build(&dir, &out, &machine) else {
        return;
    };
    let run = |arg: &str| {
        let run = relift_proc::command(&exe).arg(arg).output().expect("runs");
        let text = String::from_utf8_lossy(&run.stdout).to_string();
        assert!(
            run.status.success(),
            "{text}\n{}",
            String::from_utf8_lossy(&run.stderr)
        );
        text
    };
    let timer = run("timer");
    let dma = run("dma");
    assert_eq!(
        timer.trim_end(),
        "rc=0 xwa=3333335a b0xwa=11111111 rfp=1 iff=0 xsp=006004 ret=00002013 sr=8900 intnest=0 mem=5a,5a,00 dmad0=000000 dmam0=00000000 dmav0=00 acks=1 ends=0 cycles=1132 irqs=1",
        "{timer}"
    );
    assert_eq!(
        dma.trim_end(),
        "rc=0 xwa=3333335a b0xwa=11111111 rfp=1 iff=0 xsp=006004 ret=00002013 sr=8900 intnest=0 mem=5a,5a,c3 dmad0=009101 dmam0=00000000 dmav0=00 acks=2 ends=1 cycles=1144 irqs=1",
        "{dma}"
    );
    let _ = std::fs::remove_dir_all(&dir);
}
