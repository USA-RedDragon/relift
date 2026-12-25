//! `--oracle ares-v30mz`: random states for the V30MZ core of ares (a
//! separate process, `check/oracle/ares/v30mz-step`), and the comparison of
//! its results with the lifted templates on the IR interpreter.
//!
//! A form is an opcode byte, alone or after one of the prefix sets below;
//! the ModRM and operand bytes are random, and so is every byte of memory
//! and every port a case does not give (the oracle's `fill_seed`). String
//! instructions under a repeat prefix get a CX of 0 to 4 and run one round
//! per case, as ares does per step.
//!
//! ares reads code through its prefetch queue, which the oracle fills
//! before each step, so code reads are left out. Every data read and write
//! of memory and ports is compared in order with address, value, kind and
//! the clock when it happens, and so are the registers, the PSW, the next
//! CS:IP, whether the repeat goes on, HALT, the bytes written and the clock
//! total. A third of the states run on an 8-bit or slow bus.

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::path::PathBuf;

use relift_cpu_x86_v30mz::{is_prefix, regs};

use super::cpu::{Cpu, Speed, StepError};
use crate::z80::ares::run_oracle;
use crate::z80::json::{self, J};
use crate::z80::mutate::Mutation;

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9e37_79b9_7f4a_7c15);
        super::cpu::mix(self.0)
    }

    fn below(&mut self, n: u64) -> u64 {
        self.next() % n
    }

    fn byte(&mut self) -> u8 {
        self.next() as u8
    }

    fn word(&mut self) -> u64 {
        match self.below(6) {
            0 => [0, 1, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF][self.below(8) as usize],
            1 => self.below(8),
            _ => self.next() & 0xFFFF,
        }
    }
}

/// The prefix sets a form runs under.
const PREFIXES: [&[u8]; 6] = [&[], &[0x26], &[0x2E, 0x36], &[0xF3], &[0xF2], &[0xF0, 0x3E]];

/// Whether `op` is a string instruction.
fn string(op: u8) -> bool {
    matches!(op, 0x6C..=0x6F | 0xA4..=0xA7 | 0xAA..=0xAF)
}

/// Every form: prefix set and opcode. Prefixes run with the opcodes that
/// read memory or repeat; the repeat prefixes only with string
/// instructions.
pub fn forms() -> Vec<(usize, u8)> {
    let mut out = Vec::new();
    for op in (0..=255u8).filter(|c| !is_prefix(*c)) {
        for (p, pre) in PREFIXES.iter().enumerate() {
            let rep = pre.iter().any(|b| matches!(b, 0xF2 | 0xF3));
            if p == 0 || (rep && string(op)) || (!rep && modrm_or_seg(op)) {
                out.push((p, op));
            }
        }
    }
    out
}

/// Whether a segment override can change what `op` does.
fn modrm_or_seg(op: u8) -> bool {
    let modrm = matches!(op, 0x00..=0x3F if op & 7 < 4)
        || matches!(op, 0x62 | 0x69 | 0x6B | 0x80..=0x8F | 0xC0 | 0xC1 | 0xC4..=0xC7 | 0xD0..=0xD3 | 0xF6 | 0xF7 | 0xFE | 0xFF);
    modrm || matches!(op, 0xA0..=0xA7 | 0xAC..=0xAF | 0x6E | 0x6F | 0xD7 | 0xC8)
}

fn regs_json(rng: &mut Rng, cs: u64, ip: u64, short_cx: bool) -> String {
    let mut s = String::from("{");
    for (k, _) in super::cpu::PLAIN {
        let v = match k {
            "CS" => cs,
            "CX" if short_cx => rng.below(5),
            "SP" => rng.next() & 0xFFFE,
            _ => rng.word(),
        };
        let _ = write!(s, "\"{k}\":{v},");
    }
    let psw = rng.next() & 0x8ED5;
    let _ = write!(s, "\"IP\":{ip},\"PSW\":{psw}}}");
    s
}

fn speed_json(rng: &mut Rng) -> String {
    if rng.below(3) != 0 {
        return String::new();
    }
    format!(
        ",\"mem_width\":{},\"mem_speed\":{},\"io_width\":{},\"io_speed\":{}",
        1 + rng.below(2),
        1 + rng.below(2),
        1 + rng.below(2),
        1 + rng.below(2)
    )
}

