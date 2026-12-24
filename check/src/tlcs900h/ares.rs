//! `--oracle ares-tlcs900h`: random states for the TLCS-900H core of ares (a
//! separate process, `check/oracle/ares/tlcs900h-step`), and the comparison
//! of its results with the lifted templates on the IR interpreter.
//!
//! A form is a first byte and an opcode byte the templates define: every
//! base opcode, and every opcode of every page under every prefix byte, so
//! every addressing mode (the register-code forms of `0xC3`-style prefixes
//! and the pre-decrement and post-increment sizes are drawn at random per
//! state). The mode bytes and operands are random, and so is every byte of
//! memory a case does not give (the oracle's `fill_seed`). LDIR, LDDR,
//! CPIR and CPDR get a BC of 1 to 8, so a repeat ends after a few rounds.
//!
//! ares fetches instruction bytes through its prefetch queue, word-aligned
//! and up to three bytes ahead, so its code fetches depend on the queue and
//! not on the instruction; they are left out. The data reads and writes are
//! compared in order with address, width, value and the clock count when
//! they happen, and so are every register of every bank, SR, F', PC, the
//! bytes written and the instruction's clock total.
//!
//! `--ngp-bus` gives every state a two-speed bus as the Neo Geo Pocket has
//! (the instruction's pages at one speed, the rest at another, 8- or 16-bit)
//! and a prefetch queue and counter to start from, and lifts with the
//! prefetch queue model: the clock counts then include the fetches and the
//! wait states, and the queue and counter left are compared too.

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::path::PathBuf;

use relift_cpu_tlcs900h::{Group, LiftError, has_template, page};

use super::cpu::{Cpu, Speed, StepError};
use crate::z80::ares::run_oracle;
use crate::z80::json::{self, J};
use crate::z80::mutate::Mutation;

const GROUPS: [&str; 9] = [
    "base", "src.B", "src.W", "src.L", "reg.B", "reg.W", "reg.L", "dst", "entry",
];

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }

    fn below(&mut self, n: u64) -> u64 {
        self.next() % n
    }

    fn byte(&mut self) -> u8 {
        self.next() as u8
    }

    fn value(&mut self) -> u64 {
        const EDGES: [u64; 11] = [
            0,
            1,
            0xFF,
            0x80,
            0x7F,
            0xFFFF,
            0x8000,
            0x7FFF,
            0xFFFF_FFFF,
            0x8000_0000,
            0x7FFF_FFFF,
        ];
        if self.below(5) == 0 {
            EDGES[self.below(11) as usize]
        } else {
            self.next() & 0xFFFF_FFFF
        }
    }

    fn pointer(&mut self) -> u64 {
        const EDGES: [u64; 8] = [
            0,
            1,
            0xFF,
            0xFFFF,
            0xFF_FFFF,
            0xFFFF_FFFF,
            0x8000_0000,
            0x7FFF_FFFF,
        ];
        match self.below(4) {
            0 => 0x1000 + self.below(0x1000),
            1 => self.next() & 0xFF_FFFF,
            2 => self.next() & 0xFFFF_FFFF,
            _ => EDGES[self.below(8) as usize],
        }
    }
}

/// The group a form's name gives: its first byte's page.
fn group_of(b0: u8) -> Group {
    page(b0)
}

/// Whether the prefix byte `b0` selects a page with an addressing mode
/// that decodes.
fn prefix_ok(b0: u8) -> bool {
    !matches!(b0, 0xC6 | 0xD6 | 0xE6 | 0xF6)
}

/// The forms: first byte and opcode byte, every one with a template, but
/// CPIR and CPDR with XBC as the pointer: the pointer and the count then
/// cancel, so the repeat ends only on a match, and ares runs it inside one
/// step until its log fills memory.
pub fn forms() -> Vec<(u8, u8)> {
    let mut out = Vec::new();
    for b0 in 0..=255u8 {
        let g = group_of(b0);
        if g == Group::Base {
            if has_template(Group::Base, b0) {
                out.push((b0, b0));
            }
            continue;
        }
        if !prefix_ok(b0) {
            continue;
        }
        for code in 0..=255u8 {
            let endless = b0 & 7 == 1
                && matches!(g, Group::SrcB | Group::SrcW)
                && matches!(code, 0x15 | 0x17);
            if has_template(g, code) && !endless {
                out.push((b0, code));
            }
        }
    }
    out
}

