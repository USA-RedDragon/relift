//! The SH-4 lifter against SingleStepTests sh4 (MIT), every file: each
//! case's NOP, the instruction, and the instructions after it run as in
//! `tests/sst.rs` (three instructions from the one under test, on the
//! `relift-ir` interpreter), and R0 to R15, the other bank's R0 to R7, SR
//! whole (MD, RB, BL, FD, M, Q, the mask, S and T), SSR, SPC, SGR, DBR, GBR,
//! VBR, MACH, MACL, PR, FPSCR, FPUL, both floating-point banks, the final
//! PC and the writes are compared with the case's final state. Each block
//! is lifted for the FPSCR in force when it runs (`Options::fpscr`), as the
//! runtime picks the block lifted for the mode in force.
//!
//! The suite's FP1 is the current floating-point bank (FR0 to FR15) and
//! FP0 the other (XF0 to XF15), swapped as FPSCR.FR changes, as the
//! lifter's banks are. Floating-point registers compare as the suite's
//! README asks of its generator's FPU: equal bits, both NaN, or within 4
//! units in the last place (the suite's FSCA, FSRRA, FIPR and FTRV are the
//! Dreamcast core's approximations, not the console's); the count of cases
//! that needed more than equal bits is reported per file. `FSCA`, `FIPR`
//! and `FTRV` results outside that are accepted within an absolute bound
//! ([`approx_scale`]) and counted apart again ("approx"). The suite's
//! interpreter ignores SR.FD: a case with FD set is checked against the
//! manual's FPU disabled exception and then run with FD cleared, counted
//! apart; and its LDS to FPSCR keeps bits 31 to 22, which the manual
//! reserves (they read as 0), so FPSCR compares in bits 21 to 0 and the
//! cases whose final FPSCR has others are counted apart too. Its single
//! `FTRC` of a NaN or of 2^31 or more differs from the manual's
//! saturation; those cases are checked against the manual and counted
//! apart. Its cases have every RM and DN value, but its core rounds to
//! nearest whatever RM says and keeps denormals with DN set, so the RM = 01
//! and DN = 1 cases match only within the tolerance (the counts per mode
//! show it); `tests/fpu_modes.rs` checks those modes exactly.
//!
//! The suite comes from a Dreamcast core's interpreter, whose `TRAPA` does
//! nothing: those cases are checked against the manual's exception entry
//! instead, from the case's initial state, and counted apart; so are the
//! `SLEEP` cases, where the oracle runs the `SLEEP` again and again while
//! the lifter calls the per-CPU layer once and goes on. The cache and TLB
//! intrinsics and `SLEEP` do nothing here.
//!
//! The cases are not in the repository: set `RELIFT_SH4_SST` to a directory
//! holding the suite's `*.json.bin` files.

use std::collections::{BTreeMap, HashMap};
use std::path::Path;

use relift_cpu_sh::{
    CACHE, FPU_DISABLED, LDTLB, Options, PREF, SLEEP, Variant, decode, lift_bytes, regs,
};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{Endian, Flow, IoMap, Reg};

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
    fp: [[u32; 16]; 2],
    fpscr: u32,
    fpul: u32,
}

/// The FPSCR bits the manual defines.
const FPSCR_BITS: u32 = 0x003F_FFFF;

#[derive(Clone)]
struct Cycle {
    actions: u32,
    fetch: (u32, u32),
    write: (u32, u64, u32),
    read: (u32, u64, u32),
}

#[derive(Clone)]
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
    let mut fp = [[0; 16]; 2];
    for (k, f) in fp.iter_mut().enumerate() {
        for (i, x) in f.iter_mut().enumerate() {
            *x = v(24 + 16 * k + i);
        }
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
            fp,
            fpscr: v(67),
            fpul: v(68),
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
/// (.L) of FPUL or FPSCR; these follow SR.FD.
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
    set(st, regs::FPSCR, i.fpscr);
    set(st, regs::FPUL, i.fpul);
    for n in 0..16 {
        set(st, regs::fr(n as u16), i.fp[1][n]);
        set(st, regs::xf(n as u16), i.fp[0][n]);
    }
}

/// The suite's float comparison (its README): equal bits, both NaN, or
/// within 4 units in the last place.
fn near(got: u32, want: u32) -> bool {
    let nan = |x: u32| x & 0x7FFF_FFFF > 0x7F80_0000;
    got == want || (nan(got) && nan(want)) || got.wrapping_sub(want).wrapping_add(4) <= 8
}

