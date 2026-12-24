//! The IR-interpreter check of the generated 68000 templates against
//! SingleStepTests 680x0 (68000, v1): each case is lifted with its form's
//! template, the block runs on the `relift-ir` interpreter (a second lift
//! takes an exception site whose guard left the first), and registers,
//! SR, RAM, the prefetch words at the final PC, the data bus and the
//! clocks are compared with the case's final state.
//!
//! The cases are not in the repository: set `RELIFT_M68K_SST` to a
//! directory holding the `*.json.gz` files of the 68000 suite.
//!
//! `single_step_tests_68000_bus_timing` runs the guest lifter's blocks
//! (`lift_bytes`, every access an `IoLoad` or `IoStore` after its ticks)
//! instead, and checks the clock at which each data access starts against
//! the case's bus transactions, besides the final state.

use std::collections::{BTreeMap, HashMap};
use std::io::Read;
use std::path::{Path, PathBuf};
use std::sync::Mutex;

use relift_cpu_m68k::lift::FORMS;
use relift_cpu_m68k::lift::rt::{self, St};
use relift_cpu_m68k::{Options, TAS, decode, lift_bytes, regs, site_addr, xsite_addr};
use relift_ir::interp::{
    self, Devices, Error, Fault, GuestMemory, Intrinsics, NoIntrinsics, State,
};
use relift_ir::{AddrClass, Builder, Exit, Flow, IoMap, Next, Width};

#[derive(Clone, Debug)]
enum J {
    S(String),
    N(f64),
    A(Vec<J>),
    O(Vec<(String, J)>),
    B,
}
fn ws(s: &[u8], i: &mut usize) {
    while *i < s.len() && (s[*i].is_ascii_whitespace() || s[*i] == b',') {
        *i += 1;
    }
}
fn jparse(s: &[u8], i: &mut usize) -> J {
    ws(s, i);
    match s[*i] {
        b'{' => {
            *i += 1;
            let mut o = Vec::new();
            loop {
                ws(s, i);
                if s[*i] == b'}' {
                    *i += 1;
                    return J::O(o);
                }
                let J::S(k) = jparse(s, i) else { panic!("key") };
                while s[*i] != b':' {
                    *i += 1;
                }
                *i += 1;
                o.push((k, jparse(s, i)));
            }
        }
        b'[' => {
            *i += 1;
            let mut a = Vec::new();
            loop {
                ws(s, i);
                if s[*i] == b']' {
                    *i += 1;
                    return J::A(a);
                }
                a.push(jparse(s, i));
            }
        }
        b'"' => {
            *i += 1;
            let st = *i;
            while s[*i] != b'"' {
                *i += 1;
            }
            *i += 1;
            J::S(String::from_utf8_lossy(&s[st..*i - 1]).into())
        }
        b't' | b'f' | b'n' => {
            while s[*i].is_ascii_alphabetic() {
                *i += 1;
            }
            J::B
        }
        _ => {
            let st = *i;
            while matches!(s[*i], b'-' | b'+' | b'.' | b'e' | b'E' | b'0'..=b'9') {
                *i += 1;
            }
            J::N(
                std::str::from_utf8(&s[st..*i])
                    .unwrap()
                    .parse()
                    .unwrap_or(0.0),
            )
        }
    }
}
impl J {
    fn get(&self, k: &str) -> &J {
        match self {
            J::O(o) => o
                .iter()
                .find(|(n, _)| n == k)
                .map(|(_, v)| v)
                .unwrap_or(&J::B),
            _ => &J::B,
        }
    }
    fn u(&self) -> u32 {
        match self {
            J::N(n) => *n as u64 as u32,
            _ => 0,
        }
    }
    fn arr(&self) -> &[J] {
        match self {
            J::A(a) => a,
            _ => &[],
        }
    }
    fn s(&self) -> &str {
        match self {
            J::S(s) => s,
            _ => "",
        }
    }
}