/// A register code that names a register: a bank's (0x00-0x3F), the
/// previous bank's (0xD0-0xDF), the current bank's or XIX to XSP
/// (0xE0-0xFF).
fn reg_code(rng: &mut Rng) -> u8 {
    let c = rng.byte();
    if (0x40..0xD0).contains(&c) {
        c & 0x3F
    } else {
        c
    }
}

/// The mode bytes after the first byte `b0`, at random.
fn mode_bytes(rng: &mut Rng, b0: u8) -> Vec<u8> {
    let mut v = Vec::new();
    let g = group_of(b0);
    if matches!(g, Group::RegB | Group::RegW | Group::RegL) {
        if b0 & 0x0F == 7 {
            let align = match g {
                Group::RegW => 0xFE,
                Group::RegL => 0xFC,
                _ => 0xFF,
            };
            v.push(reg_code(rng) & align);
        }
        return v;
    }
    if b0 < 0xC0 {
        if b0 & 8 != 0 {
            v.push(rng.byte());
        }
        return v;
    }
    match b0 & 0x0F {
        0 => v.push(rng.byte()),
        1 => v.extend([rng.byte(), rng.byte()]),
        2 => v.extend([rng.byte(), rng.byte(), rng.byte()]),
        3 => match rng.below(if b0 == 0xF3 { 5 } else { 4 }) {
            0 => v.push(reg_code(rng) & 0xFC),
            1 => v.extend([(reg_code(rng) & 0xFC) | 1, rng.byte(), rng.byte()]),
            2 => v.extend([0x03, reg_code(rng), reg_code(rng)]),
            3 => v.extend([0x07, reg_code(rng), reg_code(rng)]),
            _ => v.extend([0x13, rng.byte(), rng.byte()]),
        },
        _ => v.push((reg_code(rng) & 0xFC) | rng.below(3) as u8),
    }
    v
}

fn regs_json(rng: &mut Rng, pc: u64, short_bc: bool) -> String {
    let mut o = String::from("{");
    for b in 0..4 {
        for r in ["XWA", "XBC", "XDE", "XHL"] {
            let mut v = rng.value();
            if short_bc && r == "XBC" {
                v = (v & !0xFFFF) | (1 + rng.below(8));
            }
            let _ = write!(o, "\"{r}{b}\":{v},");
        }
    }
    for r in ["XIX", "XIY", "XIZ"] {
        let _ = write!(o, "\"{r}\":{},", rng.pointer());
    }
    let _ = write!(o, "\"XSP\":{},", 0x2000 + rng.below(0xFF_0000 - 0x2000));
    let _ = write!(o, "\"PC\":{pc},");
    let sr = 0x8800 | rng.below(8) << 12 | rng.below(4) << 8 | u64::from(rng.byte() & 0xD7);
    let _ = write!(o, "\"SR\":{sr},\"FP\":{},", rng.byte() & 0xD7);
    for n in 0..4 {
        let _ = write!(
            o,
            "\"DMAS{n}\":{},\"DMAD{n}\":{},\"DMAC{n}\":{},\"DMAM{n}\":{},",
            rng.next() & 0xFF_FFFF,
            rng.next() & 0xFF_FFFF,
            rng.next() & 0xFFFF,
            rng.next() & 0xFFFF
        );
    }
    let _ = write!(o, "\"INTNEST\":{}}}", rng.next() & 0xFFFF);
    o
}

const CODE_SPEEDS: [u8; 3] = [0x82, 0x84, 0x86];
const DATA_SPEEDS: [u8; 6] = [0x02, 0x82, 0x84, 0x86, 0x04, 0x80];

/// The bus fields of a state on the two-speed bus.
fn ngp_bus(rng: &mut Rng) -> String {
    format!(
        ",\"speed_code\":{},\"speed_data\":{},\"pic\":{},\"piq\":{}",
        CODE_SPEEDS[rng.below(3) as usize],
        DATA_SPEEDS[rng.below(6) as usize],
        rng.below(13),
        rng.below(4)
    )
}

