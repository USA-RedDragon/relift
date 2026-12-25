//! The 6809 oracle cases (MAME's m6809 core, `check/oracle/m6809`) on the
//! IR interpreter: each case lifts the instruction at PC with the generated
//! templates, runs it (and the block after its decision) and compares the
//! registers, the RAM the case lists, the cycle count, and the address,
//! value and direction of every bus cycle in order. A dummy read is a read;
//! an idle cycle is no bus access.
//!
//! The data is not in the repository: `scripts/ci/m6809-sst.sh` builds it.
//! Point `RELIFT_SST_M6809` at the directory of `00.json` to `ff.json` to
//! run it; `RELIFT_SST_M6809_OPS` limits it to a comma-separated list of
//! hex opcodes. Without the variable the test passes without running. The
//! interrupt cases start at the entry block; the intrinsics of CWAI and
//! SYNC answer with the case's wake line. A case that halts compares the
//! cycles up to the halt and the state there; a wake case runs through the
//! wake-up entry or the block after SYNC.

use std::cell::RefCell;
use std::collections::BTreeMap;

use relift_cpu_m6809::{Entry, Options, WAIT_CWAI, WAIT_SYNC, lift_bytes, regs};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, IoMap};
use serde_json::Value as J;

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

struct Intr {
    vector: u128,
}

