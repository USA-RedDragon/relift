//! A synthetic Neo Geo Pocket Color cartridge built here (the SNK header and
//! hand-assembled TLCS-900/H code that sets three palette colors, draws one
//! tile, sets its VBlank user vector, calls `VECT_RTCGET` through `SWI 1`
//! and enables interrupts) lifted with the TLCS-900/H frontend under the
//! machine's I/O map, emitted as C and linked with the runtime's core, the
//! TLCS-900/H layer, the machine and the BIOS in C. It runs four frames;
//! the clock bytes the call wrote, the VBlank count its handler kept, the
//! picture's pixels and hash, and the BIOS's counts are checked. Skipped
//! with a note when neither clang nor zig is on `PATH`.

use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::path::{Path, PathBuf};

use relift_cpu_tlcs900h::{ENTRY, HALF, Options, SyncPolicy, Tlcs900h, lift_bytes};
use relift_emit::{Function, Insn, Options as EmitOptions, Output, emit};
use relift_ir::{AddrClass, Block, Flow, IoMap, IoRange, Next};

const CART: usize = 0x20_0000;
const START: usize = 0x20_0040;

fn header() -> Vec<u8> {
    let mut h = Vec::new();
    h.extend_from_slice(b" LICENSED BY SNK CORPORATION");
    h.extend_from_slice(&(START as u32).to_le_bytes());
    h.extend_from_slice(&[0x00, 0x00, 0x01, 0x10]);
    h.extend_from_slice(b"RELIFT TEST ");
    h.extend_from_slice(&[0; 16]);
    h
}

fn program(handler: u32) -> Vec<u8> {
    let mut p = vec![0x08, 0x6F, 0x4E];
    for (at, color) in [
        (0x8282u16, 0x000Fu16),
        (0x8284, 0x00F0),
        (0x8286, 0x0F00),
        (0x9000, 0x0001),
    ] {
        p.extend_from_slice(&[
            0xF1,
            at as u8,
            (at >> 8) as u8,
            0x02,
            color as u8,
            (color >> 8) as u8,
        ]);
    }
    for row in 0..8u16 {
        let at = 0xA010 + 2 * row;
        p.extend_from_slice(&[0xF1, at as u8, (at >> 8) as u8, 0x02, 0xE4, 0x1B]);
    }
    p.push(0x40);
    p.extend_from_slice(&handler.to_le_bytes());
    p.extend_from_slice(&[0xF1, 0xCC, 0x6F, 0x60]);
    p.extend_from_slice(&[0xC7, 0x31, 0xAA]);
    p.extend_from_slice(&[0xE7, 0x3C, 0x03, 0x00, 0x41, 0x00, 0x00]);
    p.push(0xF9);
    p.extend_from_slice(&[0x06, 0x00]);
    p.extend_from_slice(&[0x68, 0xFE]);
    p
}

const HANDLER: &[u8] = &[0xC1, 0x00, 0x42, 0x61, 0x08, 0x6F, 0x4E, 0x07];

fn cartridge() -> (Vec<u8>, u32) {
    let handler = (START + program(0).len()) as u32;
    let mut rom = vec![0xFFu8; 0x1000];
    let h = header();
    rom[..h.len()].copy_from_slice(&h);
    let p = program(handler);
    let at = START - CART;
    rom[at..at + p.len()].copy_from_slice(&p);
    let hat = handler as usize - CART;
    rom[hat..hat + HANDLER.len()].copy_from_slice(HANDLER);
    (rom, handler)
}

fn ngp_map() -> IoMap {
    let dev = |first: u64, last: u64, read: AddrClass| IoRange {
        first,
        last,
        read,
        write: AddrClass::Device,
    };
    IoMap {
        ranges: vec![
            dev(0x00, 0xFF, AddrClass::Device),
            dev(0x8000, 0xBFFF, AddrClass::Device),
            dev(0x20_0000, 0x3F_FFFF, AddrClass::Memory),
            dev(0x80_0000, 0x9F_FFFF, AddrClass::Memory),
            dev(0xFF_0000, 0xFF_FFFF, AddrClass::Memory),
        ],
        default: AddrClass::Memory,
    }
}

const FRAMES: u32 = 4;

const MACHINE: &str = r#"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <relift/tlcs900h/abi.h>
#include <tlcs900h.h>
#include <ngprun.h>

extern const rl_unit ngp_unit;

static int frames;

static bool stop_at(rl_ngp *h, uint64_t f)
{
    (void)h;
    frames = (int)f + 1;
    return f + 1 >= FRAMES;
}