fn one_state(rng: &mut Rng, b0: u8, code: u8, k: usize, ngp: bool) -> String {
    let mut pc = 0x100 + rng.below(0xFF_0000 - 0x100);
    if rng.next() & 1 == 0 {
        pc &= !1;
    }
    let mut bytes = vec![b0];
    let g = group_of(b0);
    if g != Group::Base {
        bytes.extend(mode_bytes(rng, b0));
        bytes.push(code);
    }
    let reg = matches!(g, Group::RegB | Group::RegW | Group::RegL);
    if reg && matches!(code, 0x20..=0x24 | 0x30..=0x34) {
        bytes.push(rng.byte() & if g == Group::RegB { 7 } else { 0x0F });
    }
    if reg && matches!(code, 0x2E | 0x2F) && rng.below(5) != 0 {
        const CR: [u8; 13] = [
            0x00, 0x04, 0x08, 0x0C, 0x10, 0x14, 0x18, 0x1C, 0x20, 0x24, 0x28, 0x2C, 0x3C,
        ];
        let size = match g {
            Group::RegB => rng.below(4) as u8,
            Group::RegW => (rng.below(2) as u8) * 2,
            _ => 0,
        };
        bytes.push(CR[rng.below(13) as usize] | size);
    }
    while bytes.len() < 16 {
        bytes.push(rng.byte());
    }
    let mut mem = String::from("[");
    for (i, b) in bytes.iter().enumerate() {
        let a = (pc + i as u64) & 0xFF_FFFF;
        let _ = write!(mem, "{}[{a},{b}]", if i > 0 { "," } else { "" });
    }
    mem.push(']');
    let short_bc = matches!(group_of(b0), Group::SrcB | Group::SrcW)
        && matches!(code, 0x11 | 0x13 | 0x15 | 0x17);
    let regs = regs_json(rng, pc, short_bc);
    let bus = if ngp { ngp_bus(rng) } else { String::new() };
    format!(
        "{{\"name\":\"{b0:02x}/{code:02x} {k}\",\"regs\":{regs},\"mem\":{mem},\"fill_seed\":{}{bus}}}",
        rng.next() & 0xFFFF_FFFF
    )
}

/// `n` random states per form, one JSON line each; `ngp` on the
/// two-speed bus.
pub fn states(n: usize, seed: u64, ngp: bool) -> Vec<String> {
    let mut rng = Rng(seed | 1);
    let mut lines = Vec::new();
    for (b0, code) in forms() {
        for k in 0..n {
            lines.push(one_state(&mut rng, b0, code, k, ngp));
        }
    }
    lines
}

/// `n` random states per interrupt entry (vector `4e`, entry `e`).
pub fn irq_states(n: usize, seed: u64, ngp: bool) -> Vec<String> {
    let mut rng = Rng(seed | 1);
    let mut lines = Vec::new();
    for e in 0..64u8 {
        for k in 0..n {
            let pc = rng.next() & 0xFF_FFFF;
            let regs = regs_json(&mut rng, pc, false);
            let bus = if ngp {
                ngp_bus(&mut rng)
            } else {
                String::new()
            };
            lines.push(format!(
                "{{\"name\":\"irq/{e:02x} {k}\",\"irq\":{e},\"regs\":{regs},\"mem\":[],\"fill_seed\":{}{bus}}}",
                rng.next() & 0xFFFF_FFFF
            ));
        }
    }
    lines
}

const H: u64 = 1 << 4;
const V: u64 = 1 << 2;
const S: u64 = 1 << 7;
const Z: u64 = 1 << 6;

/// The flags of SR that ares sets to 0 where the data book leaves them
/// undefined, for group `g` and opcode `code`.
fn undefined_flags(g: Group, code: u8) -> u64 {
    let long = matches!(g, Group::SrcL | Group::RegL);
    let reg = matches!(g, Group::RegB | Group::RegW | Group::RegL);
    let mem = g == Group::Dst;
    match code {
        0x12 | 0x13 if g == Group::Base => H,
        0x80..=0xBF | 0xF0..=0xFF if long && !(reg && code >= 0xF8) => H,
        0xC8..=0xCB | 0xCF if long && reg => H,
        0xC0..=0xC7 | 0xD0..=0xD7 | 0xE0..=0xE7 if long => V,
        0xC8..=0xCF | 0xD8..=0xDF | 0xE8..=0xEF if long && !reg => V,
        0xCC..=0xCE if long && reg => V,
        0xE8..=0xEF | 0xF8..=0xFF if long && reg => V,
        0x33 if reg => S | V,
        0xC8..=0xCF if mem => S | V,
        0x34 if reg => S | V,
        0xA8..=0xAF if mem => S | V,
        _ => 0,
    }
}