fn one_state(rng: &mut Rng, p: usize, op: u8, k: usize) -> String {
    let cs = rng.next() & 0xFFFF;
    let ip = rng.next() & 0xFFFF;
    let mut code: Vec<u8> = PREFIXES[p].to_vec();
    code.push(op);
    for _ in 0..8 {
        code.push(rng.byte());
    }
    if op == 0xC8 {
        code[PREFIXES[p].len() + 3] &= 0x07;
    }
    let base = cs << 4;
    let mem: Vec<String> = code
        .iter()
        .enumerate()
        .map(|(i, b)| format!("[{},{b}]", (base + ((ip + i as u64) & 0xFFFF)) & 0xF_FFFF))
        .collect();
    let rep = PREFIXES[p].iter().any(|b| matches!(b, 0xF2 | 0xF3));
    let regs = regs_json(rng, cs, ip, rep);
    let seed = rng.next() & 0xFFFF_FFFF;
    let speed = speed_json(rng);
    format!(
        "{{\"name\":\"{p}/{op:02x}#{k}\",\"regs\":{regs},\"mem\":[{}],\"fill_seed\":{seed}{speed}}}",
        mem.join(",")
    )
}

/// N random states per form.
pub fn states(n: usize, seed: u64) -> Vec<String> {
    let mut rng = Rng(seed);
    let mut out = Vec::new();
    for (p, op) in forms() {
        for k in 0..n {
            out.push(one_state(&mut rng, p, op, k));
        }
    }
    out
}

/// N random states per interrupt vector.
pub fn irq_states(n: usize, seed: u64) -> Vec<String> {
    let mut rng = Rng(seed ^ 0x1234_5678);
    let mut out = Vec::new();
    for v in 0..=255u8 {
        for k in 0..n {
            let cs = rng.next() & 0xFFFF;
            let ip = rng.next() & 0xFFFF;
            let regs = regs_json(&mut rng, cs, ip, false);
            let seed = rng.next() & 0xFFFF_FFFF;
            let speed = speed_json(&mut rng);
            out.push(format!(
                "{{\"name\":\"irq/{v:02x}#{k}\",\"regs\":{regs},\"mem\":[],\"fill_seed\":{seed},\"irq\":{v}{speed}}}"
            ));
        }
    }
    out
}

fn known_departure(r: &J) -> Option<&'static str> {
    r.get("error").is_some().then_some("ares traps on the host")
}

#[derive(Default)]
pub struct Report {
    pub cases: usize,
    pub equal: usize,
    pub known: BTreeMap<&'static str, usize>,
    pub unexplained: usize,
    pub forms: BTreeMap<String, (usize, String)>,
    pub clocks_equal: usize,
    pub caught: BTreeMap<String, bool>,
}

fn compare_one(cpu: &mut Cpu, t: &J, r: &J, detail: &mut String) -> Vec<String> {
    let speed = Speed {
        mem_width: t.get("mem_width").map_or(2, J::num) as u32,
        mem_speed: t.get("mem_speed").map_or(1, J::num) as u32,
        io_width: t.get("io_width").map_or(2, J::num) as u32,
        io_speed: t.get("io_speed").map_or(1, J::num) as u32,
    };
    cpu.load(
        t.get("regs").unwrap_or(&J::Null),
        t.get("mem").unwrap_or(&J::Null),
        t.get("fill_seed").map_or(0, J::num),
        speed,
    );
    let res = match t.get("irq") {
        Some(v) => cpu.accept(v.num() as u8),
        None => cpu.step(),
    };
    let mut diffs = Vec::new();
    match res {
        Err(StepError::Lift(e)) => {
            diffs.push(format!("lift: {e}"));
            return diffs;
        }
        Err(StepError::Run(e)) => {
            diffs.push(format!("run: {e}"));
            return diffs;
        }
        Ok(()) => {}
    }
    let fin = r.get("final").unwrap_or(&J::Null);
    for (k, v) in cpu.dump() {
        let want = fin.get(&k).map_or(0, J::num);
        if want != v {
            diffs.push(format!("{k}"));
            let _ = write!(detail, " {k}={v:#x}/{want:#x}");
        }
    }
    let rep = cpu.r(regs::REP);
    if rep != r.get("repeat").map_or(0, J::num) {
        diffs.push("repeat".into());
    }
    let b = cpu.bus.borrow();
    let theirs: Vec<(u64, u64, String, u64)> = match r.get("bus") {
        Some(J::A(a)) => a
            .iter()
            .map(|e| {
                (
                    e.idx(0).num(),
                    e.idx(2).num(),
                    e.idx(3).str().to_string(),
                    e.idx(4).num(),
                )
            })
            .collect(),
        _ => Vec::new(),
    };
    let ours: Vec<(u64, u64, String, u64)> = b
        .log
        .iter()
        .map(|a| (u64::from(a.addr), u64::from(a.val), a.kind.to_string(), a.t))
        .collect();
    if ours != theirs {
        diffs.push("bus".into());
        let _ = write!(detail, " bus ours {ours:?} ares {theirs:?}");
    }
    let mut written: BTreeMap<u64, u64> = BTreeMap::new();
    for a in b.log.iter().filter(|a| a.kind == 'w') {
        written.insert(
            u64::from(a.addr),
            u64::from(*b.mem.get(&a.addr).unwrap_or(&0)),
        );
    }
    let want: BTreeMap<u64, u64> = match r.get("mem") {
        Some(J::A(a)) => a.iter().map(|e| (e.idx(0).num(), e.idx(1).num())).collect(),
        _ => BTreeMap::new(),
    };
    if written != want {
        diffs.push("mem".into());
    }
    let cycles = r.get("cycles").map_or(0, J::num);
    if b.clock != cycles {
        diffs.push("clock".into());
        let _ = write!(detail, " clock {}/{cycles}", b.clock);
    }
    diffs
}