struct Mem(HashMap<u32, u8>, Vec<(bool, u32, usize)>);
impl GuestMemory for Mem {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        self.1.push((false, addr as u32 & 0xFF_FFFF, buf.len()));
        for (k, b) in buf.iter_mut().enumerate() {
            *b = *self
                .0
                .get(&((addr as u32).wrapping_add(k as u32) & 0xFF_FFFF))
                .unwrap_or(&0);
        }
        Ok(())
    }
    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        self.1.push((true, addr as u32 & 0xFF_FFFF, data.len()));
        for (k, b) in data.iter().enumerate() {
            self.0
                .insert((addr as u32).wrapping_add(k as u32) & 0xFF_FFFF, *b);
        }
        Ok(())
    }
}

const REGS: [&str; 15] = [
    "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "a0", "a1", "a2", "a3", "a4", "a5", "a6",
];

fn sr_of(s: &State) -> u32 {
    u32::from(regs::sr(&s.regs))
}

fn slot(r: relift_ir::Reg) -> usize {
    usize::from(r.0)
}

struct Outcome {
    /// Data bus against SST: 0 same accesses in the same order, 1 same
    /// accesses in another order, 2 different accesses.
    bus: u8,
    fields: Vec<&'static str>,
    /// What differed, ours then SST's, for the samples.
    detail: String,
    cycles: u32,
    lift_error: Option<String>,
    took: Option<u32>,
    vec: Option<u32>,
}

fn lift(
    form: usize,
    word: u16,
    pc: u32,
    code: &HashMap<u32, u16>,
    take: Option<u32>,
    xtake: Option<u32>,
) -> Result<(relift_ir::Block, Vec<rt::Access>, Option<u32>), String> {
    let mut b = Builder::new(regs::file(), Width::W32, u64::from(pc));
    let mut st = St::new(pc, code.clone(), take);
    st.xtake = xtake;
    (FORMS[form].4)(u32::from(word), &mut b, &mut st).map_err(|e| format!("{e:?}"))?;
    st.finish(&mut b);
    let next = match st.next {
        Some(v) => Next::Dynamic(v),
        None => Next::Const(u64::from(pc)),
    };
    let bus = st.bus.clone();
    Ok((
        b.finish(
            2,
            Exit {
                next,
                flow: Flow::Jump,
            },
        ),
        bus,
        st.took_vec,
    ))
}