impl Intrinsics for Intr {
    fn call(&mut self, name: &'static str, _args: &[u128]) -> Result<u128, Error> {
        match name {
            WAIT_CWAI => Ok(self.vector),
            WAIT_SYNC => Ok(0),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

fn wake_vector(case: &J) -> u128 {
    match case["wake"].as_str() {
        Some("firq") => 0xFFF6,
        Some("nmi") => 0xFFFC,
        _ => 0xFFF8,
    }
}

fn entry_code(line: &str) -> u64 {
    match line {
        "firq" => Entry::Firq,
        "nmi" => Entry::Nmi,
        "reset" => Entry::Reset,
        _ => Entry::Irq,
    }
    .addr()
}

const PLAIN: [(&str, relift_ir::Reg); 7] = [
    ("a", regs::A),
    ("b", regs::B),
    ("dp", regs::DP),
    ("x", regs::X),
    ("y", regs::Y),
    ("u", regs::U),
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
    let cc = num(&ini["cc"]);
    for (r, bit) in regs::CC_BITS {
        st.regs[r.index()] = u128::from((cc >> bit) & 1);
    }
    let pc = num(&ini["pc"]) as u16;
    st.regs[regs::PC.index()] = u128::from(pc);
    let bytes: Vec<u8> = (0..8)
        .map(|o| bus.borrow().mem[usize::from(pc.wrapping_add(o))])
        .collect();
    let halted = t["halted"].as_bool() == Some(true);
    let masked = match t["irq"].as_str() {
        Some("irq") => (cc >> 4) & 1 == 1,
        Some("firq") => (cc >> 6) & 1 == 1,
        _ => false,
    };
    let mut next = match t["irq"].as_str() {
        Some(line) if !masked => entry_code(line),
        _ => u64::from(pc),
    };
    let mut intr = Intr {
        vector: wake_vector(t),
    };
    for _ in 0..4 {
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
        match interp::run_verified(&l.block, &mut st, &mut NoMem, &mut intr, &mut dev) {
            Ok(o) => next = o.next,
            Err(e) => return format!("run: {e}"),
        }
        if halted || next < 0x1_0000 {
            break;
        }
    }
    let mut bad = String::new();
    if !halted && next != num(&fin["pc"]) {
        bad += &format!(" pc={next:#x}/{:#x}", num(&fin["pc"]));
    }
    for (k, r) in PLAIN {
        let v = st.regs[r.index()] as u64;
        if v != num(&fin[k]) {
            bad += &format!(" {k}={v:#x}/{:#x}", num(&fin[k]));
        }
    }
    let cc = regs::CC_BITS.iter().fold(0, |p, (r, bit)| {
        p | ((st.regs[r.index()] as u64 & 1) << bit)
    });
    if cc != num(&fin["cc"]) {
        bad += &format!(" cc={cc:#x}/{:#x}", num(&fin["cc"]));
    }
    let b = bus.borrow();
    for e in fin["ram"].as_array().into_iter().flatten() {
        let a = num(&e[0]) as usize & 0xFFFF;
        if u64::from(b.mem[a]) != num(&e[1]) {
            bad += &format!(" ram[{a:#x}]={:#x}/{:#x}", b.mem[a], num(&e[1]));
            break;
        }
    }
    let mut want: Vec<(u64, u16, u8, bool)> = Vec::new();
    let upto = if halted {
        num(&t["halt_at"]) as usize
    } else {
        usize::MAX
    };
    for (i, c) in t["cycles"]
        .as_array()
        .into_iter()
        .flatten()
        .enumerate()
        .take(upto)
    {
        if c[2].as_str() != Some("idle") {
            want.push((
                i as u64,
                num(&c[0]) as u16,
                num(&c[1]) as u8,
                c[2].as_str() == Some("write"),
            ));
        }
    }
    let ticks = if halted {
        num(&t["halt_at"])
    } else {
        num(&t["ticks"])
    };
    if b.clock != ticks {
        bad += &format!(" cycles={}/{ticks}", b.clock);
    }
    let mut got = b.log.clone();
    got.sort_by_key(|g| g.0);
    if got != want {
        bad += &format!(" bus={got:?}/{want:?}");
    }
    bad
}

#[test]
fn oracle_cases_6809() {
    let Ok(dir) = std::env::var("RELIFT_SST_M6809") else {
        eprintln!("RELIFT_SST_M6809 is not set; skipped");
        return;
    };
    let only: Option<Vec<u8>> = std::env::var("RELIFT_SST_M6809_OPS").ok().map(|s| {
        s.split(',')
            .filter_map(|h| u8::from_str_radix(h.trim(), 16).ok())
            .collect()
    });
    let map = IoMap {
        ranges: Vec::new(),
        default: AddrClass::Device,
    };
    let opts = Options::new(map.clone());
    let mut table: BTreeMap<String, (u64, u64, String)> = BTreeMap::new();
    let mut names: Vec<String> = std::fs::read_dir(&dir)
        .unwrap_or_else(|e| panic!("{dir}: {e}"))
        .filter_map(|e| {
            let n = e.ok()?.file_name().into_string().ok()?;
            n.strip_suffix(".json").map(str::to_string)
        })
        .collect();
    names.sort();
    for name in names {
        let wanted = only.as_ref().is_none_or(|o| {
            u8::from_str_radix(name.rsplit('_').next().unwrap_or(""), 16)
                .is_ok_and(|op| o.contains(&op))
                && name.len() <= 5
        });
        if !wanted {
            continue;
        }
        let path = format!("{dir}/{name}.json");
        let text = std::fs::read(&path).unwrap_or_else(|e| panic!("{path}: {e}"));
        let cases: Vec<J> = serde_json::from_slice(&text).expect("oracle json");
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
        table.insert(name, row);
    }
    let mut failing = Vec::new();
    type Pick = fn(&str) -> bool;
    let groups: [(&str, Pick); 5] = [
        ("page 0", |n| n.len() == 2),
        ("page 2", |n| n.starts_with("10_")),
        ("page 3", |n| n.starts_with("11_")),
        ("entries", |n| n.starts_with("irq_")),
        ("halts and wakes", |n| {
            n.starts_with("cwai_") || n.starts_with("sync_")
        }),
    ];
    for (title, pick) in groups {
        let (mut cases, mut pass, mut forms, mut good) = (0, 0, 0, 0);
        for (n, p, _) in table.iter().filter(|(k, _)| pick(k)).map(|(_, v)| v) {
            cases += n;
            pass += p;
            forms += 1;
            good += u32::from(p == n);
        }
        println!("oracle 6809 {title}: {pass}/{cases} cases, {good} of {forms} forms all pass");
    }
    for (name, (n, p, first)) in &table {
        if p != n {
            failing.push(format!("{name}: {p}/{n} first {first}"));
        }
    }
    for f in &failing {
        println!("  {}", f.chars().take(700).collect::<String>());
    }
    assert!(failing.is_empty(), "{} opcodes fail", failing.len());
}