/// How a case's floating-point registers matched.
#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Debug)]
enum Match {
    Exact,
    Near,
    Approx,
}

/// The error bound of an approximating instruction's result (`FSCA`,
/// `FIPR`, `FTRV`), for the cases outside the suite's 4 units: 2^-21 times
/// the largest magnitude it works with (1 for `FSCA`, the largest product
/// for `FIPR` and `FTRV`). Both results of 2^127 or more (or infinite)
/// also match: an overflowing sum, which the suite's core clamps its own
/// way.
fn approx_scale(c: &Case) -> Option<f64> {
    let op = c.opcodes[1];
    let i = &c.initial;
    let f = |x: u32| f64::from(f32::from_bits(x)).abs();
    if op & 0xF1FF == 0xF0FD {
        return Some(1.0);
    }
    let (pairs, ok): (Vec<(u32, u32)>, bool) = if op & 0xF3FF == 0xF1FD {
        let n = ((op >> 8) & 12) as usize;
        let p = (0..16).map(|k| (i.fp[0][k], i.fp[1][n + k / 4])).collect();
        (p, true)
    } else if op & 0xF0FF == 0xF0ED {
        let n = ((op >> 8) & 12) as usize;
        let m = ((op >> 6) & 12) as usize;
        let p = (0..4).map(|k| (i.fp[1][n + k], i.fp[1][m + k])).collect();
        (p, true)
    } else {
        (Vec::new(), false)
    };
    ok.then(|| pairs.iter().map(|(a, b)| f(*a) * f(*b)).fold(0.0, f64::max))
}

fn approx(got: u32, want: u32, scale: f64) -> bool {
    let huge = |x: u32| (x >> 23) & 0xFF >= 0xFE;
    let v = |x: u32| f64::from(f32::from_bits(x));
    (huge(got) && huge(want)) || (v(got) - v(want)).abs() <= scale * f64::powi(2.0, -21)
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

fn compare(st: &State, pc: u32, f: &Cpu, scale: Option<f64>) -> Result<Match, String> {
    let get = |r: Reg| st.regs[r.index()] as u32;
    let mut m = Match::Exact;
    for n in 0..16u16 {
        for (r, k, name) in [(regs::fr(n), 1, "FR"), (regs::xf(n), 0, "XF")] {
            let (got, want) = (get(r), f.fp[k][usize::from(n)]);
            if got != want {
                if near(got, want) {
                    m = m.max(Match::Near);
                } else if scale.is_some_and(|s| approx(got, want, s)) {
                    m = Match::Approx;
                } else {
                    return Err(format!("{name}{n} {got:#x}, want {want:#x}"));
                }
            }
        }
    }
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
        ("FPSCR", get(regs::FPSCR), f.fpscr & FPSCR_BITS),
        ("FPUL", get(regs::FPUL), f.fpul),
        ("PC", pc, f.pc),
    ];
    for (n, got, want) in checks {
        if got != want {
            return Err(format!("{n} {got:#x}, want {want:#x}"));
        }
    }
    Ok(m)
}

fn opts() -> Options {
    let mut o = Options::new(IoMap::memory(), Variant::Sh4);
    o.endian = Some(Endian::Little);
    o
}

/// The options for a block run with `st`: lifted for its FPSCR.
fn opts_for(st: &State) -> Options {
    let mut o = opts();
    o.fpscr = st.regs[regs::FPSCR.index()] as u32;
    o
}

enum Outcome {
    Pass(Match),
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
    let mut pc = u64::from(c.initial.pc.wrapping_add(2));
    let mut done = 0;
    let mut calls = Calls::default();
    while done < 3 {
        let mut bytes = [0u8; 4];
        mem.read(pc, &mut bytes).ok();
        let Ok(l) = lift_bytes(&bytes, pc, &opts_for(&st)) else {
            return Outcome::Refused;
        };
        let o = match interp::run_verified(&l.block, &mut st, &mut mem, &mut calls, &mut Dev) {
            Ok(o) => o,
            Err(e) => return Outcome::Fail(format!("runs: {e}")),
        };
        if let Flow::Trap(code) = o.flow {
            return Outcome::Fail(format!("left for slow path {code:#x} at {pc:#x}"));
        }
        done += l.len / 2;
        pc = o.next;
    }
    let m = match compare(&st, pc as u32, &c.last, approx_scale(c)) {
        Ok(m) => m,
        Err(e) => return Outcome::Fail(e),
    };
    let want: Vec<(u64, u64, u32)> = c
        .cycles
        .iter()
        .filter(|y| y.actions & 2 != 0)
        .map(|y| (u64::from(y.write.0), y.write.1, y.write.2))
        .collect();
    if mem.writes != want {
        return Outcome::Fail(format!("writes {:x?}, want {want:x?}", mem.writes));
    }
    Outcome::Pass(m)
}