fn run_case(t: &J) -> Outcome {
    let ini = t.get("initial");
    let fin = t.get("final");
    let pc = ini.get("pc").u();
    let pf: Vec<u32> = ini.get("prefetch").arr().iter().map(J::u).collect();
    let mut mem = Mem(HashMap::new(), Vec::new());
    for r in ini.get("ram").arr() {
        let a = r.arr();
        mem.0.insert(a[0].u() & 0xFF_FFFF, a[1].u() as u8);
    }
    let mut code = HashMap::new();
    for &a in mem.0.keys() {
        let a = a & !1;
        let hi = *mem.0.get(&a).unwrap_or(&0) as u16;
        let lo = *mem.0.get(&(a + 1)).unwrap_or(&0) as u16;
        code.insert(a, hi << 8 | lo);
    }
    code.insert(pc & 0xFF_FFFF, pf[0] as u16);
    code.insert((pc + 2) & 0xFF_FFFF, pf[1] as u16);
    let file = regs::file();
    let mut s = State::new(file.len());
    for (i, r) in REGS.iter().enumerate() {
        s.regs[i] = u128::from(ini.get(r).u());
    }
    s.regs[slot(regs::USP)] = u128::from(ini.get("usp").u());
    s.regs[slot(regs::ISP)] = u128::from(ini.get("ssp").u());
    regs::set_sr(&mut s.regs, ini.get("sr").u() as u16);
    let word = pf[0] as u16;
    let form = usize::from(decode(word).0);
    let mut took = None;
    let mut out = Outcome {
        bus: 0,
        fields: Vec::new(),
        detail: String::new(),
        cycles: 0,
        lift_error: None,
        took: None,
        vec: None,
    };
    let mut take = None;
    let mut xtake = None;
    let mut guarded;
    let mut vec: Option<u32>;
    let o = loop {
        let (block, bus, tv) = match lift(form, word, pc, &code, take, xtake) {
            Ok(x) => x,
            Err(e) => {
                out.lift_error = Some(e);
                return out;
            }
        };
        let s0 = s.clone();
        mem.1.clear();
        guarded = bus.iter().filter(|a| a.write && a.guarded).count();
        vec = tv;
        match interp::run(&block, &mut s, &mut mem, &mut NoIntrinsics) {
            Ok(o) => match o.flow {
                Flow::Trap(code) if code >= rt::XSITE && xtake.is_none() => {
                    s = s0;
                    xtake = Some(code - rt::XSITE);
                }
                Flow::Trap(code) if (rt::SITE..rt::XSITE).contains(&code) && take.is_none() => {
                    s = s0;
                    take = Some(code - rt::SITE);
                    took = take;
                }
                _ => break o,
            },
            Err(e) => {
                out.lift_error = Some(format!("run: {e}"));
                return out;
            }
        }
    };
    out.took = took;
    out.vec = vec;
    use std::fmt::Write as _;
    let cmp = |out: &mut Outcome, f: &'static str, ours: u32, sst: u32| {
        if ours != sst {
            out.fields.push(f);
            let _ = write!(out.detail, " {f}={ours:x}/{sst:x}");
        }
    };
    for (i, r) in REGS.iter().enumerate() {
        cmp(&mut out, REGS[i], s.regs[i] as u32, fin.get(r).u());
    }
    cmp(
        &mut out,
        "usp",
        s.regs[slot(regs::USP)] as u32,
        fin.get("usp").u(),
    );
    cmp(
        &mut out,
        "ssp",
        s.regs[slot(regs::ISP)] as u32,
        fin.get("ssp").u(),
    );
    cmp(&mut out, "sr", sr_of(&s), fin.get("sr").u());
    let npc = o.next as u32;
    cmp(&mut out, "pc", npc, fin.get("pc").u());
    let mut bad_ram = false;
    let mut rd_detail = String::new();
    for r in fin.get("ram").arr() {
        let a = r.arr();
        let ours = *mem.0.get(&(a[0].u() & 0xFF_FFFF)).unwrap_or(&0);
        if ours != a[1].u() as u8 {
            bad_ram = true;
            if rd_detail.len() < 200 {
                let _ = write!(rd_detail, " [{:x}]={ours:x}/{:x}", a[0].u(), a[1].u());
            }
        }
    }
    if bad_ram {
        out.fields.push("ram");
        out.detail.push_str(&rd_detail);
    }
    let fpf: Vec<u32> = fin.get("prefetch").arr().iter().map(J::u).collect();
    let rd = |m: &Mem, a: u32| -> u32 {
        let a = a & 0xFF_FFFF;
        match (m.0.get(&a), m.0.get(&((a + 1) & 0xFF_FFFF))) {
            (Some(h), Some(l)) => (*h as u32) << 8 | *l as u32,
            _ => code.get(&a).map(|w| *w as u32).unwrap_or(0),
        }
    };
    if fpf.len() == 2 {
        let (p0, p1) = (rd(&mem, npc), rd(&mem, npc.wrapping_add(2)));
        if p0 != fpf[0] || p1 != fpf[1] {
            out.fields.push("prefetch");
            let _ = write!(out.detail, " pf={p0:x},{p1:x}/{:x},{:x}", fpf[0], fpf[1]);
        }
    }
    {
        let mut log = std::mem::take(&mut mem.1);
        let mut drop = guarded;
        while drop > 0 {
            if let Some(p) = log.iter().rposition(|x| !x.0) {
                log.remove(p);
            }
            drop -= 1;
        }
        let words = |w: bool| -> Vec<u32> {
            let mut v = Vec::new();
            for (wr, a, n) in &log {
                if *wr == w {
                    if *n == 1 {
                        v.push(*a)
                    } else {
                        for k in 0..(*n / 2) {
                            v.push((a + 2 * k as u32) & !1)
                        }
                    }
                }
            }
            v
        };
        let sst = |w: bool| -> Vec<u32> {
            let mut v = Vec::new();
            for x in t.get("transactions").arr() {
                let a = x.arr();
                let k = a[0].s();
                if k == "n" {
                    continue;
                }
                let fc = a[2].u();
                if fc == 2 || fc == 6 {
                    continue;
                }
                let wr = k == "w";
                if wr == w || k == "t" {
                    let addr = a[3].u() & 0xFF_FFFF;
                    v.push(if a[4].s() == ".b" { addr } else { addr & !1 });
                }
            }
            v
        };
        let (or, ow, sr, sw) = (words(false), words(true), sst(false), sst(true));
        let mut s1 = or.clone();
        s1.extend(&ow);
        s1.sort();
        let mut s2 = sr.clone();
        s2.extend(&sw);
        s2.sort();
        if s1 != s2 {
            out.bus = 2;
        } else if or != sr || ow != sw {
            out.bus = 1;
        }
    }
    out.cycles = s.regs[slot(regs::CYC)] as u32;
    cmp(
        &mut out,
        "cycles",
        s.regs[slot(regs::CYC)] as u32,
        t.get("length").u(),
    );
    out
}