fn form_key(name: &str) -> String {
    name.split('#').next().unwrap_or(name).to_string()
}

pub fn compare(ins: &str, outs: &str, mutation: Option<Mutation>, rep: &mut Report) {
    let mut cpu = Cpu::new();
    cpu.mutation = mutation;
    for (line, out) in ins.lines().zip(outs.lines()) {
        let t = json::parse(line.as_bytes());
        let r = json::parse(out.as_bytes());
        let name = t.get("name").map_or("", J::str).to_string();
        rep.cases += 1;
        if let Some(why) = known_departure(&r) {
            *rep.known.entry(why).or_default() += 1;
            continue;
        }
        let mut detail = String::new();
        let diffs = compare_one(&mut cpu, &t, &r, &mut detail);
        let key = form_key(&name);
        if diffs.is_empty() {
            rep.equal += 1;
            rep.clocks_equal += 1;
            rep.caught.entry(key).or_insert(false);
            continue;
        }
        if !diffs.iter().any(|d| d == "clock") {
            rep.clocks_equal += 1;
        }
        *rep.caught.entry(key.clone()).or_default() = true;
        if mutation.is_some() {
            continue;
        }
        rep.unexplained += 1;
        let e = rep
            .forms
            .entry(key)
            .or_insert_with(|| (0, format!("{name}: {}{detail}", diffs.join(","))));
        e.0 += 1;
    }
}

impl Report {
    pub fn print(&self, what: &str, all: bool) {
        println!("{what}");
        let known: usize = self.known.values().sum();
        println!(
            "  {} states: {} equal, {} known departures, {} other; clock totals equal in {}",
            self.cases, self.equal, known, self.unexplained, self.clocks_equal
        );
        for (why, n) in &self.known {
            println!("  known: {why}: {n}");
        }
        let limit = if all { usize::MAX } else { 40 };
        for (form, (n, first)) in self.forms.iter().take(limit) {
            println!("  {form}: {n} differ; first {first}");
        }
    }

    pub fn caught(&self) -> (usize, usize) {
        let c = self.caught.values().filter(|v| **v).count();
        (c, self.caught.len())
    }
}

/// Generates the states, runs them on `bin` and compares: the
/// instructions, then the interrupt entries. Gives whether every
/// difference is a known departure (with a mutation: whether 95% of the
/// forms catch it).
pub fn check(
    n: usize,
    seed: u64,
    bin: &PathBuf,
    mutation: Option<Mutation>,
    all: bool,
) -> Result<bool, String> {
    let mut ok = true;
    for (what, lines) in [
        (
            format!("instructions: {n} states per form, seed {seed}"),
            states(n, seed),
        ),
        (
            format!("interrupt entries: {n} states per vector"),
            irq_states(n, seed),
        ),
    ] {
        let input = lines.join("\n") + "\n";
        let out = run_oracle(bin, input.clone())?;
        let mut rep = Report::default();
        compare(&input, &out, mutation, &mut rep);
        if mutation.is_some() {
            let (c, t) = rep.caught();
            println!("{what}: the mutation is caught by {c} of {t} forms");
            ok &= c * 100 >= t * 95;
        } else {
            rep.print(&what, all);
            ok &= rep.unexplained == 0;
        }
    }
    Ok(ok)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_form_is_an_opcode() {
        let f = forms();
        assert!(f.len() > 249);
        assert!(f.iter().all(|(_, op)| !is_prefix(*op)));
    }
}