/// The FPU instruction of a case alone with SR.FD set, against the manual:
/// its block leaves for the FPU disabled exception (code 0x800) before any
/// effect, so the state is the initial one.
fn fpu_disabled(c: &Case) -> Result<(), String> {
    let i = &c.initial;
    let mut st = State::new(regs::SH4_DECLS.len());
    load(&mut st, i);
    st.regs[regs::FD.index()] = 1;
    let before = st.regs.clone();
    let word = c.opcodes[1] as u16;
    let pc = i.pc.wrapping_add(2);
    let mut bytes = word.to_le_bytes().to_vec();
    bytes.extend((c.opcodes[2] as u16).to_le_bytes());
    let l = lift_bytes(&bytes, u64::from(pc), &opts_for(&st)).map_err(|e| e.to_string())?;
    let mut mem = Mem::default();
    let o = interp::run_verified(&l.block, &mut st, &mut mem, &mut Calls::default(), &mut Dev)
        .map_err(|e| format!("runs: {e}"))?;
    if o.flow != Flow::Trap(FPU_DISABLED) || o.next != u64::from(pc) {
        return Err(format!("flow {:?} next {:#x}", o.flow, o.next));
    }
    if st.regs != before || !mem.writes.is_empty() {
        return Err("state changed before the trap".into());
    }
    Ok(())
}

/// A single-precision `FTRC` of a NaN or of a value at or above 2^31: the
/// oracle's result and the manual's. The oracle converts the NaN to 0 and
/// clamps to 2147483520.0 (0x7FFFFF80), the largest single below 2^31; the
/// manual gives 0x80000000 for a NaN and 0x7FFFFFFF above the range.
fn ftrc_out_of_range(c: &Case) -> Option<(u32, u32)> {
    let op = c.opcodes[1];
    if op & 0xF0FF != 0xF03D || c.initial.fpscr & (1 << 19) != 0 {
        return None;
    }
    let x = c.initial.fp[1][((op >> 8) & 15) as usize];
    if x & 0x7FFF_FFFF > 0x7F80_0000 {
        Some((0, 0x8000_0000))
    } else if x >> 31 == 0 && x >= 0x4F00_0000 {
        Some((0x7FFF_FF80, 0x7FFF_FFFF))
    } else {
        None
    }
}

