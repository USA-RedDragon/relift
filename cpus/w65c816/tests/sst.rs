//! SingleStepTests 65816 v1 on the IR interpreter: each case lifts the
//! instruction at PBR:PC with the template set of its initial E, M and X,
//! runs it (MVN and MVP again until they leave the instruction) and
//! compares A, X, Y, S, D, DBR, P, E, PBR and PC, the RAM the case lists,
//! the cycle count, and for every bus cycle in order its address, value,
//! direction and kind (VDA, VPA, VPB and ML; the E, M and X columns are
//! the state, not the bus). Internal cycles come from the `IDLE`
//! intrinsic the lifter emits under `Options::trace`.
//!
//! The initial states with E set give S any high byte, which the CPU
//! keeps at 1 in emulation mode; the check sets it to 1, as the final
//! states of those cases have it.
//!
//! The data is not in the repository: `scripts/ci/w65c816-sst.sh` fetches
//! it by commit and sha256. Point `RELIFT_SST_65816` at the directory of
//! `00.e.json` to `ff.n.json` to run it; `RELIFT_SST_65816_OPS` limits it
//! to a comma-separated list of hex opcodes (`a9`) or files (`a9.n`).
//! Without the variable the test passes without running.

use std::cell::RefCell;
use std::collections::{BTreeMap, HashMap};

use relift_cpu_w65c816::{
    CYCLE, IDLE, MODE_SHIFT, Mode, Options, STP, WAI, block_addr, lift_bytes, regs,
};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, IoMap};
use serde_json::Value as J;

/// One bus cycle: clock, address, value, and the kind as SST's columns
/// VDA VPA VPB R/W and ML.
type Ev = (u64, Option<u32>, Option<u8>, [u8; 5]);

struct Bus {
    mem: HashMap<u32, u8>,
    clock: u64,
    kind: u32,
    log: Vec<Ev>,
}

impl Bus {
    fn get(&self, a: u32) -> u8 {
        self.mem.get(&(a & 0xFF_FFFF)).copied().unwrap_or(0)
    }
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
        let a = addr as u32 & 0xFF_FFFF;
        buf[0] = b.get(a);
        let kind = match b.kind {
            1 => *b"d-vr-",
            2 => *b"d--rl",
            _ => *b"d--r-",
        };
        let (t, v) = (b.clock, buf[0]);
        b.log.push((t, Some(a), Some(v), kind));
        Ok(())
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut b = self.bus.borrow_mut();
        let a = addr as u32 & 0xFF_FFFF;
        b.mem.insert(a, data[0]);
        let kind = match b.kind {
            2 => *b"d--wl",
            3 => *b"---wl",
            _ => *b"d--w-",
        };
        let t = b.clock;
        b.log.push((t, Some(a), Some(data[0]), kind));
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

struct Intr<'a> {
    bus: &'a RefCell<Bus>,
}

impl Intrinsics for Intr<'_> {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        let mut b = self.bus.borrow_mut();
        match name {
            CYCLE => b.kind = args[0] as u32,
            IDLE => {
                if args[0] & 1 == 1 {
                    let kind = if args[2] == 2 { *b"---rl" } else { *b"---r-" };
                    let t = b.clock;
                    b.log
                        .push((t, Some(args[1] as u32 & 0xFF_FFFF), None, kind));
                }
            }
            WAI | STP => {
                let t = b.clock;
                b.log.push((t, None, None, *b"-----"));
            }
            _ => return Err(Error::UnknownIntrinsic(name)),
        }
        Ok(0)
    }
}

const PLAIN: [(&str, relift_ir::Reg); 6] = [
    ("a", regs::A),
    ("x", regs::X),
    ("y", regs::Y),
    ("s", regs::S),
    ("d", regs::D),
    ("dbr", regs::DB),
];

fn num(v: &J) -> u64 {
    v.as_u64().unwrap_or(0)
}

