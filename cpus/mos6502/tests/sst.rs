//! SingleStepTests 65x02 `6502`, `synertek65c02`, `rockwell65c02`,
//! `wdc65c02` and `nes6502` v1 on the IR interpreter: each case lifts the instruction at
//! PC with the generated templates of its CPU, runs it (and the blocks of
//! the paths through its decisions) and compares A, X, Y, S, P and PC, the
//! RAM the case lists, the cycle count, and the address, value and
//! direction of every bus cycle in order.
//!
//! The data is not in the repository: `scripts/ci/mos6502-sst.sh` fetches
//! it by commit and sha256. Point `RELIFT_SST_6502` at the directory of
//! the NMOS `00.json` to `ff.json`, and `RELIFT_SST_65C02` at the
//! directory that holds the `synertek65c02`, `rockwell65c02` and
//! `wdc65c02` directories of the same files, and `RELIFT_SST_NES6502` at
//! the directory of the RP2A03 files, to run them;
//! `RELIFT_SST_6502_OPS` limits the runs to a comma-separated list of hex
//! opcodes. An opcode whose file is missing or empty is reported as not
//! tested (the data has no WDC WAI and STP). Without a variable its test
//! passes without running.

use std::cell::RefCell;
use std::collections::BTreeMap;

use relift_cpu_mos6502::{HALF, JAM, MAX_PATH, Options, POLL, STP, Variant, WAI, lift_bytes, regs};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, IoMap};
use serde_json::Value as J;

/// The JAM opcodes: the model stops the CPU; SST traces the bus of a
/// stopped CPU, which is not an instruction.
const JAMS: [u8; 12] = [
    0x02, 0x12, 0x22, 0x32, 0x42, 0x52, 0x62, 0x72, 0x92, 0xB2, 0xD2, 0xF2,
];

struct Bus {
    mem: Vec<u8>,
    clock: u64,
    log: Vec<(u64, u16, u8, bool)>,
}

struct Dev<'a> {
    bus: &'a RefCell<Bus>,
    map: &'a IoMap,
}

struct NoMem;

impl GuestMemory for NoMem {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        Err(Fault {
            addr,
            size: buf.len() as u32,
            write: false,
        })
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        Err(Fault {
            addr,
            size: data.len() as u32,
            write: true,
        })
    }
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
        let a = addr as u16;
        buf[0] = b.mem[usize::from(a)];
        let (t, v) = (b.clock, buf[0]);
        b.log.push((t, a, v, false));
        Ok(())
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut b = self.bus.borrow_mut();
        let a = addr as u16;
        b.mem[usize::from(a)] = data[0];
        let t = b.clock;
        b.log.push((t, a, data[0], true));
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

struct Intr;