/// The tally of one file.
#[derive(Default)]
struct Tally {
    n: u64,
    pass_state: u64,
    pass_cycles: u64,
    pass_all: u64,
    lift_err: u64,
    exc: u64,
    exc_pass: u64,
    bus_order: u64,
    bus_set: u64,
    fails: BTreeMap<String, u64>,
    failed: Vec<String>,
    samples: Vec<String>,
}

fn check_file(path: &Path) -> (String, Tally) {
    let key = path
        .file_name()
        .map(|f| f.to_string_lossy().trim_end_matches(".json.gz").to_string())
        .unwrap_or_default();
    let mut raw = Vec::new();
    let file = std::fs::File::open(path).expect("opens a case file");
    flate2::read::GzDecoder::new(file)
        .read_to_end(&mut raw)
        .expect("reads a gzip case file");
    let mut p = 0;
    let all = jparse(&raw, &mut p);
    let mut t = Tally::default();
    for case in all.arr() {
        let name = case.get("name").s().to_string();
        let o = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| run_case(case)))
            .unwrap_or_else(|_| Outcome {
                bus: 0,
                fields: vec![],
                detail: String::new(),
                cycles: 0,
                lift_error: Some("panic".into()),
                took: None,
                vec: None,
            });
        t.n += 1;
        if o.took.is_some() {
            t.exc += 1;
        }
        if let Some(e) = &o.lift_error {
            t.lift_err += 1;
            t.failed.push(format!("{key}\t{name}\tlifterr"));
            if t.samples.len() < 3 {
                t.samples.push(format!("{name}: {e}"));
            }
            continue;
        }
        let state_ok = o.fields.iter().all(|f| *f == "cycles");
        if o.bus == 0 {
            t.bus_order += 1;
        }
        if o.bus <= 1 {
            t.bus_set += 1;
        }
        if !o.fields.contains(&"cycles") {
            t.pass_cycles += 1;
        }
        if state_ok {
            t.pass_state += 1;
            if o.took.is_some() {
                t.exc_pass += 1;
            }
        } else {
            *t.fails.entry(o.fields.join(",")).or_default() += 1;
            t.failed
                .push(format!("{key}\t{name}\t{}", o.fields.join(",")));
            if t.samples.len() < 3 {
                t.samples
                    .push(format!("{name}: took {:?}{}", o.took, o.detail));
            }
        }
        if o.fields.is_empty() {
            t.pass_all += 1;
        }
    }
    (key, t)
}

