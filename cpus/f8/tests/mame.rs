//! Vectors from MAME's F8 core on the IR interpreter: each vector lifts
//! the instruction at PC (or the interrupt entry) with the generated
//! templates, runs it and compares A, W, IS, PC1, DC0, DC1, PC, the whole
//! scratchpad, the clock count, the program bytes fetched and the
//! address, value and direction of every memory and port access in
//! order. MAME has no clock inside an instruction, so each access's clock
//! is only checked to fall inside the instruction.
//!
//! The vectors are not in the repository: `check/oracle/f8/build.sh`
//! builds `f8-step`, which writes them (`f8-step N SEED > FILE`). Point
//! `RELIFT_F8_VECTORS` at the file to run them. Without the variable the
//! test passes without running.

use std::cell::RefCell;
use std::collections::BTreeMap;

use relift_cpu_f8::{ENTRY, Options, lift_bytes, regs};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, IoMap, Reg};
use serde_json::Value as J;

struct Bus {
    scratch: Vec<u8>,
    data: BTreeMap<u32, u8>,
    clock: u64,
    log: Vec<(u32, u8, bool)>,
    at: Vec<u64>,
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
        let a = addr as u32;
        if (0x1_0000..0x1_0040).contains(&a) {
            buf[0] = b.scratch[(a - 0x1_0000) as usize];
            return Ok(());
        }
        if a > 0x1_0201 {
            return Err(Fault {
                addr,
                size: 1,
                write: false,
            });
        }
        let v = b.data.get(&a).copied().unwrap_or(0);
        buf[0] = v;
        let t = b.clock;
        b.log.push((a, v, false));
        b.at.push(t);
        Ok(())
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut b = self.bus.borrow_mut();
        let a = addr as u32;
        if (0x1_0000..0x1_0040).contains(&a) {
            b.scratch[(a - 0x1_0000) as usize] = data[0];
            return Ok(());
        }
        if a > 0x1_01FF {
            return Err(Fault {
                addr,
                size: 1,
                write: true,
            });
        }
        let t = b.clock;
        b.log.push((a, data[0], true));
        b.at.push(t);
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
        Err(Error::UnknownIntrinsic(name))
    }
}

const PLAIN: [(&str, Reg); 5] = [
    ("a", regs::A),
    ("is", regs::IS),
    ("pc1", regs::PC1),
    ("dc0", regs::DC0),
    ("dc1", regs::DC1),
];

fn num(v: &J) -> u64 {
    v.as_u64().unwrap_or(0)
}

fn bytes(v: &J) -> Vec<u8> {
    v.as_array()
        .into_iter()
        .flatten()
        .map(|x| num(x) as u8)
        .collect()
}

