//! Vectors from MAME's MCS-48 opcode handlers on the IR interpreter: each
//! vector lifts the instruction at PC (or an interrupt entry) with the
//! generated templates, runs it and compares A, PSW, F1, the A11 latch,
//! the interrupt and timer state, P1, P2, PC, the whole internal RAM, the
//! machine cycle count, the program bytes fetched and read, and the
//! address, value and direction of every bus access in order. MAME has no
//! cycle inside an instruction, so each access's cycle is only checked to
//! fall inside the instruction.
//!
//! The vectors are not in the repository: `check/oracle/mcs48/build.sh`
//! builds `mcs48-step`, which writes them (`mcs48-step N SEED [RAM] >
//! FILE`). Point `RELIFT_MCS48_VECTORS` at the file to run them, with
//! `RELIFT_MCS48_RAM` 128 for vectors of an 8049. Without the variable the
//! test passes without running.

use std::cell::RefCell;
use std::collections::BTreeMap;

use relift_cpu_mcs48::{ENTRY, Options, Ram, lift_bytes, regs};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, IoMap, Reg};
use serde_json::Value as J;

struct Bus {
    ram: Vec<u8>,
    xram: Vec<u8>,
    prog: BTreeMap<u16, u8>,
    pins: Vec<u8>,
    clock: u64,
    log: Vec<(u16, u8, bool)>,
    at: Vec<u64>,
    prog_reads: Vec<u16>,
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
        let v = match a {
            0x1000..=0x10FF => {
                let n = b.ram.len();
                buf[0] = b.ram[usize::from(a & 0xFF) % n];
                return Ok(());
            }
            0x1100..=0x11FF => b.xram[usize::from(a & 0xFF)],
            0x1200..=0x1206 => b.pins[usize::from(a - 0x1200)],
            0..=0xFFF => {
                b.prog_reads.push(a);
                b.prog.get(&a).copied().unwrap_or(0)
            }
            _ => {
                return Err(Fault {
                    addr,
                    size: 1,
                    write: false,
                });
            }
        };
        buf[0] = v;
        if a >= 0x1000 {
            let t = b.clock;
            b.log.push((a, v, false));
            b.at.push(t);
        }
        Ok(())
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut b = self.bus.borrow_mut();
        let a = addr as u16;
        match a {
            0x1000..=0x10FF => {
                let n = b.ram.len();
                b.ram[usize::from(a & 0xFF) % n] = data[0];
                return Ok(());
            }
            0x1100..=0x11FF => b.xram[usize::from(a & 0xFF)] = data[0],
            0x1200..=0x1207 => {}
            _ => {
                return Err(Fault {
                    addr,
                    size: 1,
                    write: true,
                });
            }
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

const PLAIN: [(&str, Reg); 15] = [
    ("a", regs::A),
    ("f1", regs::F1),
    ("mb", regs::MB),
    ("iip", regs::IIP),
    ("xie", regs::XIE),
    ("tie", regs::TIE),
    ("tf", regs::TF),
    ("tovf", regs::TOVF),
    ("ten", regs::TEN),
    ("cen", regs::CEN),
    ("pre", regs::PRE),
    ("t", regs::T),
    ("t1h", regs::T1H),
    ("p1", regs::P1),
    ("p2", regs::P2),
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
    let pc = num(&ini["pc"]) as u16;
    let entry = t["entry"].as_i64().unwrap_or(-1);
    prog.entry(pc).or_insert(num(&t["op"]) as u8);
    let bus = RefCell::new(Bus {
        ram: bytes(&ini["ram"]),
        xram: bytes(&ini["xram"]),
        prog,
        pins: bytes(&ini["pins"]),
        clock: 0,
        log: Vec::new(),
        at: Vec::new(),
        prog_reads: Vec::new(),
    });
    let mut st = State::new(regs::DECLS.len());
    for (k, r) in PLAIN {
        st.regs[r.index()] = u128::from(num(&ini[k]));
    }
    let psw = num(&ini["psw"]);
    for (r, bit) in regs::PSW_BITS {
        st.regs[r.index()] = u128::from((psw >> bit) & 1);
    }
    st.regs[regs::SP.index()] = u128::from(psw & 7);
    st.regs[regs::PC.index()] = u128::from(pc);
    let window: Vec<u8> = {
        let b = bus.borrow();
        (0..2u16)
            .map(|o| {
                let a = (pc & 0x800) | (pc.wrapping_add(o) & 0x7FF);
                b.prog.get(&a).copied().unwrap_or(0)
            })
            .collect()
    };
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
        .map(|&(off, _)| (pc & 0x800) | (pc.wrapping_add(off) & 0x7FF))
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
        let v = if k == "t1h" { v & 1 } else { v };
        if v != w {
            bad += &format!(" {k}={v:#x}/{w:#x}");
        }
    }
    let p = regs::PSW_BITS
        .iter()
        .fold(st.regs[regs::SP.index()] as u64 & 7, |p, (r, bit)| {
            p | ((st.regs[r.index()] as u64 & 1) << bit)
        });
    if p != num(&fin["psw"]) {
        bad += &format!(" psw={p:#x}/{:#x}", num(&fin["psw"]));
    }
    let b = bus.borrow();
    let want_ram = bytes(&fin["ram"]);
    if b.ram != want_ram {
        let i = (0..want_ram.len())
            .find(|&i| b.ram[i] != want_ram[i])
            .unwrap_or(0);
        bad += &format!(" ram[{i:#x}]={:#x}/{:#x}", b.ram[i], want_ram[i]);
    }
    let cycles = num(&t["cycles"]);
    if b.clock != cycles {
        bad += &format!(" cycles={}/{cycles}", b.clock);
    }
    if b.at.iter().any(|&k| k >= cycles.max(1)) {
        bad += &format!(" access cycles {:?} past {cycles}", b.at);
    }
    let want: Vec<(u16, u8, bool)> = t["bus"]
        .as_array()
        .into_iter()
        .flatten()
        .map(|c| (num(&c[0]) as u16, num(&c[1]) as u8, num(&c[2]) == 1))
        .collect();
    if b.log != want {
        bad += &format!(" bus={:?}/{want:?}", b.log);
    }
    let mut got_prog = fetched;
    got_prog.extend(b.prog_reads.iter().copied());
    let want_prog: Vec<u16> = t["prog"]
        .as_array()
        .into_iter()
        .flatten()
        .map(|e| num(&e[0]) as u16)
        .collect();
    if got_prog != want_prog {
        bad += &format!(" prog={got_prog:x?}/{want_prog:x?}");
    }
    bad
}

#[test]
fn mame_vectors() {
    let Ok(path) = std::env::var("RELIFT_MCS48_VECTORS") else {
        eprintln!("RELIFT_MCS48_VECTORS is not set; not run");
        return;
    };
    let ram = match std::env::var("RELIFT_MCS48_RAM").as_deref() {
        Ok("128") => Ram::B128,
        Ok("256") => Ram::B256,
        _ => Ram::B64,
    };
    let map = IoMap {
        ranges: Vec::new(),
        default: AddrClass::Device,
    };
    let mut opts = Options::new(map.clone());
    opts.ram = ram;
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
        if op >= 0 && !relift_cpu_mcs48::has_template(relift_cpu_mcs48::Group::Base, op as u8) {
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
        "mame mcs48: {pass}/{cases} vectors, {} of {} templates all pass, {} undefined opcodes not run",
        table.len() - failing.len(),
        table.len(),
        undefined.len()
    );
    for f in &failing {
        println!("  {}", f.chars().take(600).collect::<String>());
    }
    assert!(failing.is_empty(), "{} templates fail", failing.len());
}