/// Every case of SingleStepTests 680x0 (68000) in the directory named by
/// `RELIFT_M68K_SST` (the `*.json.gz` files), lifted and run on the IR
/// interpreter. Prints the tally per file and in total; fails below the
/// floors in `RELIFT_M68K_SST_MIN` (`STATE,CYCLES`, default the totals
/// the templates reach). `RELIFT_M68K_SST_FAILS` names a file for the
/// failing cases (file, case, fields). Skips when the variable is unset.
#[test]
fn single_step_tests_68000() {
    let Some(dir) = std::env::var_os("RELIFT_M68K_SST") else {
        eprintln!("RELIFT_M68K_SST unset: skipped");
        return;
    };
    let mut files: Vec<PathBuf> = std::fs::read_dir(&dir)
        .expect("RELIFT_M68K_SST is a directory")
        .filter_map(|e| e.ok().map(|e| e.path()))
        .filter(|p| p.to_string_lossy().ends_with(".json.gz"))
        .collect();
    files.sort();
    assert!(!files.is_empty(), "no .json.gz files in RELIFT_M68K_SST");
    std::panic::set_hook(Box::new(|_| {}));
    let queue = Mutex::new(files);
    let results: Mutex<BTreeMap<String, Tally>> = Mutex::new(BTreeMap::new());
    let threads = std::thread::available_parallelism().map_or(4, |n| n.get().min(32));
    std::thread::scope(|sc| {
        for _ in 0..threads {
            sc.spawn(|| {
                while let Some(f) = queue.lock().ok().and_then(|mut q| q.pop()) {
                    let (k, t) = check_file(&f);
                    if let Ok(mut r) = results.lock() {
                        r.insert(k, t);
                    }
                }
            });
        }
    });
    let _ = std::panic::take_hook();
    let r = results.into_inner().unwrap_or_default();
    let mut tot = Tally::default();
    for (k, t) in &r {
        println!(
            "{k:14} {:5} state {:5} cycles {:5} all {:5} lifterr {:4} exc {:4}/{:4} bus {:5}/{:5} {:?}",
            t.n,
            t.pass_state,
            t.pass_cycles,
            t.pass_all,
            t.lift_err,
            t.exc_pass,
            t.exc,
            t.bus_order,
            t.bus_set,
            t.fails
        );
        for s in &t.samples {
            println!("    {s}");
        }
        tot.n += t.n;
        tot.pass_state += t.pass_state;
        tot.pass_cycles += t.pass_cycles;
        tot.pass_all += t.pass_all;
        tot.lift_err += t.lift_err;
        tot.exc += t.exc;
        tot.exc_pass += t.exc_pass;
        tot.bus_order += t.bus_order;
        tot.bus_set += t.bus_set;
    }
    println!(
        "TOTAL {} state-pass {} cycles-pass {} all-pass {} lift-errors {} exception-cases {} (state-pass {}) bus-order {} bus-set {}",
        tot.n,
        tot.pass_state,
        tot.pass_cycles,
        tot.pass_all,
        tot.lift_err,
        tot.exc,
        tot.exc_pass,
        tot.bus_order,
        tot.bus_set
    );
    if let Some(out) = std::env::var_os("RELIFT_M68K_SST_FAILS") {
        let mut v: Vec<&String> = r.values().flat_map(|t| &t.failed).collect();
        v.sort();
        let text: String = v.iter().map(|l| format!("{l}\n")).collect();
        relift_cache::write_if_changed(Path::new(&out), text.as_bytes())
            .expect("writes RELIFT_M68K_SST_FAILS");
    }
    let min = std::env::var("RELIFT_M68K_SST_MIN").unwrap_or_else(|_| "996320,1000060".into());
    let (ms, mc) = min
        .split_once(',')
        .expect("RELIFT_M68K_SST_MIN is STATE,CYCLES");
    let (ms, mc): (u64, u64) = (ms.parse().expect("a count"), mc.parse().expect("a count"));
    assert_eq!(tot.lift_err, 0, "lift errors");
    assert!(
        tot.pass_state >= ms,
        "state passes {} below {ms}",
        tot.pass_state
    );
    assert!(
        tot.pass_cycles >= mc,
        "cycle passes {} below {mc}",
        tot.pass_cycles
    );
}
/// The machine of the bus-timing check: every address a device, so each
/// access reaches it with the clock; the log holds the clock, direction,
/// address and size of each.
struct Timed {
    map: IoMap,
    now: std::rc::Rc<std::cell::Cell<u64>>,
    log: Vec<(u64, bool, u32, usize)>,
}

impl Devices for Timed {
    fn tick(&mut self, cycles: u64) {
        self.now.set(self.now.get() + cycles);
    }
    fn map(&self) -> &IoMap {
        &self.map
    }
    fn io_read(
        &mut self,
        mem: &mut dyn GuestMemory,
        addr: u64,
        buf: &mut [u8],
    ) -> Result<(), Fault> {
        self.log
            .push((self.now.get(), false, addr as u32, buf.len()));
        mem.read(addr, buf)
    }
    fn io_write(&mut self, mem: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        self.log
            .push((self.now.get(), true, addr as u32, data.len()));
        mem.write(addr, data)
    }
    fn sync(
        &mut self,
        _state: &mut State,
        _mem: &mut dyn GuestMemory,
        _next: u64,
    ) -> Result<Option<u64>, Error> {
        Ok(None)
    }
}

