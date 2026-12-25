//! The model against MAME's minx core: every case `check/oracle/minx`
//! wrote (one instruction from a random state, per opcode of each page)
//! runs on the lifted template through the IR interpreter, and the
//! registers, flags, bank registers, next PC, memory, data accesses and
//! clock total are compared with MAME's.
//!
//! MAME departs from the Epson manual, which the model follows, in the
//! places [`deviation`] lists (`cpus/s1c88/README.md` gives each): a case
//! may differ from MAME only in the fields its deviation names. Every
//! other difference fails the test.
//!
//! The cases are read from the `.jsonl` files of the directory in
//! `RELIFT_MINX_VECTORS`; without it the test reports that and passes.
//!
//! ```sh
//! check/oracle/minx/build.sh MAME_SRC OUT/minx-step
//! OUT/minx-step 500 1 > VECTORS/all.jsonl
//! RELIFT_MINX_VECTORS=VECTORS cargo test -p relift-cpu-s1c88 --test minx -- --nocapture
//! ```

mod common;

use std::collections::BTreeMap;
use std::io::BufRead as _;

use common::Cpu;
use relift_cpu_s1c88::{Group, block_of, has_template, physical, regs};
use serde_json::Value;

const BA: u32 = 1 << 0;
const HL: u32 = 1 << 1;
const IX: u32 = 1 << 2;
const IY: u32 = 1 << 3;
const SP: u32 = 1 << 4;
const BR: u32 = 1 << 5;
const EP: u32 = 1 << 6;
const XP: u32 = 1 << 7;
const YP: u32 = 1 << 8;
const NB: u32 = 1 << 9;
const SC: u32 = 1 << 11;
const PC: u32 = 1 << 12;
const MEM: u32 = 1 << 13;
const CYC: u32 = 1 << 14;
const ALL: u32 = (1 << 15) - 1;

const NAMES: [&str; 15] = [
    "ba", "hl", "ix", "iy", "sp", "br", "ep", "xp", "yp", "nb", "cb", "sc", "pc", "mem", "cycles",
];

/// One documented departure of MAME from the manual.
struct Dev {
    id: &'static str,
    fields: u32,
}

const fn dev(id: &'static str, fields: u32) -> Option<Dev> {
    Some(Dev { id, fields })
}

/// The state a case starts from, as the model's registers.
struct Init {
    sc: u8,
    nb: u8,
    cb: u8,
    l: u8,
    a: u8,
    hl: u16,
    b0: u8,
}

/// Whether the condition of the conditional branch `op` holds (base page
/// E0-EF, 0xCE page E0-FF).
fn cond(page: u8, op: u8, sc: u8, cc: u8) -> Option<bool> {
    let (z, c, v, n) = (sc & 1 != 0, sc & 2 != 0, sc & 4 != 0, sc & 8 != 0);
    match (page, op) {
        (0, 0xE0..=0xEF) => Some(match op & 3 {
            0 => c,
            1 => !c,
            2 => z,
            _ => !z,
        }),
        (1, 0xE0..=0xFF) => {
            let lt = n != v;
            Some(match op & 0xF {
                0 => lt,
                1 => z || lt,
                2 => !(z || lt),
                3 => !lt,
                4 => v,
                5 => !v,
                6 => !n,
                7 => n,
                k => (cc >> (k & 3) & 1 != 0) == (k < 0xC),
            })
        }
        _ => None,
    }
}