/// The flags where the model follows the data book against ares on
/// purpose: TSET's Z, and DIV and DIVS's V.
fn book_flags(g: Group, code: u8) -> u64 {
    let reg = matches!(g, Group::RegB | Group::RegW | Group::RegL);
    let src = matches!(g, Group::SrcB | Group::SrcW | Group::SrcL);
    match code {
        0x34 if reg => Z,
        0xA8..=0xAF if g == Group::Dst => Z,
        0x0A | 0x0B if reg => V,
        0x50..=0x5F if reg || src => V,
        _ => 0,
    }
}

fn reg_of(t: &J, k: &str) -> u64 {
    t.get("regs").and_then(|r| r.get(k)).map_or(0, J::num)
}

fn final_of(r: &J, k: &str) -> u64 {
    r.get("final").and_then(|f| f.get(k)).map_or(0, J::num)
}

/// The live A of a state.
fn a_of(t: &J) -> u64 {
    let rfp = reg_of(t, "SR") >> 8 & 3;
    reg_of(t, &format!("XWA{rfp}")) & 0xFF
}

/// A departure of ares from the TLCS-900/H data book that the model
/// follows instead (see check/oracle/ares/README.md): the state, the
/// oracle's result, the model's SR and the parts that differ.
fn known_departure(
    b0: u8,
    code: u8,
    t: &J,
    r: &J,
    sr: u64,
    bad: &[String],
) -> Option<&'static str> {
    let g = group_of(b0);
    let only = |parts: &[&str]| bad.iter().all(|b| parts.contains(&b.as_str()));
    let src = matches!(g, Group::SrcB | Group::SrcW | Group::SrcL);
    let reg = matches!(g, Group::RegB | Group::RegW | Group::RegL);
    if only(&["SR"]) && t.get("irq").is_none() {
        let (ini, want) = (reg_of(t, "SR"), final_of(r, "SR"));
        let diff = sr ^ want;
        let undef = undefined_flags(g, code);
        let book = book_flags(g, code);
        let kept = (sr ^ ini) & undef == 0 && want & diff & undef == 0;
        if diff & !(undef | book) == 0 && kept {
            return Some(if diff & book != 0 {
                "the data book's TSET Z or DIV/DIVS V"
            } else {
                "flags ares marks Undefined and clears; the model keeps them"
            });
        }
    }
    let divs =
        (reg && matches!(code, 0x0B | 0x58..=0x5F)) || (src && (0x58..=0x5F).contains(&code));
    if divs && only(&["oracle-trap"]) {
        return Some("DIVS of the most negative dividend by -1: ares traps on the host");
    }
    if src && (0x11..=0x17).contains(&code) && code & 1 == 1 && only(&["time"]) {
        return Some("LDIR..CPDR: ares charges its extra 2 or 4 states first");
    }
    if src && (0x10..=0x17).contains(&code) && only(&["undefined"]) {
        return Some("LDI..CPDR with a prefix the data book does not encode");
    }
    let ldc_2e = t
        .get("mem")
        .map(|m| m.idx(if b0 == 0xC7 { 3 } else { 2 }).idx(1).num() == 0x2E)
        .unwrap_or(false);
    if g == Group::RegB && matches!(code, 0x2E | 0x2F) && ldc_2e {
        return Some("LDC byte code 0x2E: ares maps it to byte 3 of DMAM3");
    }
    if reg && matches!(code, 0x2E | 0x2F) && only(&["undefined"]) {
        return Some("LDC with a code that names no control register of its size");
    }
    let stcf_a = (reg && code == 0x2C) || (g == Group::Dst && code == 0x2C);
    let width = match g {
        Group::RegW => 16,
        _ => 8,
    };
    let a = a_of(t);
    if stcf_a && a >= width && (width == 16 || a & 8 == 0) {
        return Some("STCF A: ares indexes the operand by all of A");
    }
    let rfp = final_of(r, "SR") >> 8 & 3;
    let a_after = final_of(r, &format!("XWA{rfp}")) & 0xFF;
    if g == Group::Dst
        && (0x28..=0x2C).contains(&code)
        && a_after & 8 != 0
        && only(&["access", "mem", "cycles", "pic"])
    {
        return Some("ANDCF..STCF A,(mem) with bit 3 of A set: the byte is still read");
    }
    if reg && matches!(code, 0x3C..=0x3E) && bad.iter().all(|b| b.starts_with('X')) {
        return Some("the data book's MDEC modulus");
    }
    None
}