impl Intrinsics for Intr {
    fn call(&mut self, name: &'static str, _args: &[u128]) -> Result<u128, Error> {
        match name {
            JAM | STP | WAI | POLL => Ok(0),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

const PLAIN: [(&str, relift_ir::Reg); 4] = [
    ("a", regs::A),
    ("x", regs::X),
    ("y", regs::Y),
    ("s", regs::S),
];

fn num(v: &J) -> u64 {
    v.as_u64().unwrap_or(0)
}

/// Runs one case; gives what differs, empty when it passes.
fn run_case(t: &J, opts: &Options, map: &IoMap) -> String {
    let (ini, fin) = (&t["initial"], &t["final"]);
    let bus = RefCell::new(Bus {
        mem: vec![0; 0x10000],
        clock: 0,
        log: Vec::new(),
    });
    for e in ini["ram"].as_array().into_iter().flatten() {
        bus.borrow_mut().mem[num(&e[0]) as usize & 0xFFFF] = num(&e[1]) as u8;
    }
    let mut st = State::new(regs::DECLS.len());
    for (k, r) in PLAIN {
        st.regs[r.index()] = u128::from(num(&ini[k]));
    }
    let p = num(&ini["p"]);
    for (r, bit) in regs::P_BITS {
        st.regs[r.index()] = u128::from((p >> bit) & 1);
    }
    let pc = num(&ini["pc"]) as u16;
    let bytes: Vec<u8> = (0..3)
        .map(|o| bus.borrow().mem[usize::from(pc.wrapping_add(o))])
        .collect();
    let mut next = u64::from(pc);
    for _ in 0..=MAX_PATH {
        let l = match lift_bytes(&bytes, next, opts) {
            Ok(l) => l,
            Err(e) => return format!("lift: {e}"),
        };
        {
            let mut b = bus.borrow_mut();
            for &(off, k) in &l.fetches {
                let a = pc.wrapping_add(off);
                let v = b.mem[usize::from(a)];
                b.log.push((u64::from(k), a, v, false));
            }
        }
        let mut dev = Dev { bus: &bus, map };
        match interp::run_verified(&l.block, &mut st, &mut NoMem, &mut Intr, &mut dev) {
            Ok(o) => next = o.next,
            Err(e) => return format!("run: {e}"),
        }
        if next < HALF {
            break;
        }
    }
    let mut bad = String::new();
    if next != num(&fin["pc"]) {
        bad += &format!(" pc={next:#x}/{:#x}", num(&fin["pc"]));
    }
    for (k, r) in PLAIN {
        let v = st.regs[r.index()] as u64;
        if v != num(&fin[k]) {
            bad += &format!(" {k}={v:#x}/{:#x}", num(&fin[k]));
        }
    }
    let b_bit = num(&ini["p"]) & 0x10;
    let p = regs::P_BITS.iter().fold(0x20 | b_bit, |p, (r, bit)| {
        p | ((st.regs[r.index()] as u64 & 1) << bit)
    });
    if p != num(&fin["p"]) {
        bad += &format!(" p={p:#x}/{:#x}", num(&fin["p"]));
    }
    let b = bus.borrow();
    for e in fin["ram"].as_array().into_iter().flatten() {
        let a = num(&e[0]) as usize & 0xFFFF;
        if u64::from(b.mem[a]) != num(&e[1]) {
            bad += &format!(" ram[{a:#x}]={:#x}/{:#x}", b.mem[a], num(&e[1]));
            break;
        }
    }
    let want: Vec<(u64, u16, u8, bool)> = t["cycles"]
        .as_array()
        .into_iter()
        .flatten()
        .enumerate()
        .map(|(i, c)| {
            (
                i as u64,
                num(&c[0]) as u16,
                num(&c[1]) as u8,
                c[2].as_str() == Some("write"),
            )
        })
        .collect();
    if b.clock != want.len() as u64 {
        bad += &format!(" cycles={}/{}", b.clock, want.len());
    }
    let mut got = b.log.clone();
    got.sort_by_key(|g| g.0);
    if got != want {
        bad += &format!(" bus={got:?}/{want:?}");
    }
    bad
}

/// The opcode class of `op` for the report: the low two bits (`cc`) of
/// the 6502 opcode map.
fn class(op: u8) -> &'static str {
    match op & 3 {
        0 => "cc=0 control/index",
        1 => "cc=1 ALU",
        2 => "cc=2 RMW/X",
        _ => "cc=3 undocumented/bit",
    }
}

/// Runs the opcode files of `dir` on `variant`, except `skip`; prints the
/// result as `name` and gives the failing opcodes.
fn suite(name: &str, dir: &str, variant: Variant, skip: &[u8]) -> Vec<String> {
    let only: Option<Vec<u8>> = std::env::var("RELIFT_SST_6502_OPS").ok().map(|s| {
        s.split(',')
            .filter_map(|h| u8::from_str_radix(h.trim(), 16).ok())
            .collect()
    });
    let map = IoMap {
        ranges: Vec::new(),
        default: AddrClass::Device,
    };
    let mut opts = Options::new(map.clone());
    opts.variant = variant;
    let mut table: BTreeMap<u8, (u64, u64, String)> = BTreeMap::new();
    let mut untested = Vec::new();
    for op in 0..=255u8 {
        if skip.contains(&op) || only.as_ref().is_some_and(|o| !o.contains(&op)) {
            continue;
        }
        let path = format!("{dir}/{op:02x}.json");
        let text = match std::fs::read(&path) {
            Ok(t) if !t.is_empty() => t,
            _ => {
                untested.push(format!("{op:02x}"));
                continue;
            }
        };
        let cases: Vec<J> = serde_json::from_slice(&text).expect("SST json");
        let mut row = (0u64, 0u64, String::new());
        for t in &cases {
            row.0 += 1;
            let bad = run_case(t, &opts, &map);
            if bad.is_empty() {
                row.1 += 1;
            } else if row.2.is_empty() {
                row.2 = format!("{}:{bad}", t["name"].as_str().unwrap_or(""));
            }
        }
        table.insert(op, row);
    }
    let (mut cases, mut pass) = (0, 0);
    let mut classes: BTreeMap<&str, (u64, u64)> = BTreeMap::new();
    let mut failing = Vec::new();
    for (op, (n, p, first)) in &table {
        cases += n;
        pass += p;
        let c = classes.entry(class(*op)).or_default();
        c.0 += p;
        c.1 += n;
        if p != n {
            failing.push(format!("{op:02x}: {p}/{n} first {first}"));
        }
    }
    println!(
        "sst {name}: {pass}/{cases} cases, {} of {} opcodes all pass",
        table.len() - failing.len(),
        table.len()
    );
    for (c, (p, n)) in &classes {
        println!("  {c}: {p}/{n}");
    }
    if !untested.is_empty() {
        println!("  not tested (no data): {}", untested.join(" "));
    }
    for f in &failing {
        println!("  {}", f.chars().take(600).collect::<String>());
    }
    failing
}

#[test]
fn singlesteptests_6502() {
    let Ok(dir) = std::env::var("RELIFT_SST_6502") else {
        eprintln!("RELIFT_SST_6502 is not set; skipped");
        return;
    };
    let failing = suite("6502 (JAM excluded)", &dir, Variant::Nmos, &JAMS);
    assert!(failing.is_empty(), "{} opcodes fail", failing.len());
}

#[test]
fn singlesteptests_65c02() {
    let Ok(dir) = std::env::var("RELIFT_SST_65C02") else {
        eprintln!("RELIFT_SST_65C02 is not set; skipped");
        return;
    };
    let mut failing = 0;
    for (name, v) in [
        ("synertek65c02", Variant::Synertek),
        ("rockwell65c02", Variant::Rockwell),
        ("wdc65c02", Variant::Wdc),
    ] {
        failing += suite(name, &format!("{dir}/{name}"), v, &[]).len();
    }
    assert_eq!(failing, 0, "{failing} opcodes fail");
}

#[test]
fn singlesteptests_nes6502() {
    let Ok(dir) = std::env::var("RELIFT_SST_NES6502") else {
        eprintln!("RELIFT_SST_NES6502 is not set; skipped");
        return;
    };
    let failing = suite("nes6502 (JAM excluded)", &dir, Variant::Rp2a03, &JAMS);
    assert!(failing.is_empty(), "{} opcodes fail", failing.len());
}
