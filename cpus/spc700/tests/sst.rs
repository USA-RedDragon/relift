//! SingleStepTests spc700 v1 on the IR interpreter: each case lifts the
//! instruction at PC, runs it and compares A, X, Y, SP, PSW and PC, the RAM
//! the case lists, the cycle count, and for every bus cycle in order its
//! address, value and direction. Internal cycles come from the `IDLE`
//! intrinsic the lifter emits under `Options::trace`; the dummy reads of
//! the byte after a one-byte opcode from `Lifted::dummies` (SST gives no
//! value for one whose address the case's RAM does not list).
//!
//! SLEEP and STOP: SST records three rounds of the halt loop (a read of
//! the byte after the opcode, an internal cycle), as its emulator ran a
//! fixed number of cycles; the template runs the first, and the check's
//! `SLEEP` and `STOP` intrinsics stand for the per-CPU layer and run two
//! more.
//!
//! The data is not in the repository: `scripts/ci/spc700-sst.sh` fetches
//! it by commit and sha256. Point `RELIFT_SST_SPC700` at the directory of
//! `00.json` to `ff.json` to run it; `RELIFT_SST_SPC700_OPS` limits it to
//! a comma-separated list of hex opcodes (`cf`). Without the variable the
//! test passes without running.

use std::cell::RefCell;
use std::collections::{BTreeMap, HashMap};

use relift_cpu_spc700::{IDLE, Options, SLEEP, STOP, lift_bytes, regs};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, IoMap};
use serde_json::Value as J;

/// One bus cycle: clock, address, value, and the direction (`r`, `w`, or
/// `i` for an internal cycle).
type Ev = (u64, Option<u16>, Option<u8>, u8);

struct Bus {
    mem: HashMap<u16, u8>,
    clock: u64,
    halt_at: u16,
    log: Vec<Ev>,
}

impl Bus {
    fn get(&self, a: u16) -> u8 {
        self.mem.get(&a).copied().unwrap_or(0)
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
        let a = addr as u16;
        buf[0] = b.get(a);
        let (t, v) = (b.clock, buf[0]);
        b.log.push((t, Some(a), Some(v), b'r'));
        Ok(())
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut b = self.bus.borrow_mut();
        let a = addr as u16;
        b.mem.insert(a, data[0]);
        let t = b.clock;
        b.log.push((t, Some(a), Some(data[0]), b'w'));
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
            IDLE => {
                if args[0] & 1 == 1 {
                    let t = b.clock;
                    b.log.push((t, None, None, b'i'));
                }
            }
            SLEEP | STOP => {
                for _ in 0..2 {
                    let (t, a) = (b.clock, b.halt_at);
                    let v = b.get(a);
                    b.log.push((t, Some(a), Some(v), b'r'));
                    b.log.push((t + 1, None, None, b'i'));
                    b.clock += 2;
                }
            }
            _ => return Err(Error::UnknownIntrinsic(name)),
        }
        Ok(0)
    }
}

const PLAIN: [(&str, relift_ir::Reg); 4] = [
    ("a", regs::A),
    ("x", regs::X),
    ("y", regs::Y),
    ("sp", regs::SP),
];

fn num(v: &J) -> u64 {
    v.as_u64().unwrap_or(0)
}