/// The departure that explains a difference in case `page`/`op` from
/// state `i`, if any.
fn deviation(page: u8, op: u8, i: &Init, cc: u8) -> Option<Dev> {
    let decimal = i.sc & 0x30 != 0;
    let arith8 = match page {
        0 => op < 0x20,
        1 => op < 0x20 || (0xA4..=0xA7).contains(&op),
        _ => false,
    };
    if arith8 && decimal {
        return dev("decimal-unpack", ALL & !(CYC | PC));
    }
    let untaken = cond(page, op, i.sc, cc) == Some(false) || (page == 0 && op == 0xF5 && i.b0 == 1);
    if untaken && i.nb != i.cb {
        let extra = match (page, op) {
            (0, 0xF5) => SC | CYC,
            _ => 0,
        };
        return dev("untaken-branch-nb", NB | extra);
    }
    match (page, op) {
        (0, 0x8F) => dev("dec-sp-8bit", SP | SC),
        (0, 0xBC..=0xBF) => dev("cycles-ld-abs-rp", CYC),
        (0, 0xDF) => dev("upck", BA),
        (0, 0xF5) => dev("djr", SC | CYC),
        (0, 0xF8..=0xFA) => dev("cycles-ret", CYC),
        (0, 0xFB) => dev("cycles-call-abs", CYC),
        (0, 0xFC) => dev("int-vector", CYC | PC | MEM),
        (0, 0xFD) => dev("jp-vector", CYC | PC | MEM),
        (1, 0x00..=0x2F) | (1, 0x38..=0x3F) if op & 4 == 0 && op & 2 != 0 => {
            dev("index-l-signed", ALL & !(CYC | PC))
        }
        (1, 0x00..=0x3F) if op & 4 == 0 => dev("index-d-signed", ALL & !(CYC | PC)),
        (1, 0x30..=0x37) => dev("cycles-cp-hl", CYC),
        (1, 0x40..=0x63) | (1, 0x68..=0x6B) | (1, 0x78..=0x7B) => {
            dev("index-signed", ALL & !(CYC | PC))
        }
        (1, 0x80..=0x83) => dev("sla-v", SC),
        (1, 0x88..=0x8B) => dev("sra-v", SC),
        (1, 0xA4..=0xA7) => dev("neg-flags", SC),
        (1, 0xAE | 0xAF) => dev("cycles-halt", CYC),
        (1, 0xB8..=0xBA) => dev("cycles-xor-imm", CYC),
        (1, 0xBF) => dev("cycles-cp-br", CYC),
        (1, 0xC8) => dev("ld-a-nb", BA),
        (1, 0xD8) => dev("mlt-flags", SC),
        (1, 0xD9) => {
            if i.a == 0 {
                dev("div-zero", ALL & !(BA | IX | IY | BR | EP | XP | YP | NB))
            } else {
                dev("div", HL | SC)
            }
        }
        (1, 0xF3) => dev("cycles-cars-ge", CYC),
        (2, 0x60..=0x63) => dev("adc-sbc-imm", BA | HL | SC),
        (2, 0x70..=0x77) => dev("sp-d-signed", ALL & !(CYC | PC)),
        (2, 0xBC | 0xBD) => dev("cycles-pop-all", CYC),
        _ => {
            let _ = (i.l, i.hl);
            None
        }
    }
}

fn num(v: &Value, k: &str) -> u64 {
    v[k].as_u64().unwrap_or_else(|| panic!("no {k} in {v}"))
}

fn ram(v: &Value) -> BTreeMap<u32, u8> {
    v.as_array()
        .unwrap()
        .iter()
        .map(|p| (p[0].as_u64().unwrap() as u32, p[1].as_u64().unwrap() as u8))
        .collect()
}

/// MAME's E register gives F0 to F3 inverted, F0 in bit 7.
fn cc_of(e: u64) -> u8 {
    let e = e as u8;
    (0..4).fold(0, |acc, k| acc | ((!e >> (3 - k) & 1) << k))
}

const REGS: [(&str, relift_ir::Reg); 11] = [
    ("ba", regs::BA),
    ("hl", regs::HL),
    ("ix", regs::IX),
    ("iy", regs::IY),
    ("sp", regs::SP),
    ("br", regs::BR),
    ("ep", regs::EP),
    ("xp", regs::XP),
    ("yp", regs::YP),
    ("nb", regs::NB),
    ("cb", regs::CB),
];

