//! The SH-4 lifter against SingleStepTests sh4 (MIT), every integer and
//! system encoding: each case's NOP, the instruction, and the instructions
//! after it run as in `tests/sst.rs` (three instructions from the one under
//! test, on the `relift-ir` interpreter), and R0 to R15, the other bank's
//! R0 to R7, SR whole (MD, RB, BL, FD, M, Q, the mask, S and T), SSR, SPC,
//! SGR, DBR, GBR, VBR, MACH, MACL, PR, the final PC and the writes are
//! compared with the case's final state.
//!
//! The suite comes from a Dreamcast core's interpreter, whose `TRAPA` does
//! nothing: those cases are checked against the manual's exception entry
//! instead, from the case's initial state, and counted apart; so are the
//! `SLEEP` cases, where the oracle runs the `SLEEP` again and again while
//! the lifter calls the per-CPU layer once and goes on. The FPU
//! encodings (every `1111` word and the FPUL and FPSCR moves) are not in
//! this overlay yet; their files must decode as illegal and are counted
//! apart too. The cache and TLB intrinsics and `SLEEP` do nothing here.
//!
//! The cases are not in the repository: set `RELIFT_SH4_SST` to a directory
//! holding the suite's `*.json.bin` files.

use std::collections::{BTreeMap, HashMap};
use std::path::Path;

use relift_cpu_sh::{CACHE, LDTLB, Options, PREF, SLEEP, Variant, decode, lift_bytes, regs};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{Endian, IoMap, Reg};

/// SR's bits on the SH-4: MD RB BL, FD, M Q, I3-I0, S T.
const SR_BITS: u32 = 0x7000_83F3;

#[derive(Clone, Copy)]
struct Cpu {
    r: [u32; 16],
    bank: [u32; 8],
    pc: u32,
    gbr: u32,
    sr: u32,
    ssr: u32,
    spc: u32,
    vbr: u32,
    sgr: u32,
    dbr: u32,
    macl: u32,
    mach: u32,
    pr: u32,
}

struct Cycle {
    actions: u32,
    fetch: (u32, u32),
    write: (u32, u64, u32),
    read: (u32, u64, u32),
}

struct Case {
    initial: Cpu,
    last: Cpu,
    cycles: Vec<Cycle>,
    opcodes: [u32; 5],
}

fn u32_at(b: &[u8], p: usize) -> u32 {
    u32::from_le_bytes(b[p..p + 4].try_into().unwrap())
}

fn u64_at(b: &[u8], p: usize) -> u64 {
    u64::from_le_bytes(b[p..p + 8].try_into().unwrap())
}

fn state(b: &[u8], p: usize) -> (usize, Cpu) {
    let sz = u32_at(b, p) as usize;
    let v = |i: usize| u32_at(b, p + 8 + 4 * i);
    let mut r = [0; 16];
    for (i, x) in r.iter_mut().enumerate() {
        *x = v(i);
    }
    let mut bank = [0; 8];
    for (i, x) in bank.iter_mut().enumerate() {
        *x = v(16 + i);
    }
    (
        sz,
        Cpu {
            r,
            bank,
            pc: v(56),
            gbr: v(57),
            sr: v(58),
            ssr: v(59),
            spc: v(60),
            vbr: v(61),
            sgr: v(62),
            dbr: v(63),
            macl: v(64),
            mach: v(65),
            pr: v(66),
        },
    )
}