int main(void)
{
    if (rl_core_init(rl_ngp_guest(), rl_tlcs900h_cpu()) != 0) return 10;
    rl_units_reset();
    const rl_unit *list[] = {&ngp_unit};
    if (rl_units_register(list, 1) != 0) return 11;
    static rl_ngp h;
    ngp_config cfg = {.color = true, .rom = ROM, .rom_len = sizeof ROM, .clock = {0x26, 0x12, 0x24, 0x10, 0x20, 0x30, 4}};
    if (rl_ngp_init(&h, &cfg, NULL) != 0) return 12;
    h.on_frame = stop_at;
    int rc = rl_ngp_run(&h);
    uint64_t hash = 1469598103934665603ull;
    for (size_t i = 0; i < NGP_KGE_WIDTH * NGP_KGE_HEIGHT; i++) {
        hash ^= h.picture[i];
        hash *= 1099511628211ull;
    }
    printf("rc=%d kind=%u frames=%d rtc=%02x%02x%02x%02x%02x%02x%02x vblanks=%u calls=%u fwd=%u unset=%u iff=%u px=%06x,%06x,%06x,%06x,%06x hash=%016llx\n",
           rc, (unsigned)rl_common(h.ctx)->pend.kind, frames, h.mem[0x4100], h.mem[0x4101], h.mem[0x4102], h.mem[0x4103],
           h.mem[0x4104], h.mem[0x4105], h.mem[0x4106], h.mem[0x4200], h.bios.calls[2], h.bios.forwarded, h.bios.unset,
           h.ctx->iff, h.picture[0], h.picture[1], h.picture[2], h.picture[3], h.picture[8], (unsigned long long)hash);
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
    for dir_name in ["guests/ngp", "guests/ngp/run"] {
        for entry in std::fs::read_dir(rt.join(dir_name)).expect("lists the machine") {
            let p = entry.expect("entry").path();
            if p.extension().and_then(|e| e.to_str()) == Some("c") {
                sources.push(p);
            }
        }
    }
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
        format!("-I{}", rt.join("guests/ngp").display()),
        format!("-I{}", rt.join("guests/ngp/run").display()),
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

fn rom_c(rom: &[u8]) -> String {
    let body: Vec<String> = rom.iter().map(|b| format!("{b:#04x}")).collect();
    format!(
        "#define FRAMES {FRAMES}\nstatic const uint8_t ROM[] = {{{}}};\n",
        body.join(",")
    )
}

#[test]
fn synthetic_cartridge_runs_lifted_on_the_machine_and_bios() {
    let (rom, handler) = cartridge();
    let mut mem = vec![0u8; 0x100_0000];
    mem[CART..CART + rom.len()].copy_from_slice(&rom);
    let map = ngp_map();
    let opts = Options {
        map: map.clone(),
        sync: SyncPolicy::Every,
        prefetch: true,
    };
    let roots = vec![START as u64, u64::from(handler), ENTRY + 0x2C / 4];
    let found = discover(&mem, &roots, &opts);
    assert!(found.iter().any(|f| f.entry == u64::from(handler)));
    assert!(found.iter().all(|f| f.entry & HALF == 0));
    assert!(
        found
            .iter()
            .flat_map(|f| f.blocks.keys())
            .all(|k| *k & 0xFF_FFFF < 0xFF_0000),
        "nothing in the BIOS area is lifted"
    );

    let mut fe = Tlcs900h::new(map.clone());
    fe.sync = SyncPolicy::Every;
    fe.prefetch = true;
    let fns = functions(&found);
    let out = emit(
        &fe,
        &fns,
        &[],
        &EmitOptions {
            io_map: map,
            unit_symbol: "ngp_unit".into(),
            ..EmitOptions::default()
        },
    );
    assert_eq!(out.undefined, 0, "every instruction is expressed");

    let dir =
        Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("ngp-emit-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    let machine = MACHINE.replacen(
        "extern const rl_unit ngp_unit;",
        &format!("extern const rl_unit ngp_unit;\n{}", rom_c(&rom)),
        1,
    );
    let Some(exe) = build(&dir, &out, &machine) else {
        return;
    };
    let run = relift_proc::command(&exe).output().expect("runs");
    let text = String::from_utf8_lossy(&run.stdout).to_string();
    assert!(
        run.status.success(),
        "{text}\n{}",
        String::from_utf8_lossy(&run.stderr)
    );
    assert_eq!(text.trim_end(), EXPECTED, "{text}");
    let _ = std::fs::remove_dir_all(&dir);
}

/// Four frames: the clock bytes `VECT_RTCGET` wrote (BCD year to second,
/// then the weekday with the leap-year bits), three VBlanks through the BIOS
/// to the user vector (the fourth frame's edge ends the run first), the
/// tile's first pixels transparent, red, green and blue on a black screen.
const EXPECTED: &str = "rc=1 kind=3 frames=4 rtc=26122410203024 vblanks=3 calls=1 fwd=3 unset=0 iff=0 px=000000,ff0000,00ff00,0000ff,000000 hash=e1388af8bfef5213";