/// What a comparison found.
#[derive(Default)]
pub struct Report {
    pub states: [u64; 9],
    pub equal: [u64; 9],
    pub cycles_equal: [u64; 9],
    pub both_undefined: [u64; 9],
    pub ran: u64,
    pub clocks_differ: u64,
    pub known: BTreeMap<&'static str, u64>,
    pub unexplained: u64,
    pub bad_forms: BTreeMap<String, (u64, String)>,
    pub forms: BTreeMap<String, (u64, u64)>,
    pub every: Vec<String>,
    pub verbose: bool,
}

fn compare_one(cpu: &mut Cpu, t: &J, r: &J, detail: &mut String) -> (Vec<String>, bool) {
    if r.get("error").is_some() {
        return (vec!["oracle-trap".into()], false);
    }
    let (Some(ini), Some(fin)) = (t.get("regs"), r.get("final")) else {
        return (vec!["malformed".into()], false);
    };
    let mem = t.get("mem").cloned().unwrap_or(J::Null);
    cpu.load(ini, &mem, t.get("fill_seed").map_or(0, J::num));
    let num = |k: &str| t.get(k).map_or(0, J::num);
    let speed = t.get("speed_data").map(|_| Speed {
        code: num("speed_code") as u8,
        data: num("speed_data") as u8,
        page: (reg_of(t, "PC") as u32 & 0xFF_FFFF) >> 8,
    });
    cpu.set_bus(speed, num("pic") as u32, num("piq") as u32);
    let run = match t.get("irq") {
        Some(e) => cpu.accept(e.num() as u8),
        None => cpu.step(),
    };
    match run {
        Ok(()) => {}
        Err(StepError::Lift(LiftError::Undefined(..) | LiftError::Decode(_))) => {
            return (
                vec![
                    if ares_undefined(r) {
                        "both-undefined"
                    } else {
                        "undefined"
                    }
                    .into(),
                ],
                false,
            );
        }
        Err(StepError::Lift(e)) => return (vec![format!("lift {e}")], false),
        Err(StepError::Run(e)) => return (vec![format!("run {e}")], false),
    }
    let mut bad = Vec::new();
    for (k, v) in cpu.dump() {
        let mask = if k == "PC" { 0xFF_FFFF } else { u64::MAX };
        if let Some(e) = fin.get(&k)
            && e.num() & mask != v
        {
            bad.push(k.clone());
            let _ = write!(detail, " {k}={v:#x}/{:#x}", e.num());
        }
    }
    let b = cpu.bus.borrow();
    if b.speed.is_some() {
        for (k, got) in [("pic", b.pic), ("piq", b.piq)] {
            let want = r.get(k).map_or(0, J::num);
            if u64::from(got) != want {
                bad.push(k.into());
                let _ = write!(detail, " {k}={got}/{want}");
            }
        }
    }
    let want_c = r.get("clocks").map_or(0, J::num);
    let cycles_ok = want_c == b.clock;
    if !cycles_ok {
        bad.push("cycles".into());
        let _ = write!(detail, " T={}/{want_c}", b.clock);
    }
    let mut want = Vec::new();
    if let Some(J::A(acc)) = r.get("bus") {
        for a in acc {
            let kind = a.idx(3).str();
            if kind == "f" {
                continue;
            }
            want.push((
                a.idx(0).num() as u32,
                a.idx(1).num() as u32,
                a.idx(2).num() as u32,
                kind == "w",
                a.idx(4).num(),
            ));
        }
    }
    let got: Vec<_> = b
        .log
        .iter()
        .map(|a| (a.addr, a.size, a.val, a.write, a.t))
        .collect();
    let strip = |v: &[(u32, u32, u32, bool, u64)]| -> Vec<(u32, u32, u32, bool)> {
        v.iter().map(|a| (a.0, a.1, a.2, a.3)).collect()
    };
    let show = |v: &[(u32, u32, u32, bool, u64)]| -> Vec<(u32, u32, u32, bool, u64)> {
        v.iter().take(12).copied().collect()
    };
    if strip(&got) != strip(&want) {
        bad.push("access".into());
        let _ = write!(detail, " acc={:x?}/{:x?}", show(&got), show(&want));
    } else if got != want {
        bad.push("time".into());
        let _ = write!(detail, " acc={:x?}/{:x?}", show(&got), show(&want));
    }
    if let Some(J::A(m)) = r.get("mem") {
        for e in m {
            let a = e.idx(0).num() as u32;
            if u64::from(b.peek(a)) != e.idx(1).num() {
                bad.push("mem".into());
                let _ = write!(detail, " mem[{a:#x}]");
                break;
            }
        }
    }
    (bad, cycles_ok)
}