/// Runs one case; gives what differs, empty when it passes.
fn run_case(t: &J, map: &IoMap) -> String {
    let (ini, fin) = (&t["initial"], &t["final"]);
    let pc = num(&ini["pc"]) as u16;
    let bus = RefCell::new(Bus {
        mem: HashMap::new(),
        clock: 0,
        halt_at: pc.wrapping_add(1),
        log: Vec::new(),
    });
    for e in ini["ram"].as_array().into_iter().flatten() {
        bus.borrow_mut()
            .mem
            .insert(num(&e[0]) as u16, num(&e[1]) as u8);
    }
    let mut st = State::new(regs::DECLS.len());
    for (k, r) in PLAIN {
        st.regs[r.index()] = u128::from(num(&ini[k]));
    }
    let psw = num(&ini["psw"]);
    for (r, bit) in regs::PSW_BITS {
        st.regs[r.index()] = u128::from((psw >> bit) & 1);
    }
    let opts = Options {
        trace: true,
        ..Options::new(map.clone())
    };
    let bytes: Vec<u8> = (0..4u16)
        .map(|o| bus.borrow().get(pc.wrapping_add(o)))
        .collect();
    let l = match lift_bytes(&bytes, u64::from(pc), &opts) {
        Ok(l) => l,
        Err(e) => return format!("lift: {e}"),
    };
    let mut lifted: Vec<Ev> = Vec::new();
    for &(off, k) in &l.fetches {
        let a = pc.wrapping_add(off);
        lifted.push((u64::from(k), Some(a), Some(bus.borrow().get(a)), b'r'));
    }
    for &(off, k) in &l.dummies {
        let a = pc.wrapping_add(off);
        lifted.push((u64::from(k), Some(a), Some(bus.borrow().get(a)), b'r'));
    }
    let mut dev = Dev { bus: &bus, map };
    let mut intr = Intr { bus: &bus };
    let next = match interp::run_verified(&l.block, &mut st, &mut NoMem, &mut intr, &mut dev) {
        Ok(o) => o.next,
        Err(e) => return format!("run: {e}"),
    };
    let mut bad = String::new();
    let want_pc = num(&fin["pc"]);
    if next != want_pc {
        bad += &format!(" pc={next:#x}/{want_pc:#x}");
    }
    for (k, r) in PLAIN {
        let v = st.regs[r.index()] as u64;
        if v != num(&fin[k]) {
            bad += &format!(" {k}={v:#x}/{:#x}", num(&fin[k]));
        }
    }
    let psw = regs::PSW_BITS.iter().fold(0u64, |p, (r, bit)| {
        p | ((st.regs[r.index()] as u64 & 1) << bit)
    });
    if psw != num(&fin["psw"]) {
        bad += &format!(" psw={psw:#x}/{:#x}", num(&fin["psw"]));
    }
    let b = bus.borrow();
    for e in fin["ram"].as_array().into_iter().flatten() {
        let a = num(&e[0]) as u16;
        if u64::from(b.get(a)) != num(&e[1]) {
            bad += &format!(" ram[{a:#x}]={:#x}/{:#x}", b.get(a), num(&e[1]));
            break;
        }
    }
    let cycles = t["cycles"].as_array().map_or(&[][..], |v| v.as_slice());
    if b.clock != cycles.len() as u64 {
        bad += &format!(" cycles={}/{}", b.clock, cycles.len());
    }
    let want: Vec<(Option<u16>, Option<u8>, u8)> = cycles
        .iter()
        .map(|c| {
            let dir = match c[2].as_str() {
                Some("read") => b'r',
                Some("write") => b'w',
                _ => b'i',
            };
            (
                c[0].as_u64().map(|a| a as u16),
                c[1].as_u64().map(|v| v as u8),
                dir,
            )
        })
        .collect();
    let mut all = lifted;
    all.extend(b.log.iter().copied());
    all.sort_by_key(|e| e.0);
    let got: Vec<(Option<u16>, Option<u8>, u8)> = all.iter().map(|e| (e.1, e.2, e.3)).collect();
    let same = |g: &(Option<u16>, Option<u8>, u8), w: &(Option<u16>, Option<u8>, u8)| {
        g.0 == w.0 && g.2 == w.2 && (w.1.is_none() || g.1 == w.1)
    };
    let differ = got.len() != want.len() || got.iter().zip(&want).any(|(g, w)| !same(g, w));
    if differ {
        let i = got
            .iter()
            .zip(&want)
            .position(|(g, w)| !same(g, w))
            .unwrap_or(got.len().min(want.len()));
        let show = |v: &[(Option<u16>, Option<u8>, u8)]| {
            v.iter()
                .skip(i.saturating_sub(2))
                .take(5)
                .map(|(a, x, k)| {
                    format!(
                        "{}:{}:{}",
                        a.map_or("-".into(), |a| format!("{a:04x}")),
                        x.map_or("-".into(), |x| format!("{x:02x}")),
                        *k as char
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
fn singlesteptests_spc700() {
    let Ok(dir) = std::env::var("RELIFT_SST_SPC700") else {
        eprintln!("RELIFT_SST_SPC700 is not set; skipped");
        return;
    };
    let only: Option<Vec<String>> = std::env::var("RELIFT_SST_SPC700_OPS").ok().map(|s| {
        s.split(',')
            .map(|h| h.trim().to_ascii_lowercase())
            .filter(|h| !h.is_empty())
            .collect()
    });
    let files: Vec<String> = (0..=255u8)
        .map(|op| format!("{op:02x}"))
        .filter(|n| only.as_ref().is_none_or(|o| o.contains(n)))
        .collect();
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
    let (mut n, mut p, mut all) = (0u64, 0u64, 0u64);
    let mut failing = Vec::new();
    for (name, (cn, cp, first)) in &table {
        n += cn;
        p += cp;
        if cp == cn {
            all += 1;
        } else {
            failing.push(format!("{name}: {cp}/{cn} first {first}"));
        }
    }
    println!(
        "sst spc700: {p}/{n} cases, {all} of {} files all pass",
        table.len()
    );
    for f in &failing {
        println!("  {}", f.chars().take(700).collect::<String>());
    }
    assert!(failing.is_empty(), "{} files fail", failing.len());
}
