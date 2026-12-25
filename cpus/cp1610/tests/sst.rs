//! SingleStepTests-style vectors from the MAME CP1610 core on the IR
//! interpreter: each case lifts the instruction at R7 with the generated
//! templates, runs it (after SDBD, the prefixed instruction's block too;
//! with an interrupt pending, the interrupt entry when the instruction is
//! interruptible and I is set) and compares R0 to R7, S Z O C, I, the
//! memory the case lists, the cycle count and the address, value and
//! direction of every bus access in order. MAME places no access at a
//! cycle, so the cycle of each access is not compared.
//!
//! The vectors are not in the repository: `scripts/ci/cp1610-sst.sh`
//! builds the generator (`check/oracle/cp1610`) and writes them. Point
//! `RELIFT_SST_CP1610` at the JSON-lines file to run it; without the
//! variable the test passes without running.
//!
//! The cases where MAME and the GI manual disagree are counted under their
//! reason (`cpus/cp1610/README.md` records each); they must differ from
//! MAME, so a reason that stops applying fails the test.

use std::cell::RefCell;
use std::collections::{BTreeMap, HashMap};

use relift_cpu_cp1610::{BEXT, DBD, Entry, HLT, Options, SIN, TCI, lift_words, regs};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, IoMap};
use serde_json::Value as J;

struct Bus {
    mem: HashMap<u16, u16>,
    clock: u64,
    log: Vec<(u64, u16, u16, bool)>,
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
        let v = b.mem.get(&a).copied().unwrap_or(0);
        buf[..2].copy_from_slice(&v.to_le_bytes());
        let t = b.clock;
        b.log.push((t, a, v, false));
        Ok(())
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut b = self.bus.borrow_mut();
        let a = addr as u16;
        let v = u16::from_le_bytes([data[0], data[1]]);
        b.mem.insert(a, v);
        let t = b.clock;
        b.log.push((t, a, v, true));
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
    bext: u16,
}