/// Whether ares took its trap for an undefined instruction: SWI 2, the
/// vector read at 0xFFFF08 after the pushes of PC and SR.
fn ares_undefined(r: &J) -> bool {
    let Some(J::A(bus)) = r.get("bus") else {
        return false;
    };
    let data: Vec<&J> = bus.iter().filter(|a| a.idx(3).str() != "f").collect();
    matches!(data.as_slice(), [.., p, s, v]
        if p.idx(1).num() == 4 && s.idx(1).num() == 2 && v.idx(0).num() == 0xFF_FF08 && v.idx(1).num() == 4)
}

fn form_key(name: &str) -> (usize, String, u8) {
    let id = name.split(' ').next().unwrap_or("");
    let (a, c) = id.split_once('/').unwrap_or(("", ""));
    let code = u8::from_str_radix(c, 16).unwrap_or(0);
    if a == "irq" {
        return (8, format!("entry {code:02x}"), code);
    }
    let b0 = u8::from_str_radix(a, 16).unwrap_or(0);
    let g = group_of(b0) as usize;
    (g, format!("{} {code:02x}", GROUPS[g]), code)
}

/// Compares the states `ins` (JSON lines) with the oracle's results `outs`,
/// adding to `rep`.
pub fn compare(ins: &str, outs: &str, mutation: Option<Mutation>, rep: &mut Report) {
    let ls: Vec<(&str, &str)> = ins.lines().zip(outs.lines()).collect();
    let jobs = std::thread::available_parallelism().map_or(1, usize::from);
    let chunk = ls.len().div_ceil(jobs).max(1);
    type Row = (String, Vec<String>, bool, String, Option<&'static str>);
    let results: Vec<Vec<Row>> = std::thread::scope(|s| {
        let hs: Vec<_> = ls
            .chunks(chunk)
            .map(|part| {
                s.spawn(move || {
                    let mut cpu = Cpu::new();
                    cpu.mutation = mutation;
                    part.iter()
                        .map(|(li, lo)| {
                            let t = json::parse(li.as_bytes());
                            let r = json::parse(lo.as_bytes());
                            let name = t.get("name").map_or("", J::str).to_string();
                            let mut detail = String::new();
                            let (bad, cyc) = compare_one(&mut cpu, &t, &r, &mut detail);
                            let sr = cpu
                                .dump()
                                .into_iter()
                                .find(|d| d.0 == "SR")
                                .map_or(0, |d| d.1);
                            let (_, _, code) = form_key(&name);
                            let b0 =
                                u8::from_str_radix(name.get(..2).unwrap_or(""), 16).unwrap_or(0);
                            let why = if bad.is_empty() || name.starts_with("irq") {
                                None
                            } else {
                                known_departure(b0, code, &t, &r, sr, &bad)
                            };
                            detail.truncate(detail.floor_char_boundary(800));
                            (name, bad, cyc, detail, why)
                        })
                        .collect()
                })
            })
            .collect();
        hs.into_iter()
            .map(|h| h.join().unwrap_or_default())
            .collect()
    });
    for (name, bad, cyc, detail, why) in results.into_iter().flatten() {
        let (g, key, _) = form_key(&name);
        let refused = bad.iter().any(|b| {
            matches!(b.as_str(), "undefined" | "both-undefined" | "oracle-trap")
                || b.starts_with("lift")
                || b.starts_with("run")
        });
        if !refused {
            rep.ran += 1;
            rep.clocks_differ += u64::from(!cyc);
        }
        rep.states[g] += 1;
        rep.cycles_equal[g] += u64::from(cyc);
        let e = rep.forms.entry(key.clone()).or_default();
        e.0 += 1;
        if bad.is_empty() || bad == ["both-undefined"] {
            rep.equal[g] += 1;
            rep.cycles_equal[g] += u64::from(!cyc && !bad.is_empty());
            rep.both_undefined[g] += u64::from(!bad.is_empty());
            e.1 += 1;
        } else if let Some(why) = why {
            *rep.known.entry(why).or_default() += 1;
        } else {
            rep.unexplained += 1;
            if rep.verbose {
                rep.every.push(format!("{name}: {}{detail}", bad.join(",")));
            }
            let f = rep
                .bad_forms
                .entry(key)
                .or_insert_with(|| (0, format!("{name}: {}{detail}", bad.join(","))));
            f.0 += 1;
        }
    }
}

impl Report {
    pub fn print(&self, what: &str, all: bool) {
        println!("{what}\ngroup    states    equal  clocks=  (equal: both undefined)");
        let (mut s, mut e, mut c) = (0, 0, 0);
        for (i, name) in GROUPS.iter().enumerate() {
            if self.states[i] == 0 {
                continue;
            }
            println!(
                "{name:6} {:8} {:8} {:8}  ({})",
                self.states[i], self.equal[i], self.cycles_equal[i], self.both_undefined[i]
            );

            s += self.states[i];
            e += self.equal[i];
            c += self.cycles_equal[i];
        }
        println!("total  {s:8} {e:8} {c:8}");
        println!(
            "clock totals differ in {} of the {} states both sides ran",
            self.clocks_differ, self.ran
        );

        println!("known ares departures (see check/oracle/ares/README.md):");
        for (why, n) in &self.known {
            println!("  {n:6} {why}");
        }
        println!(
            "unexplained differences: {} in {} forms",
            self.unexplained,
            self.bad_forms.len()
        );
        for (k, (n, first)) in self
            .bad_forms
            .iter()
            .take(if all { usize::MAX } else { 20 })
        {
            println!(
                "  {k} x{n}: {}",
                first.chars().take(600).collect::<String>()
            );
        }
        for e in &self.every {
            println!("    {e}");
        }
    }

    /// The share of forms with at least one differing state.
    pub fn caught(&self) -> (usize, usize) {
        let caught = self.forms.values().filter(|(n, eq)| eq < n).count();
        (caught, self.forms.len())
    }
}

/// Generates the states, runs them on the oracle binary `bin` in batches
/// and compares: the instructions, then the interrupt entries; `ngp` on
/// the two-speed bus with the prefetch queue model.
pub fn check(
    n: usize,
    seed: u64,
    bin: &PathBuf,
    mutation: Option<Mutation>,
    all: bool,
    ngp: bool,
) -> Result<bool, String> {
    let mut ok = true;
    let bus = if ngp { ", NGP bus" } else { "" };
    for (what, lines) in [
        (
            format!(
                "instructions: {n} states per form, {} forms, seed {seed}{bus}",
                forms().len()
            ),
            states(n, seed, ngp),
        ),
        (
            format!(
                "interrupt entries: {} states per entry, seed {seed}{bus}",
                n * 10
            ),
            irq_states(n * 10, seed, ngp),
        ),
    ] {
        let mut rep = Report::default();
        for batch in lines.chunks(5_000) {
            let mut input = batch.join("\n");
            input.push('\n');
            let out = run_oracle(bin, input.clone())?;
            compare(&input, &out, mutation, &mut rep);
        }
        rep.print(&what, all);
        if mutation.is_some() {
            let (c, t) = rep.caught();
            println!("mutated templates caught in {c} of {t} forms");
            ok &= c * 100 >= t * 95;
        } else {
            ok &= rep.unexplained == 0;
        }
    }
    Ok(ok)
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_cpu_tlcs900h::decode;

    #[test]
    fn every_form_decodes_to_its_opcode() {
        let mut rng = Rng(7);
        for (b0, code) in forms() {
            let mut bytes = vec![b0];
            if group_of(b0) != Group::Base {
                bytes.extend(mode_bytes(&mut rng, b0));
                bytes.push(code);
            }
            bytes.extend([0; 8]);
            let d = decode(&bytes).expect("decodes");
            assert_eq!((d.0, d.1), (group_of(b0), code), "{b0:02x}/{code:02x}");
        }
    }
}