/// Runs one case; gives what differs, empty when it passes.
fn run_case(t: &J, map: &IoMap) -> String {
    let (ini, fin) = (&t["initial"], &t["final"]);
    let bus = RefCell::new(Bus {
        mem: HashMap::new(),
        clock: 0,
        kind: 0,
        log: Vec::new(),
    });
    for e in ini["ram"].as_array().into_iter().flatten() {
        bus.borrow_mut()
            .mem
            .insert(num(&e[0]) as u32 & 0xFF_FFFF, num(&e[1]) as u8);
    }
    let mut st = State::new(regs::DECLS.len());
    for (k, r) in PLAIN {
        st.regs[r.index()] = u128::from(num(&ini[k]));
    }
    let p = num(&ini["p"]);
    for (r, bit) in regs::P_BITS {
        st.regs[r.index()] = u128::from((p >> bit) & 1);
    }
    let e = num(&ini["e"]) & 1 == 1;
    let mut mode = Mode {
        e,
        m: e || p & 0x20 != 0,
        x: e || p & 0x10 != 0,
    };
    if e {
        st.regs[regs::S.index()] = 0x100 | (st.regs[regs::S.index()] & 0xFF);
    }
    st.regs[regs::FE.index()] = u128::from(mode.e);
    st.regs[regs::FM.index()] = u128::from(mode.m);
    st.regs[regs::FX.index()] = u128::from(mode.x);
    let start = (num(&ini["pbr"]) as u32) << 16 | num(&ini["pc"]) as u32 & 0xFFFF;
    let mut pc = start;
    let opts = Options {
        trace: true,
        ..Options::new(map.clone())
    };
    let opcode = bus.borrow().get(start);
    let moves = matches!(opcode, 0x44 | 0x54);
    let mut fetched: Vec<Ev> = Vec::new();
    let mut lifted: HashMap<(u32, Mode), relift_cpu_w65c816::Lifted> = HashMap::new();
    for round in 0.. {
        if round > 0x2_0000 {
            return "a move that does not end".into();
        }
        let bytes: Vec<u8> = (0..4u16)
            .map(|o| {
                let a = pc & 0xFF_0000 | u32::from((pc as u16).wrapping_add(o));
                bus.borrow().get(a)
            })
            .collect();
        let l = match lifted.entry((pc, mode)) {
            std::collections::hash_map::Entry::Occupied(o) => o.into_mut(),
            std::collections::hash_map::Entry::Vacant(v) => {
                match lift_bytes(&bytes, block_addr(pc, mode), &opts) {
                    Ok(l) => v.insert(l),
                    Err(e) => return format!("lift: {e}"),
                }
            }
        };
        let base = bus.borrow().clock;
        for &(off, k) in &l.fetches {
            let a = pc & 0xFF_0000 | u32::from((pc as u16).wrapping_add(off));
            let kind = if off == 0 { *b"dp-r-" } else { *b"-p-r-" };
            fetched.push((
                base + u64::from(k),
                Some(a),
                Some(bus.borrow().get(a)),
                kind,
            ));
        }
        let mut dev = Dev { bus: &bus, map };
        let mut intr = Intr { bus: &bus };
        let next = match interp::run_verified(&l.block, &mut st, &mut NoMem, &mut intr, &mut dev) {
            Ok(o) => o.next,
            Err(e) => return format!("run: {e}"),
        };
        let field = (next >> MODE_SHIFT) & 0xF;
        if field & 8 == 0 || next >> 28 != 0 {
            return format!("exit {next:#x} has no mode");
        }
        match Mode::from_bits((field & 7) as u8) {
            Some(m) => mode = m,
            None => return format!("exit {next:#x} names no mode"),
        }
        pc = next as u32 & 0xFF_FFFF;
        if !(moves && pc == start) {
            break;
        }
    }
    let mut bad = String::new();
    let want_pc = (num(&fin["pbr"]) as u32) << 16 | num(&fin["pc"]) as u32;
    if pc != want_pc {
        bad += &format!(" pc={pc:#x}/{want_pc:#x}");
    }
    for (k, r) in PLAIN {
        let v = st.regs[r.index()] as u64;
        if v != num(&fin[k]) {
            bad += &format!(" {k}={v:#x}/{:#x}", num(&fin[k]));
        }
    }
    let flag = |r: relift_ir::Reg| st.regs[r.index()] as u64 & 1;
    let p = regs::P_BITS
        .iter()
        .fold(flag(regs::FM) << 5 | flag(regs::FX) << 4, |p, (r, bit)| {
            p | (flag(*r) << bit)
        });
    if p != num(&fin["p"]) {
        bad += &format!(" p={p:#x}/{:#x}", num(&fin["p"]));
    }
    if flag(regs::FE) != num(&fin["e"]) {
        bad += &format!(" e={}/{}", flag(regs::FE), num(&fin["e"]));
    }
    let b = bus.borrow();
    for e in fin["ram"].as_array().into_iter().flatten() {
        let a = num(&e[0]) as u32 & 0xFF_FFFF;
        if u64::from(b.get(a)) != num(&e[1]) {
            bad += &format!(" ram[{a:#x}]={:#x}/{:#x}", b.get(a), num(&e[1]));
            break;
        }
    }
    let cycles = t["cycles"].as_array().map_or(&[][..], |v| v.as_slice());
    if b.clock != cycles.len() as u64 {
        bad += &format!(" cycles={}/{}", b.clock, cycles.len());
    }
    let want: Vec<(Option<u32>, Option<u8>, [u8; 5])> = cycles
        .iter()
        .map(|c| {
            let f = c[2].as_str().unwrap_or("").as_bytes();
            let col = |i: usize| f.get(i).copied().unwrap_or(b'-');
            (
                c[0].as_u64().map(|a| a as u32),
                c[1].as_u64().map(|v| v as u8),
                [col(0), col(1), col(2), col(3), col(7)],
            )
        })
        .collect();
    let mut all: Vec<Ev> = fetched;
    all.extend(b.log.iter().copied());
    all.sort_by_key(|e| e.0);
    let got: Vec<(Option<u32>, Option<u8>, [u8; 5])> =
        all.iter().map(|e| (e.1, e.2, e.3)).collect();
    if got != want {
        let i = got
            .iter()
            .zip(&want)
            .position(|(g, w)| g != w)
            .unwrap_or(got.len().min(want.len()));
        let show = |v: &[(Option<u32>, Option<u8>, [u8; 5])]| {
            v.iter()
                .skip(i.saturating_sub(2))
                .take(5)
                .map(|(a, x, k)| {
                    format!(
                        "{}:{}:{}",
                        a.map_or("-".into(), |a| format!("{a:06x}")),
                        x.map_or("-".into(), |x| format!("{x:02x}")),
                        String::from_utf8_lossy(k)
                    )
                })
                .collect::<Vec<_>>()
                .join(" ")
        };
        bad += &format!(" bus@{i} got [{}] want [{}]", show(&got), show(&want));
    }
    bad
}