/// Runs one case; the fields that differ from MAME.
fn run(case: &Value) -> (u8, u8, u32, Init, u8, bool) {
    let page = match case["page"].as_str().unwrap() {
        "base" => 0u8,
        "ce" => 1,
        _ => 2,
    };
    let op = num(case, "op") as u8;
    let ini = &case["initial"];
    let fin = &case["final"];
    let mut cpu = Cpu::new();
    cpu.bus.fill.set(0xA5);
    for (a, v) in ram(&case["ram"]) {
        cpu.bus.poke(a, v);
    }
    for (k, r) in REGS {
        cpu.set(r, u128::from(num(ini, k)));
    }
    let sc = num(ini, "sc") as u8;
    cpu.set_sc(sc);
    let cc = cc_of(num(ini, "cc"));
    cpu.set(regs::CC, u128::from(cc));
    let pc = num(ini, "pc") as u16;
    let at = block_of(pc, num(ini, "cb") as u8);
    let next = cpu.step(at);
    let mut diff = 0;
    for (i, (k, r)) in REGS.iter().enumerate() {
        if cpu.get(*r) as u64 != num(fin, k) {
            diff |= 1 << i;
        }
    }
    if u64::from(cpu.sc()) != num(fin, "sc") {
        diff |= SC;
    }
    if next != block_of(num(fin, "pc") as u16, num(fin, "cb") as u8) {
        diff |= PC;
    }
    let zero_carry = diff == SC
        && (u64::from(cpu.sc()) ^ num(fin, "sc")) == 1
        && cpu.get(regs::FZ) == 1
        && cpu.get(regs::FC) == 1;
    for (a, v) in ram(&case["ram_final"]) {
        if cpu.bus.peek(a) != v {
            diff |= MEM;
        }
    }
    let mut ours: Vec<(bool, u32, u8)> = cpu
        .bus
        .log
        .borrow()
        .iter()
        .map(|(w, a, v, _)| (*w, *a, *v))
        .collect();
    let mut theirs = Vec::new();
    let mut expect = pc;
    let mut fetching = true;
    for acc in case["accesses"].as_array().unwrap() {
        let (w, a, v) = (
            acc[0].as_u64().unwrap() == 1,
            acc[1].as_u64().unwrap() as u32,
            acc[2].as_u64().unwrap() as u8,
        );
        let fetch_at = physical(block_of(expect, num(ini, "cb") as u8));
        if fetching && !w && a == fetch_at {
            expect = expect.wrapping_add(1);
            continue;
        }
        fetching = !w;
        theirs.push((w, a, v));
    }
    ours.sort_unstable();
    theirs.sort_unstable();
    if ours != theirs {
        diff |= MEM;
    }
    if cpu.bus.clock.get() != num(case, "cycles") {
        diff |= CYC;
    }
    let i = Init {
        sc,
        nb: num(ini, "nb") as u8,
        cb: num(ini, "cb") as u8,
        l: num(ini, "hl") as u8,
        a: num(ini, "ba") as u8,
        hl: num(ini, "hl") as u16,
        b0: (num(ini, "ba") >> 8) as u8,
    };
    (page, op, diff, i, cc, zero_carry)
}

#[derive(Default)]
struct Tally {
    undefined: usize,
    cases: usize,
    exact: usize,
    explained: BTreeMap<&'static str, usize>,
}

#[test]
fn the_model_matches_mame_except_where_mame_departs_from_the_manual() {
    let Some(dir) = std::env::var_os("RELIFT_MINX_VECTORS") else {
        eprintln!("RELIFT_MINX_VECTORS is not set: no MAME cases to compare");
        return;
    };
    let mut files: Vec<_> = std::fs::read_dir(&dir)
        .expect("RELIFT_MINX_VECTORS is a directory")
        .map(|e| e.unwrap().path())
        .filter(|p| p.extension().is_some_and(|e| e == "jsonl"))
        .collect();
    files.sort();
    assert!(!files.is_empty(), "no .jsonl files in {dir:?}");
    let mut tally: [Tally; 3] = Default::default();
    let mut bad: BTreeMap<(u8, u8), (usize, u32, String)> = BTreeMap::new();
    for f in files {
        let r = std::io::BufReader::new(std::fs::File::open(&f).unwrap());
        for line in r.lines() {
            let line = line.unwrap();
            let case: Value = serde_json::from_str(&line).unwrap();
            let (page, g) = match case["page"].as_str().unwrap() {
                "base" => (0usize, Group::Base),
                "ce" => (1, Group::Ce),
                _ => (2, Group::Cf),
            };
            if !has_template(g, num(&case, "op") as u8) {
                tally[page].undefined += 1;
                continue;
            }
            let (page, op, diff, init, cc, zero_carry) = run(&case);
            let t = &mut tally[usize::from(page)];
            t.cases += 1;
            if diff == 0 {
                t.exact += 1;
                continue;
            }
            let d = if zero_carry {
                dev("zero-with-carry", SC)
            } else {
                deviation(page, op, &init, cc)
            };
            match d {
                Some(d) if diff & !d.fields == 0 => *t.explained.entry(d.id).or_default() += 1,
                _ => {
                    let e = bad.entry((page, op)).or_insert((0, 0, line.clone()));
                    e.0 += 1;
                    e.1 |= diff;
                }
            }
        }
    }
    for (name, t) in ["base", "ce", "cf"].iter().zip(&tally) {
        eprintln!(
            "{name}: {} cases ({} more on opcodes the manual leaves undefined, not compared), {} equal to MAME, {} differ as documented {:?}",
            t.cases,
            t.undefined,
            t.exact,
            t.explained.values().sum::<usize>(),
            t.explained
        );
    }
    for ((page, op), (n, diff, line)) in &bad {
        let fields: Vec<_> = (0..15)
            .filter(|i| diff >> i & 1 != 0)
            .map(|i| NAMES[i])
            .collect();
        eprintln!("page {page} op {op:#04x}: {n} cases differ in {fields:?}; first: {line}");
    }
    assert!(
        bad.is_empty(),
        "{} opcodes differ from MAME without a documented reason",
        bad.len()
    );
}