fn cases(b: &[u8]) -> Vec<Case> {
    let mut out = Vec::new();
    let mut p = 0;
    while p + 4 <= b.len() {
        let sz = u32_at(b, p) as usize;
        let mut q = p + 4;
        let (s, initial) = state(b, q);
        q += s;
        let (s, last) = state(b, q);
        q += s;
        let s = u32_at(b, q) as usize;
        let mut c = q + 12;
        let mut cycles = Vec::new();
        for _ in 0..4 {
            cycles.push(Cycle {
                actions: u32_at(b, c),
                fetch: (u32_at(b, c + 4), u32_at(b, c + 8)),
                write: (u32_at(b, c + 12), u64_at(b, c + 16), u32_at(b, c + 24)),
                read: (u32_at(b, c + 28), u64_at(b, c + 32), u32_at(b, c + 40)),
            });
            c += 44;
        }
        q += s;
        let mut opcodes = [0; 5];
        for (i, o) in opcodes.iter_mut().enumerate() {
            *o = u32_at(b, q + 8 + 4 * i);
        }
        out.push(Case {
            initial,
            last,
            cycles,
            opcodes,
        });
        p += sz;
        if sz == 0 {
            break;
        }
    }
    out
}

#[derive(Default)]
struct Mem {
    bytes: HashMap<u64, u8>,
    writes: Vec<(u64, u64, u32)>,
}

impl Mem {
    fn put(&mut self, a: u64, v: u64, n: u32) {
        for i in 0..u64::from(n) {
            self.bytes
                .insert(a.wrapping_add(i) & 0xFFFF_FFFF, (v >> (8 * i)) as u8);
        }
    }
}

impl GuestMemory for Mem {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        for (i, b) in buf.iter_mut().enumerate() {
            *b = self
                .bytes
                .get(&((addr + i as u64) & 0xFFFF_FFFF))
                .copied()
                .unwrap_or(0);
        }
        Ok(())
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let v = data
            .iter()
            .rev()
            .fold(0u64, |acc, b| (acc << 8) | u64::from(*b));
        self.writes.push((addr, v, data.len() as u32));
        self.put(addr, v, data.len() as u32);
        Ok(())
    }
}

struct Dev;

impl Devices for Dev {
    fn tick(&mut self, _cycles: u64) {}

    fn map(&self) -> &IoMap {
        static MAP: IoMap = IoMap::memory();
        &MAP
    }

    fn io_read(&mut self, m: &mut dyn GuestMemory, addr: u64, b: &mut [u8]) -> Result<(), Fault> {
        m.read(addr, b)
    }