impl Intrinsics for Intr {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        match name {
            HLT | TCI | SIN => Ok(0),
            BEXT => Ok(u128::from((self.bext >> (args[0] & 15)) & 1)),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

fn num(v: &J) -> u64 {
    v.as_u64().unwrap_or(0)
}

/// Why MAME and the model differ on a case, when they are known to; `bad`
/// is what differs.
fn known(op: u16, sdbd: bool, ini: &J, bad: &str) -> Option<&'static str> {
    if sdbd && op < 0x280 {
        return Some("SDBD before an instruction without an external read: MAME skips it");
    }
    if sdbd && (op >> 3) & 7 == 0 {
        return Some("SDBD with a direct address: MAME reads through R0");
    }
    if sdbd && op < 0x2C0 && (op >> 3) & 7 == op & 7 && op & 7 != 7 {
        return Some(
            "SDBD MVI@ into its own pointer: MAME writes the low byte before the high read",
        );
    }
    if sdbd && (0x300..0x380).contains(&op) && bad.starts_with(" sw=") && !bad[4..].contains(' ') {
        return Some("SDBD SUB or CMP of 0: MAME loses the carry in a 16-bit temporary");
    }
    if op == 0x007 && !sdbd {
        return Some("SETC: MAME charges 6 cycles, the manual 4");
    }
    if (0x07C..0x080).contains(&op) {
        return Some("SARC Rr,2: MAME charges 6 cycles, the manual 8");
    }
    let r = |i: usize| num(&ini["r"][i]) as u16;
    if (0x020..0x028).contains(&op) && op != 0x027 && r(usize::from(op & 7)) == 0 {
        return Some("NEGR of 0: MAME clears C");
    }
    None
}

/// Runs one case; gives what differs, empty when it passes.
fn run_case(t: &J, opts: &Options, map: &IoMap) -> String {
    let (ini, fin) = (&t["initial"], &t["final"]);
    let bus = RefCell::new(Bus {
        mem: HashMap::new(),
        clock: 0,
        log: Vec::new(),
    });
    for e in ini["ram"].as_array().into_iter().flatten() {
        bus.borrow_mut()
            .mem
            .insert(num(&e[0]) as u16, num(&e[1]) as u16);
    }
    let mut st = State::new(regs::DECLS.len());
    for (i, r) in regs::GPR.iter().enumerate() {
        st.regs[r.index()] = u128::from(num(&ini["r"][i]));
    }
    let sw = num(&ini["sw"]);
    for (r, bit) in regs::SW_BITS {
        st.regs[r.index()] = u128::from((sw >> bit) & 1);
    }
    st.regs[regs::FI.index()] = u128::from(num(&ini["i"]) & 1);
    let mut intr = Intr {
        bext: num(&t["bext"]) as u16,
    };
    let mut next = num(&ini["r"][7]);
    let mut last_interruptible = false;
    for _ in 0..3 {
        let pc = next as u16;
        let words: Vec<u16> = {
            let b = bus.borrow();
            (0..3)
                .map(|o| b.mem.get(&pc.wrapping_add(o)).copied().unwrap_or(0))
                .collect()
        };
        let l = match lift_words(&words, next, opts) {
            Ok(l) => l,
            Err(e) => return format!("lift: {e}"),
        };
        last_interruptible = l.interruptible;
        {
            let mut b = bus.borrow_mut();
            let base = b.clock;
            for &(off, k) in &l.fetches {
                let a = pc.wrapping_add(off);
                let v = b.mem.get(&a).copied().unwrap_or(0);
                b.log.push((base + u64::from(k), a, v, false));
            }
        }
        let mut dev = Dev { bus: &bus, map };
        match interp::run_verified(&l.block, &mut st, &mut NoMem, &mut intr, &mut dev) {
            Ok(o) => next = o.next,
            Err(e) => return format!("run: {e}"),
        }
        if next & DBD == 0 {
            break;
        }
    }
    let irq = num(&t["irq"]) == 1;
    if irq && last_interruptible && st.regs[regs::FI.index()] == 1 {
        st.regs[regs::PC.index()] = u128::from(next);
        let l = match lift_words(&[], Entry::Interrupt.addr(), opts) {
            Ok(l) => l,
            Err(e) => return format!("lift entry: {e}"),
        };
        let mut dev = Dev { bus: &bus, map };
        match interp::run_verified(&l.block, &mut st, &mut NoMem, &mut intr, &mut dev) {
            Ok(o) => next = o.next,
            Err(e) => return format!("run entry: {e}"),
        }
    }
    let mut bad = String::new();
    if next != num(&fin["r"][7]) {
        bad += &format!(" r7={next:#x}/{:#x}", num(&fin["r"][7]));
    }
    for (i, r) in regs::GPR.iter().enumerate() {
        let v = st.regs[r.index()] as u64;
        if v != num(&fin["r"][i]) {
            bad += &format!(" r{i}={v:#x}/{:#x}", num(&fin["r"][i]));
        }
    }
    let sw = regs::SW_BITS.iter().fold(0u64, |p, (r, bit)| {
        p | ((st.regs[r.index()] as u64 & 1) << bit)
    });
    if sw != num(&fin["sw"]) {
        bad += &format!(" sw={sw:#x}/{:#x}", num(&fin["sw"]));
    }
    if st.regs[regs::FI.index()] as u64 != num(&fin["i"]) {
        bad += &format!(" i={}/{}", st.regs[regs::FI.index()], num(&fin["i"]));
    }
    let b = bus.borrow();
    for e in fin["ram"].as_array().into_iter().flatten() {
        let a = num(&e[0]) as u16;
        let v = b.mem.get(&a).copied().unwrap_or(0);
        if u64::from(v) != num(&e[1]) {
            bad += &format!(" ram[{a:#x}]={v:#x}/{:#x}", num(&e[1]));
            break;
        }
    }
    if b.clock != num(&t["cycles"]) {
        bad += &format!(" cycles={}/{}", b.clock, num(&t["cycles"]));
    }
    let want: Vec<(u16, u16, bool)> = t["bus"]
        .as_array()
        .into_iter()
        .flatten()
        .map(|c| {
            (
                num(&c[0]) as u16,
                num(&c[1]) as u16,
                c[2].as_str() == Some("w"),
            )
        })
        .collect();
    let mut got = b.log.clone();
    got.sort_by_key(|g| g.0);
    let got: Vec<(u16, u16, bool)> = got.iter().map(|g| (g.1, g.2, g.3)).collect();
    if got != want {
        bad += &format!(" bus={got:?}/{want:?}");
    }
    bad
}

#[test]
fn mame_vectors() {
    let Ok(path) = std::env::var("RELIFT_SST_CP1610") else {
        eprintln!("RELIFT_SST_CP1610 is not set; skipped");
        return;
    };
    let text = std::fs::read_to_string(&path).unwrap_or_else(|e| panic!("{path}: {e}"));
    let map = IoMap {
        ranges: Vec::new(),
        default: AddrClass::Device,
    };
    let opts = Options::new(map.clone());
    let mut table: BTreeMap<String, (u64, u64, String)> = BTreeMap::new();
    let mut reasons: BTreeMap<&'static str, (u64, u64)> = BTreeMap::new();
    for line in text.lines().filter(|l| !l.trim().is_empty()) {
        let t: J = serde_json::from_str(line).expect("vector json");
        let name = t["name"].as_str().unwrap_or("");
        let mut parts: Vec<&str> = name.split(' ').collect();
        parts.pop();
        let class = parts.join(" ");
        let sdbd = class.starts_with("sdbd");
        let pc = num(&t["initial"]["r"][7]) as u16;
        let ram: HashMap<u16, u16> = t["initial"]["ram"]
            .as_array()
            .into_iter()
            .flatten()
            .map(|e| (num(&e[0]) as u16, num(&e[1]) as u16))
            .collect();
        let at = |o: u16| ram.get(&pc.wrapping_add(o)).copied().unwrap_or(0) & 0x3FF;
        let (op, sdbd) = match (sdbd, at(0)) {
            (true, _) | (false, 0x001) => (at(1), true),
            (false, op) => (op, false),
        };
        let bad = run_case(&t, &opts, &map);
        if let Some(why) = known(op, sdbd, &t["initial"], &bad) {
            let e = reasons.entry(why).or_default();
            e.0 += 1;
            if !bad.is_empty() {
                e.1 += 1;
            }
            continue;
        }
        let row = table.entry(class).or_default();
        row.0 += 1;
        if bad.is_empty() {
            row.1 += 1;
        } else if row.2.is_empty() {
            row.2 = format!("{name}:{bad}");
        }
    }
    let (mut cases, mut pass) = (0, 0);
    let mut failing = Vec::new();
    for (class, (n, p, first)) in &table {
        cases += n;
        pass += p;
        if p != n {
            failing.push(format!("{class}: {p}/{n} first {first}"));
        }
    }
    println!(
        "sst cp1610: {pass}/{cases} cases, {} of {} classes all pass",
        table.len() - failing.len(),
        table.len()
    );
    for (why, (n, differ)) in &reasons {
        println!("  known: {why}: {differ}/{n} differ");
    }
    for f in &failing {
        println!("  {}", f.chars().take(800).collect::<String>());
    }
    assert!(failing.is_empty(), "{} classes fail", failing.len());
    for (why, (n, differ)) in &reasons {
        assert_eq!(n, differ, "{why}: some cases agree with MAME");
    }
}