/// A case's mode: its file's SZ and PR, and FPSCR's DN and RM.
fn mode(name: &str, fpscr: u32) -> String {
    format!(
        "{} dn{} rm{}",
        &name[name.len() - 17..name.len() - 9],
        (fpscr >> 18) & 1,
        fpscr & 3
    )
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
    compare(&st, o.next as u32, &want, None)?;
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
    compare(&st, o.next as u32, &want, None).map(|_| ())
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

/// Counts of one file or mode: exact passes, passes within the float
/// tolerance, refused, failed, and cases with SR.FD set.
#[derive(Default)]
struct Count {
    exact: usize,
    near: usize,
    approx: usize,
    refused: usize,
    fail: usize,
    fd: usize,
}

#[test]
fn single_step_tests_sh4() {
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
    let mut per: BTreeMap<String, Count> = BTreeMap::new();
    let mut modes: BTreeMap<String, Count> = BTreeMap::new();
    let (mut pass, mut refused, mut fpu_cases) = (0, 0, 0);
    let (mut trapa_quirk, mut sleep_quirk, mut fd_quirk, mut reserved) = (0, 0, 0, 0);
    let mut ftrc_quirk = 0;
    let mut failures = Vec::new();
    for path in &files {
        let name = path.file_name().unwrap().to_string_lossy().to_string();
        let b = std::fs::read(path).expect("reads");
        let cs = cases(&b);
        let is_fpu = fpu(&name);
        let mut e = Count::default();
        for (k, c) in cs.iter().enumerate() {
            let op = c.opcodes[1] as u16;
            assert!(decode(op, Variant::Sh4).is_some(), "{name}: {op:#06x}");
            if op == 0x001B {
                assert!(sleep_spins(c), "{name} #{k}: the oracle's SLEEP moves on");
                match sleep(c) {
                    Ok(()) => {
                        sleep_quirk += 1;
                        e.exact += 1;
                    }
                    Err(m) => {
                        e.fail += 1;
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
                        e.exact += 1;
                    }
                    Err(m) => {
                        e.fail += 1;
                        failures.push(format!("{name} #{k} ({op:#06x}): {m}"));
                    }
                }
                continue;
            }
            let mut c2;
            let mut c3;
            let mut case = c;
            let md = is_fpu.then(|| mode(&name, c.initial.fpscr));
            if is_fpu {
                fpu_cases += 1;
                if c.initial.sr & (1 << 15) != 0 {
                    e.fd += 1;
                    if let Err(m) = fpu_disabled(c) {
                        e.fail += 1;
                        failures.push(format!("{name} #{k} ({op:#06x}) FD: {m}"));
                        continue;
                    }
                    fd_quirk += 1;
                    c2 = c.clone();
                    c2.initial.sr &= !(1 << 15);
                    c2.last.sr &= !(1 << 15);
                    case = &c2;
                }
            }
            if let Some((oracle, manual)) = ftrc_out_of_range(case) {
                assert_eq!(c.last.fpul, oracle, "{name} #{k}: the oracle's FTRC");
                c3 = case.clone();
                c3.last.fpul = manual;
                case = &c3;
                ftrc_quirk += 1;
            }
            if c.last.fpscr & !FPSCR_BITS != 0 {
                reserved += 1;
            }
            let mut m = Count::default();
            match run(case) {
                Outcome::Pass(Match::Exact) => {
                    pass += 1;
                    e.exact += 1;
                    m.exact += 1;
                }
                Outcome::Pass(Match::Near) => {
                    pass += 1;
                    e.near += 1;
                    m.near += 1;
                }
                Outcome::Pass(Match::Approx) => {
                    pass += 1;
                    e.approx += 1;
                    m.approx += 1;
                }
                Outcome::Refused => {
                    refused += 1;
                    e.refused += 1;
                    m.refused += 1;
                }
                Outcome::Fail(f) => {
                    e.fail += 1;
                    m.fail += 1;
                    failures.push(format!("{name} #{k} ({op:#06x}): {f}"));
                }
            }
            if let Some(md) = md {
                let t = modes.entry(md).or_default();
                t.exact += m.exact;
                t.near += m.near;
                t.approx += m.approx;
                t.refused += m.refused;
                t.fail += m.fail;
            }
        }
        per.insert(name, e);
    }
    eprintln!("file\texact\tnear\tapprox\trefused\tfail\tfd");
    for (n, c) in &per {
        eprintln!(
            "{}\t{}\t{}\t{}\t{}\t{}\t{}",
            &n[..n.len() - 9],
            c.exact,
            c.near,
            c.approx,
            c.refused,
            c.fail,
            c.fd
        );
    }
    eprintln!("mode\texact\tnear\tapprox\trefused\tfail");
    for (n, c) in &modes {
        eprintln!(
            "{n}\t{}\t{}\t{}\t{}\t{}",
            c.exact, c.near, c.approx, c.refused, c.fail
        );
    }
    eprintln!(
        "{} files: {pass} cases pass ({fpu_cases} FPU cases), {trapa_quirk} TRAPA cases match the manual (the oracle's TRAPA does nothing), {sleep_quirk} SLEEP cases match the manual (the oracle's SLEEP spins on itself), {fd_quirk} FPU cases with SR.FD set take the FPU disabled exception (the oracle ignores FD; run again with FD clear), {reserved} cases where the oracle's FPSCR keeps reserved bits 31 to 22, {ftrc_quirk} single FTRC cases of a NaN or a value of 2^31 or more checked against the manual (0x80000000, 0x7FFFFFFF; the oracle gives 0 and 0x7FFFFF80), {refused} refused, {} fail",
        per.len(),
        failures.len()
    );
    let mut shown: BTreeMap<&str, usize> = BTreeMap::new();
    for f in &failures {
        let n = shown.entry(f.split(' ').next().unwrap_or("")).or_default();
        *n += 1;
        if *n <= 8 {
            eprintln!("{f}");
        }
    }
    assert!(failures.is_empty(), "{} cases differ", failures.len());
    assert!(pass > 0, "no case ran");
}