/// TAS's locked cycle on a copy of RAM: the clock, address and byte of
/// each, applied to RAM and logged as a read and a write 6 clocks later
/// after the block.
struct TasLog {
    ram: HashMap<u32, u8>,
    now: std::rc::Rc<std::cell::Cell<u64>>,
    done: Vec<(u64, u32, u8)>,
}

impl Intrinsics for TasLog {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        if name != TAS {
            return Ok(0);
        }
        let a = args[0] as u32 & 0xFF_FFFF;
        let v = *self.ram.get(&a).unwrap_or(&0);
        self.done.push((self.now.get(), a, v));
        Ok(u128::from(v))
    }
}

/// One case of the bus-timing check.
#[derive(Default)]
struct TimedOutcome {
    state_ok: bool,
    cycles_ok: bool,
    /// Data accesses of the case, and those ours start at the same clock.
    sst: u64,
    matched: u64,
    detail: String,
    /// The state fields that differ, ours then SST's.
    state: String,
    /// The names of those fields, as the stage-1 check's fails list has them.
    fields: String,
    error: Option<String>,
}

fn timed_case(t: &J) -> TimedOutcome {
    let ini = t.get("initial");
    let fin = t.get("final");
    let pc = ini.get("pc").u();
    let pf: Vec<u32> = ini.get("prefetch").arr().iter().map(J::u).collect();
    let mut mem = Mem(HashMap::new(), Vec::new());
    for r in ini.get("ram").arr() {
        let a = r.arr();
        mem.0.insert(a[0].u() & 0xFF_FFFF, a[1].u() as u8);
    }
    let mut bytes = Vec::new();
    for k in 0..5u32 {
        let a = pc.wrapping_add(2 * k) & 0xFF_FFFF;
        let w = match k {
            0 => pf[0] as u16,
            1 => pf[1] as u16,
            _ => {
                u16::from(*mem.0.get(&a).unwrap_or(&0)) << 8
                    | u16::from(*mem.0.get(&((a + 1) & 0xFF_FFFF)).unwrap_or(&0))
            }
        };
        bytes.extend_from_slice(&w.to_be_bytes());
    }
    let mut s = State::new(regs::file().len());
    for (i, r) in REGS.iter().enumerate() {
        s.regs[i] = u128::from(ini.get(r).u());
    }
    s.regs[slot(regs::USP)] = u128::from(ini.get("usp").u());
    s.regs[slot(regs::ISP)] = u128::from(ini.get("ssp").u());
    regs::set_sr(&mut s.regs, ini.get("sr").u() as u16);
    let mut dev = Timed {
        map: IoMap {
            ranges: Vec::new(),
            default: AddrClass::Device,
        },
        now: std::rc::Rc::new(std::cell::Cell::new(0)),
        log: Vec::new(),
    };
    let mut opts = Options::new(dev.map.clone());
    opts.sync = relift_cpu_m68k::SyncPolicy::Blocks;
    let mut out = TimedOutcome::default();
    let mut at = u64::from(pc & 0xFF_FFFF);

    let next = loop {
        let l = match lift_bytes(&bytes, at, &opts) {
            Ok(l) => l,
            Err(e) => {
                out.error = Some(format!("{at:#x}: {e}"));
                return out;
            }
        };
        let mut tas = TasLog {
            ram: mem.0.clone(),
            now: dev.now.clone(),
            done: Vec::new(),
        };
        let o = match interp::run_with(&l.block, &mut s, &mut mem, &mut tas, &mut dev) {
            Ok(o) => o,
            Err(e) => {
                out.error = Some(format!("run {at:#x}: {e}"));
                return out;
            }
        };
        for (tm, a, v) in tas.done {
            mem.0.insert(a, v | 0x80);
            dev.log.push((tm, false, a, 1));
            dev.log.push((tm + 6, true, a, 1));
        }
        at = match o.flow {
            Flow::Trap(c) if (rt::XSITE..rt::XSITE + 0x100).contains(&c) => {
                xsite_addr(at, c - rt::XSITE)
            }
            Flow::Trap(c) if (rt::SITE..rt::XSITE).contains(&c) => site_addr(at, c - rt::SITE),
            _ => break o.next,
        };
    };
    let mut bad = String::new();
    {
        use std::fmt::Write as _;
        let mut cmp = |f: &str, ours: u32, sst: u32| {
            if ours != sst {
                let _ = write!(bad, " {f}={ours:x}/{sst:x}");
            }
        };
        for (i, r) in REGS.iter().enumerate() {
            cmp(r, s.regs[i] as u32, fin.get(r).u());
        }
        cmp("usp", s.regs[slot(regs::USP)] as u32, fin.get("usp").u());
        cmp("ssp", s.regs[slot(regs::ISP)] as u32, fin.get("ssp").u());
        cmp("sr", sr_of(&s), fin.get("sr").u());
        cmp("pc", next as u32, fin.get("pc").u() & 0xFF_FFFF);
        for r in fin.get("ram").arr() {
            let a = r.arr();
            let ours = *mem.0.get(&(a[0].u() & 0xFF_FFFF)).unwrap_or(&0);
            cmp(
                &format!("[{:x}]", a[0].u()),
                u32::from(ours),
                a[1].u() & 0xFF,
            );
        }
    }
    let ok = bad.is_empty();
    out.state = bad.clone();
    out.fields = bad
        .split_whitespace()
        .map(|f| {
            let n = f.split('=').next().unwrap_or("");
            if n.starts_with('[') { "ram" } else { n }.to_string()
        })
        .collect::<std::collections::BTreeSet<_>>()
        .into_iter()
        .collect::<Vec<_>>()
        .join(",");
    out.state_ok = ok;
    out.cycles_ok = dev.now.get() == u64::from(t.get("length").u());
    if !out.cycles_ok {
        use std::fmt::Write as _;
        let _ = write!(
            out.state,
            " cycles={}/{}",
            dev.now.get(),
            t.get("length").u()
        );
    }
    let mut ours: Vec<(u64, bool, u32)> = Vec::new();
    for (tm, w, a, n) in &dev.log {
        if *n == 1 {
            ours.push((*tm, *w, *a & 0xFF_FFFF));
        } else {
            for k in 0..(*n as u32 / 2) {
                ours.push((tm + 4 * u64::from(k), *w, (a + 2 * k) & 0xFF_FFFE));
            }
        }
    }
    let mut theirs: Vec<(u64, bool, u32)> = Vec::new();
    let mut clock = 0u64;
    for x in t.get("transactions").arr() {
        let a = x.arr();
        let k = a[0].s();
        let len = u64::from(a[1].u());
        if k != "n" {
            let fc = a[2].u();
            if fc != 2 && fc != 6 && k != "t" {
                let addr = a[3].u() & 0xFF_FFFF;
                let addr = if a[4].s() == ".b" { addr } else { addr & !1 };
                theirs.push((clock, k == "w", addr));
            }
        }
        clock += len;
    }
    out.sst = theirs.len() as u64;
    let mut pool = ours.clone();
    for x in &theirs {
        if let Some(p) = pool.iter().position(|y| y == x) {
            pool.remove(p);
            out.matched += 1;
        }
    }
    if out.matched != out.sst || ours.len() != theirs.len() {
        use std::fmt::Write as _;
        let _ = write!(out.detail, "ours {ours:?} sst {theirs:?}");
    }
    out
}