/// The counts of one file: cases, passing, the first failure.
type Row = (u64, u64, String);

fn run_file(path: &str, map: &IoMap) -> Row {
    let text = std::fs::read(path).unwrap_or_else(|e| panic!("{path}: {e}"));
    let cases: Vec<J> = serde_json::from_slice(&text).expect("SST json");
    let mut row = (0u64, 0u64, String::new());
    for t in &cases {
        row.0 += 1;
        let bad = run_case(t, map);
        if bad.is_empty() {
            row.1 += 1;
        } else if row.2.is_empty() {
            row.2 = format!("{}:{bad}", t["name"].as_str().unwrap_or(""));
        }
    }
    row
}

#[test]
fn singlesteptests_65816() {
    let Ok(dir) = std::env::var("RELIFT_SST_65816") else {
        eprintln!("RELIFT_SST_65816 is not set; skipped");
        return;
    };
    let only: Option<Vec<String>> = std::env::var("RELIFT_SST_65816_OPS").ok().map(|s| {
        s.split(',')
            .map(|h| h.trim().to_ascii_lowercase())
            .filter(|h| !h.is_empty())
            .collect()
    });
    let mut files = Vec::new();
    for op in 0..=255u8 {
        for m in ["e", "n"] {
            let name = format!("{op:02x}.{m}");
            let want = only
                .as_ref()
                .is_none_or(|o| o.iter().any(|w| *w == name || *w == format!("{op:02x}")));
            if want {
                files.push(name);
            }
        }
    }
    let map = IoMap {
        ranges: Vec::new(),
        default: AddrClass::Device,
    };
    let jobs = std::env::var("RELIFT_SST_JOBS")
        .ok()
        .and_then(|j| j.parse().ok())
        .unwrap_or(4usize)
        .max(1);
    let next = std::sync::atomic::AtomicUsize::new(0);
    let table: std::sync::Mutex<BTreeMap<String, Row>> = std::sync::Mutex::new(BTreeMap::new());
    std::thread::scope(|s| {
        for _ in 0..jobs {
            s.spawn(|| {
                loop {
                    let i = next.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                    let Some(name) = files.get(i) else { break };
                    let row = run_file(&format!("{dir}/{name}.json"), &map);
                    table.lock().unwrap().insert(name.clone(), row);
                }
            });
        }
    });
    let table = table.into_inner().unwrap();
    let mut fam: BTreeMap<&str, (u64, u64, u64, u64)> = BTreeMap::new();
    let mut failing = Vec::new();
    for (name, (n, p, first)) in &table {
        let f = fam
            .entry(if name.ends_with(".e") { "e" } else { "n" })
            .or_default();
        f.0 += 1;
        f.1 += n;
        f.2 += p;
        if p == n {
            f.3 += 1;
        } else {
            failing.push(format!("{name}: {p}/{n} first {first}"));
        }
    }
    for (k, (files, n, p, all)) in &fam {
        println!(
            "sst 65816 {}: {p}/{n} cases, {all} of {files} files all pass",
            if *k == "e" { "emulation" } else { "native" }
        );
    }
    for f in &failing {
        println!("  {}", f.chars().take(700).collect::<String>());
    }
    assert!(failing.is_empty(), "{} files fail", failing.len());
}