    fn io_write(&mut self, m: &mut dyn GuestMemory, addr: u64, d: &[u8]) -> Result<(), Fault> {
        m.write(addr, d)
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

/// The SH-4 intrinsics as no-ops, recording each call.
#[derive(Default)]
struct Calls(Vec<(&'static str, Vec<u128>)>);

impl Intrinsics for Calls {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        if [PREF, CACHE, LDTLB, SLEEP].contains(&name) {
            self.0.push((name, args.to_vec()));
            Ok(0)
        } else {
            Err(Error::UnknownIntrinsic(name))
        }
    }
}

/// Whether a file's pattern is an FPU encoding: a `1111` word, or LDS/STS
/// (.L) of FPUL or FPSCR.
fn fpu(name: &str) -> bool {
    let p = &name[..16];
    p.starts_with("1111")
        || ((p.starts_with("0100") || p.starts_with("0000"))
            && ["0101", "0110"].contains(&&p[8..12])
            && ["0010", "0110", "1010"].contains(&&p[12..]))
}

fn load(st: &mut State, i: &Cpu) {
    let set = |st: &mut State, r: Reg, v: u32| st.regs[r.index()] = u128::from(v);
    for (n, v) in i.r.iter().enumerate() {
        set(st, regs::r(n as u16), *v);
    }
    for (n, v) in i.bank.iter().enumerate() {
        set(st, regs::bank(n as u16), *v);
    }
    let sr = i.sr;
    for (r, bit) in [
        (regs::T, 0),
        (regs::S, 1),
        (regs::Q, 8),
        (regs::M, 9),
        (regs::FD, 15),
        (regs::BL, 28),
        (regs::RB, 29),
        (regs::MD, 30),
    ] {
        set(st, r, (sr >> bit) & 1);
    }
    set(st, regs::IMASK, (sr >> 4) & 0xF);
    set(st, regs::GBR, i.gbr);
    set(st, regs::VBR, i.vbr);
    set(st, regs::SSR, i.ssr);
    set(st, regs::SPC, i.spc);
    set(st, regs::SGR, i.sgr);
    set(st, regs::DBR, i.dbr);
    set(st, regs::MACH, i.mach);
    set(st, regs::MACL, i.macl);
    set(st, regs::PR, i.pr);
}

fn sr_of(st: &State) -> u32 {
    let get = |r: Reg| st.regs[r.index()] as u32;
    get(regs::T)
        | (get(regs::S) << 1)
        | (get(regs::IMASK) << 4)
        | (get(regs::Q) << 8)
        | (get(regs::M) << 9)
        | (get(regs::FD) << 15)
        | (get(regs::BL) << 28)
        | (get(regs::RB) << 29)
        | (get(regs::MD) << 30)
}

fn compare(st: &State, pc: u32, f: &Cpu) -> Result<(), String> {
    let get = |r: Reg| st.regs[r.index()] as u32;
    for (n, want) in f.r.iter().enumerate() {
        let got = get(regs::r(n as u16));
        if got != *want {
            return Err(format!("R{n} {got:#x}, want {want:#x}"));
        }
    }
    for (n, want) in f.bank.iter().enumerate() {
        let got = get(regs::bank(n as u16));
        if got != *want {
            return Err(format!("R{n}_BANK {got:#x}, want {want:#x}"));
        }
    }
    let checks = [
        ("SR", sr_of(st), f.sr & SR_BITS),
        ("SSR", get(regs::SSR), f.ssr),
        ("SPC", get(regs::SPC), f.spc),
        ("SGR", get(regs::SGR), f.sgr),
        ("DBR", get(regs::DBR), f.dbr),
        ("GBR", get(regs::GBR), f.gbr),
        ("VBR", get(regs::VBR), f.vbr),
        ("MACH", get(regs::MACH), f.mach),
        ("MACL", get(regs::MACL), f.macl),
        ("PR", get(regs::PR), f.pr),
        ("PC", pc, f.pc),
    ];
    for (n, got, want) in checks {
        if got != want {
            return Err(format!("{n} {got:#x}, want {want:#x}"));
        }
    }
    Ok(())
}

fn opts() -> Options {
    let mut o = Options::new(IoMap::memory(), Variant::Sh4);
    o.endian = Some(Endian::Little);
    o
}

enum Outcome {
    Pass,
    Refused,
    Fail(String),
}

/// Runs one case as `tests/sst.rs` does.
fn run(c: &Case) -> Outcome {
    let mut mem = Mem::default();
    for y in c.cycles.iter().filter(|y| y.actions & 4 != 0) {
        mem.put(u64::from(y.fetch.0), u64::from(y.fetch.1), 2);
    }
    for y in c.cycles.iter().filter(|y| y.actions & 1 != 0) {
        let fetched = c.cycles.iter().any(|f| {
            f.actions & 4 != 0
                && u64::from(f.fetch.0) < u64::from(y.read.0) + u64::from(y.read.2)
                && u64::from(y.read.0) < u64::from(f.fetch.0) + 2
        });
        if fetched {
            return Outcome::Refused;
        }
        mem.put(u64::from(y.read.0), y.read.1, y.read.2);
    }
    for (i, o) in c.opcodes[..3].iter().enumerate() {
        let a = u64::from(c.initial.pc) + 2 * i as u64;
        if !mem.bytes.contains_key(&a) {
            mem.put(a, u64::from(*o), 2);
        }
    }
    let mut st = State::new(regs::SH4_DECLS.len());
    load(&mut st, &c.initial);
    let opts = opts();
    let mut pc = u64::from(c.initial.pc.wrapping_add(2));
    let mut done = 0;
    let mut calls = Calls::default();
    while done < 3 {
        let mut bytes = [0u8; 4];
        mem.read(pc, &mut bytes).ok();
        let Ok(l) = lift_bytes(&bytes, pc, &opts) else {
            return Outcome::Refused;
        };
        let o = match interp::run_verified(&l.block, &mut st, &mut mem, &mut calls, &mut Dev) {
            Ok(o) => o,
            Err(e) => return Outcome::Fail(format!("runs: {e}")),
        };
        done += l.len / 2;
        pc = o.next;
    }
    if let Err(e) = compare(&st, pc as u32, &c.last) {
        return Outcome::Fail(e);
    }
    let want: Vec<(u64, u64, u32)> = c
        .cycles
        .iter()
        .filter(|y| y.actions & 2 != 0)
        .map(|y| (u64::from(y.write.0), y.write.1, y.write.2))
        .collect();
    if mem.writes != want {
        return Outcome::Fail(format!("writes {:x?}, want {want:x?}", mem.writes));
    }
    Outcome::Pass
}

/// `TRAPA #i` alone against the manual: SSR the old SR, SPC the next
/// instruction, SGR R15, MD RB BL set (the banks swapped when RB was
/// clear), TRA `i << 2`, EXPEVT 0x160, and on to VBR + 0x100.
fn trapa(c: &Case) -> Result<(), String> {
    let i = &c.initial;
    let mut st = State::new(regs::SH4_DECLS.len());
    load(&mut st, i);
    let word = c.opcodes[1] as u16;
    let pc = i.pc.wrapping_add(2);
    let l = lift_bytes(&word.to_le_bytes(), u64::from(pc), &opts()).map_err(|e| e.to_string())?;
    let o = interp::run_verified(
        &l.block,
        &mut st,
        &mut Mem::default(),
        &mut Calls::default(),
        &mut Dev,
    )
    .map_err(|e| format!("runs: {e}"))?;
    let mut want = *i;
    let old = i.sr & SR_BITS;
    want.ssr = old;
    want.spc = pc.wrapping_add(2);
    want.sgr = i.r[15];
    want.sr = old | 0x7000_0000;
    if (old >> 29) & (old >> 30) & 1 == 0 {
        want.r[..8].copy_from_slice(&i.bank);
        want.bank.copy_from_slice(&i.r[..8]);
    }
    want.pc = i.vbr.wrapping_add(0x100);
    compare(&st, o.next as u32, &want)?;
    let get = |r: Reg| st.regs[r.index()] as u32;
    if get(regs::TRA) != u32::from(word & 0xFF) << 2 || get(regs::EXPEVT) != 0x160 {
        return Err(format!(
            "TRA {:#x} EXPEVT {:#x}",
            get(regs::TRA),
            get(regs::EXPEVT)
        ));
    }
    Ok(())
}

/// `SLEEP` alone: it calls [`SLEEP`] once, changes nothing else, and goes
/// on to the next instruction, where the interrupt that ends the sleep is
/// taken (SPC is the instruction after `SLEEP`, as the manual has it).
fn sleep(c: &Case) -> Result<(), String> {
    let i = &c.initial;
    let mut st = State::new(regs::SH4_DECLS.len());
    load(&mut st, i);
    let pc = i.pc.wrapping_add(2);
    let l =
        lift_bytes(&0x001Bu16.to_le_bytes(), u64::from(pc), &opts()).map_err(|e| e.to_string())?;
    let mut calls = Calls::default();
    let o = interp::run_verified(&l.block, &mut st, &mut Mem::default(), &mut calls, &mut Dev)
        .map_err(|e| format!("runs: {e}"))?;
    if calls.0 != [(SLEEP, Vec::new())] {
        return Err(format!("calls {:?}", calls.0));
    }
    let mut want = *i;
    want.sr &= SR_BITS;
    want.pc = pc.wrapping_add(2);
    compare(&st, o.next as u32, &want)
}

/// The oracle's `SLEEP`: it runs again and again (every later fetch is
/// the `SLEEP`'s own) and nothing else changes.
fn sleep_spins(c: &Case) -> bool {
    let (i, f) = (&c.initial, &c.last);
    let at = i.pc.wrapping_add(2);
    f.pc == at
        && f.r == i.r
        && f.sr == i.sr
        && c.cycles[1..]
            .iter()
            .all(|y| y.actions & 4 == 0 || y.fetch.0 == at)
}

/// The oracle's `TRAPA`: only the instructions around it change anything,
/// and execution goes straight on.
fn trapa_is_a_no_op(c: &Case) -> bool {
    let (i, f) = (&c.initial, &c.last);
    f.sr == i.sr
        && f.ssr == i.ssr
        && f.spc == i.spc
        && f.sgr == i.sgr
        && f.pc == i.pc.wrapping_add(8)
}

#[test]
fn single_step_tests_sh4_integer_and_system_encodings() {
    let Some(dir) = std::env::var_os("RELIFT_SH4_SST") else {
        eprintln!("RELIFT_SH4_SST is not set; skipped");
        return;
    };
    let mut files: Vec<_> = std::fs::read_dir(Path::new(&dir))
        .expect("RELIFT_SH4_SST is a directory")
        .filter_map(Result::ok)
        .map(|e| e.path())
        .filter(|p| p.to_string_lossy().ends_with(".json.bin"))
        .collect();
    files.sort();
    let mut per: BTreeMap<String, (usize, usize, usize)> = BTreeMap::new();
    let (mut pass, mut refused, mut fpu_files) = (0, 0, 0);
    let (mut trapa_quirk, mut sleep_quirk) = (0, 0);
    let mut failures = Vec::new();
    for path in &files {
        let name = path.file_name().unwrap().to_string_lossy().to_string();
        let b = std::fs::read(path).expect("reads");
        let cs = cases(&b);
        if fpu(&name) {
            for c in &cs {
                assert_eq!(
                    decode(c.opcodes[1] as u16, Variant::Sh4),
                    None,
                    "{name}: an FPU word decodes"
                );
            }
            fpu_files += 1;
            continue;
        }
        let e = per.entry(name.clone()).or_default();
        for (k, c) in cs.iter().enumerate() {
            let op = c.opcodes[1] as u16;
            assert!(decode(op, Variant::Sh4).is_some(), "{name}: {op:#06x}");
            if op == 0x001B {
                assert!(sleep_spins(c), "{name} #{k}: the oracle's SLEEP moves on");
                match sleep(c) {
                    Ok(()) => {
                        sleep_quirk += 1;
                        e.0 += 1;
                    }
                    Err(m) => {
                        e.2 += 1;
                        failures.push(format!("{name} #{k} ({op:#06x}): {m}"));
                    }
                }
                continue;
            }
            if op & 0xFF00 == 0xC300 {
                assert!(trapa_is_a_no_op(c), "{name} #{k}: the oracle's TRAPA traps");
                match trapa(c) {
                    Ok(()) => {
                        trapa_quirk += 1;
                        e.0 += 1;
                    }
                    Err(m) => {
                        e.2 += 1;
                        failures.push(format!("{name} #{k} ({op:#06x}): {m}"));
                    }
                }
                continue;
            }
            match run(c) {
                Outcome::Pass => {
                    pass += 1;
                    e.0 += 1;
                }
                Outcome::Refused => {
                    refused += 1;
                    e.1 += 1;
                }
                Outcome::Fail(m) => {
                    e.2 += 1;
                    failures.push(format!("{name} #{k} ({op:#06x}): {m}"));
                }
            }
        }
    }
    for (n, (p, r, f)) in &per {
        eprintln!("{}\t{p}\t{r}\t{f}", &n[..n.len() - 9]);
    }
    eprintln!(
        "{} integer and system files: {pass} cases pass, {trapa_quirk} TRAPA cases match the manual (the oracle's TRAPA does nothing), {sleep_quirk} SLEEP cases match the manual (the oracle's SLEEP spins on itself), {refused} refused, {} fail; {fpu_files} FPU files decode as illegal",
        per.len(),
        failures.len()
    );
    for f in failures.iter().take(40) {
        eprintln!("{f}");
    }
    assert!(failures.is_empty(), "{} cases differ", failures.len());
    assert!(pass > 0, "no case ran");
}