/// The bus-timing check over every case in `RELIFT_M68K_SST`: the state
/// and clocks of the guest lifter's blocks, and the clock of each data
/// access against the case's transactions. Prints the tallies; fails
/// below the floors in `RELIFT_M68K_SST_TIMING_MIN` (`STATE,ACCESSES`,
/// default the totals the templates reach). Skips when the variable is
/// unset.
#[test]
fn single_step_tests_68000_bus_timing() {
    let Some(dir) = std::env::var_os("RELIFT_M68K_SST") else {
        eprintln!("RELIFT_M68K_SST unset: skipped");
        return;
    };
    let mut files: Vec<PathBuf> = std::fs::read_dir(&dir)
        .expect("RELIFT_M68K_SST is a directory")
        .filter_map(|e| e.ok().map(|e| e.path()))
        .filter(|p| p.to_string_lossy().ends_with(".json.gz"))
        .collect();
    files.sort();
    if let Ok(only) = std::env::var("RELIFT_M68K_SST_ONLY") {
        files.retain(|f| {
            f.file_name().is_some_and(|n| {
                only.split(',')
                    .any(|o| n.to_string_lossy() == format!("{o}.json.gz"))
            })
        });
    }
    let queue = Mutex::new(files);
    let results: Mutex<BTreeMap<String, [u64; 7]>> = Mutex::new(BTreeMap::new());
    let samples: Mutex<Vec<String>> = Mutex::new(Vec::new());
    let failed: Mutex<Vec<String>> = Mutex::new(Vec::new());
    let threads = std::thread::available_parallelism().map_or(4, |n| n.get().min(32));
    std::thread::scope(|sc| {
        for _ in 0..threads {
            sc.spawn(|| {
                while let Some(f) = queue.lock().ok().and_then(|mut q| q.pop()) {
                    let key = f
                        .file_name()
                        .map(|f| f.to_string_lossy().trim_end_matches(".json.gz").to_string())
                        .unwrap_or_default();
                    let mut raw = Vec::new();
                    flate2::read::GzDecoder::new(std::fs::File::open(&f).expect("opens"))
                        .read_to_end(&mut raw)
                        .expect("reads");
                    let mut p = 0;
                    let all = jparse(&raw, &mut p);
                    let mut t = [0u64; 7];
                    let mut shown = 0;
                    for case in all.arr() {
                        let o = timed_case(case);
                        if !o.state_ok
                            && let Ok(mut f) = failed.lock()
                        {
                            f.push(format!("{key}\t{}\t{}", case.get("name").s(), o.fields));
                        }
                        t[0] += 1;
                        t[1] += u64::from(o.state_ok);
                        t[2] += u64::from(o.cycles_ok);
                        t[3] += o.sst;
                        t[4] += o.matched;
                        t[5] += u64::from(
                            o.error.is_none() && o.matched == o.sst && o.detail.is_empty(),
                        );
                        t[6] += u64::from(o.error.is_some());
                        if (o.error.is_some()
                            || !o.state.is_empty()
                            || std::env::var_os("RELIFT_M68K_SST_TIMES").is_some()
                                && !o.detail.is_empty())
                            && shown < 3
                        {
                            shown += 1;
                            if let Ok(mut s) = samples.lock() {
                                s.push(format!(
                                    "{key} {}: {} state{} | {}",
                                    case.get("name").s(),
                                    o.error.unwrap_or_default(),
                                    o.state,
                                    o.detail
                                ));
                            }
                        }
                    }
                    if let Ok(mut r) = results.lock() {
                        r.insert(key, t);
                    }
                }
            });
        }
    });
    let r = results.into_inner().unwrap_or_default();
    let mut tot = [0u64; 7];
    for (k, t) in &r {
        println!(
            "{k:14} {:5} state {:5} cycles {:5} accesses {:6}/{:6} cases-timed {:5} errors {}",
            t[0], t[1], t[2], t[4], t[3], t[5], t[6]
        );
        for (a, b) in tot.iter_mut().zip(t) {
            *a += b;
        }
    }
    for s in samples.into_inner().unwrap_or_default().iter().take(400) {
        println!("    {s}");
    }
    println!(
        "TIMING TOTAL {} state-pass {} cycles-pass {} accesses-at-their-clock {} of {} cases-all-timed {} errors {}",
        tot[0], tot[1], tot[2], tot[4], tot[3], tot[5], tot[6]
    );
    if let Some(out) = std::env::var_os("RELIFT_M68K_SST_TIMING_FAILS") {
        let mut v = failed.into_inner().unwrap_or_default();
        v.sort();
        let text: String = v.iter().map(|l| format!("{l}\n")).collect();
        relift_cache::write_if_changed(Path::new(&out), text.as_bytes())
            .expect("writes RELIFT_M68K_SST_TIMING_FAILS");
    }
    let min = std::env::var("RELIFT_M68K_SST_TIMING_MIN").unwrap_or_else(|_| "0,0".into());
    let (ms, ma) = min.split_once(',').expect("STATE,ACCESSES");
    let (ms, ma): (u64, u64) = (ms.parse().expect("a count"), ma.parse().expect("a count"));
    assert_eq!(tot[6], 0, "lift or run errors");
    assert!(tot[1] >= ms, "state passes {} below {ms}", tot[1]);
    assert!(tot[4] >= ma, "timed accesses {} below {ma}", tot[4]);
}