/// Runs one vector; gives what differs, empty when it passes.
fn run_case(t: &J, opts: &Options, map: &IoMap) -> String {
    let (ini, fin) = (&t["initial"], &t["final"]);
    let mut prog = BTreeMap::new();
    for e in t["prog"].as_array().into_iter().flatten() {
        prog.insert(num(&e[0]) as u16, num(&e[1]) as u8);
    }
    let want: Vec<(u32, u8, bool)> = t["bus"]
        .as_array()
        .into_iter()
        .flatten()
        .map(|c| (num(&c[0]) as u32, num(&c[1]) as u8, num(&c[2]) == 1))
        .collect();
    let mut data = BTreeMap::new();
    for &(a, v, w) in &want {
        if !w {
            data.entry(a).or_insert(v);
        }
    }
    let pc = num(&ini["pc"]) as u16;
    let entry = t["entry"].as_i64().unwrap_or(-1);
    if entry < 0 {
        prog.insert(pc, num(&t["op"]) as u8);
    }
    let bus = RefCell::new(Bus {
        scratch: bytes(&ini["r"]),
        data,
        clock: 0,
        log: Vec::new(),
        at: Vec::new(),
    });
    let mut st = State::new(regs::DECLS.len());
    for (k, r) in PLAIN {
        st.regs[r.index()] = u128::from(num(&ini[k]));
    }
    let w = num(&ini["w"]);
    for (r, bit) in regs::W_BITS {
        st.regs[r.index()] = u128::from((w >> bit) & 1);
    }
    st.regs[regs::PC.index()] = u128::from(pc);
    let window: Vec<u8> = (0..3u16)
        .map(|o| prog.get(&pc.wrapping_add(o)).copied().unwrap_or(0))
        .collect();
    let at = if entry >= 0 {
        ENTRY + entry as u64
    } else {
        u64::from(pc)
    };
    let l = match lift_bytes(&window, at, opts) {
        Ok(l) => l,
        Err(e) => return format!("lift: {e}"),
    };
    let fetched: Vec<u16> = l
        .fetches
        .iter()
        .map(|&(off, _)| pc.wrapping_add(off))
        .collect();
    let mut dev = Dev { bus: &bus, map };
    let next = match interp::run_verified(&l.block, &mut st, &mut NoMem, &mut Intr, &mut dev) {
        Ok(o) => o.next,
        Err(e) => return format!("run: {e}"),
    };
    let mut bad = String::new();
    if next != num(&fin["pc"]) {
        bad += &format!(" pc={next:#x}/{:#x}", num(&fin["pc"]));
    }
    for (k, r) in PLAIN {
        let v = st.regs[r.index()] as u64;
        let w = num(&fin[k]);
        if v != w {
            bad += &format!(" {k}={v:#x}/{w:#x}");
        }
    }
    let w = regs::W_BITS.iter().fold(0u64, |w, (r, bit)| {
        w | ((st.regs[r.index()] as u64 & 1) << bit)
    });
    if w != num(&fin["w"]) {
        bad += &format!(" w={w:#x}/{:#x}", num(&fin["w"]));
    }
    let b = bus.borrow();
    let want_r = bytes(&fin["r"]);
    if b.scratch != want_r {
        let i = (0..want_r.len())
            .find(|&i| b.scratch[i] != want_r[i])
            .unwrap_or(0);
        bad += &format!(" r[{i}]={:#x}/{:#x}", b.scratch[i], want_r[i]);
    }
    let cycles = num(&t["cycles"]);
    if b.clock != cycles {
        bad += &format!(" cycles={}/{cycles}", b.clock);
    }
    if b.at.iter().any(|&k| k >= cycles.max(1)) {
        bad += &format!(" access clocks {:?} past {cycles}", b.at);
    }
    if b.log != want {
        bad += &format!(" bus={:x?}/{want:x?}", b.log);
    }
    let want_prog: Vec<u16> = t["prog"]
        .as_array()
        .into_iter()
        .flatten()
        .map(|e| num(&e[0]) as u16)
        .collect();
    if fetched != want_prog {
        bad += &format!(" prog={fetched:x?}/{want_prog:x?}");
    }
    bad
}

#[test]
fn mame_vectors() {
    let Ok(path) = std::env::var("RELIFT_F8_VECTORS") else {
        eprintln!("RELIFT_F8_VECTORS is not set; not run");
        return;
    };
    let map = IoMap {
        ranges: Vec::new(),
        default: AddrClass::Device,
    };
    let opts = Options::new(map.clone());
    let text = std::fs::read_to_string(&path).unwrap_or_else(|e| panic!("{path}: {e}"));
    let mut table: BTreeMap<String, (u64, u64, String)> = BTreeMap::new();
    let mut undefined = BTreeMap::new();
    for line in text.lines() {
        let t: J = serde_json::from_str(line).expect("vector json");
        let op = t["op"].as_i64().unwrap_or(-1);
        let key = if op >= 0 {
            format!("{op:02x}")
        } else {
            format!("irq{}", t["entry"])
        };
        if op >= 0 && !relift_cpu_f8::has_template(relift_cpu_f8::Group::Base, op as u8) {
            *undefined.entry(key).or_insert(0u64) += 1;
            continue;
        }
        let row = table.entry(key).or_default();
        row.0 += 1;
        let bad = run_case(&t, &opts, &map);
        if bad.is_empty() {
            row.1 += 1;
        } else if row.2.is_empty() {
            row.2 = bad;
        }
    }
    let (mut cases, mut pass) = (0, 0);
    let mut failing = Vec::new();
    for (op, (n, p, first)) in &table {
        cases += n;
        pass += p;
        if p != n {
            failing.push(format!("{op}: {p}/{n} first{first}"));
        }
    }
    println!(
        "mame f8: {pass}/{cases} vectors, {} of {} templates all pass, {} undefined opcodes not run",
        table.len() - failing.len(),
        table.len(),
        undefined.len()
    );
    for f in &failing {
        println!("  {}", f.chars().take(600).collect::<String>());
    }
    assert!(failing.is_empty(), "{} templates fail", failing.len());
}
