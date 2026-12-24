//! The SH-2 lifter against SingleStepTests sh4 (MIT): the integer encodings
//! the SH-2 shares with the SH-4, whose results the two CPUs agree on. Each
//! case runs a NOP, the instruction, and the instructions after it (the
//! delay slot and the branch target's first one) from the case's memory;
//! the lifted blocks run on the `relift-ir` interpreter from the
//! instruction on, three instructions in all, and R0 to R15, the SR bits
//! the SH-2 has, GBR, VBR, MACH, MACL, PR, the final PC and the writes are
//! compared with the case's final state. Cycles are not: the SH-4's differ.
//!
//! The cases are little-endian (the suite comes from a Dreamcast core), so
//! the blocks are lifted with [`Options::endian`] little. Left out are the
//! encodings whose SH-4 behaviour differs from the SH-2's: exception
//! processing (`TRAPA`, `RTE`), `SLEEP`, and the whole-SR moves (the SH-4's
//! SR has more bits, and a register bank).
//!
//! The cases are not in the repository: set `RELIFT_SH_SST` to a directory
//! holding the suite's `*_sz0_pr0.json.bin` files.

use std::collections::HashMap;
use std::path::Path;

use relift_cpu_sh::{Options, Variant, decode, encodings, lift_bytes, regs};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, NoIntrinsics, State};
use relift_ir::{Endian, IoMap};

/// The SH-2 encodings left out (see the module doc).
const SKIP: &[&str] = &[
    "TRAPA", "RTE", "SLEEP", "LDC_SR", "LDCL_SR", "STC_SR", "STCL_SR", "MACW", "MACL",
];

struct Cpu {
    r: [u32; 16],
    pc: u32,
    gbr: u32,
    sr: u32,
    vbr: u32,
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
    (
        sz,
        Cpu {
            r,
            pc: v(56),
            gbr: v(57),
            sr: v(58),
            vbr: v(61),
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

/// The case's memory: the words fetched and the data read, little-endian,
/// and the writes made.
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

/// The fixed bits of a file name's pattern (`0110nnnnmmmm0000`).
fn pattern(name: &str) -> Option<(u16, u16)> {
    let p = name.get(..16)?;
    let (mut mask, mut value) = (0u16, 0u16);
    for (i, ch) in p.chars().enumerate() {
        let bit = 1u16 << (15 - i);
        match ch {
            '0' => mask |= bit,
            '1' => {
                mask |= bit;
                value |= bit;
            }
            _ => {}
        }
    }
    Some((mask, value))
}

/// The SH-2 mnemonic whose row holds every word of the pattern.
fn sh2_row(mask: u16, value: u16) -> Option<&'static str> {
    encodings(Variant::Sh2)
        .find(|(_, _, m, v)| m & mask == *m && value & m == *v)
        .map(|(_, n, _, _)| n)
}

/// Runs one case; `Err` names the first difference, `Ok(false)` a case
/// left out: the lifter refuses it (a jump to an odd address), or its data
/// read overlaps a word it fetches with another value (a PC-relative
/// operand at the next instruction), which no memory can give.
fn run(c: &Case) -> Result<bool, String> {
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
            return Ok(false);
        }
        mem.put(u64::from(y.read.0), y.read.1, y.read.2);
    }
    for (i, o) in c.opcodes[..3].iter().enumerate() {
        let a = u64::from(c.initial.pc) + 2 * i as u64;
        if !mem.bytes.contains_key(&a) {
            mem.put(a, u64::from(*o), 2);
        }
    }
    let mut st = State::new(regs::DECLS.len());
    let i = &c.initial;
    for n in 0..16 {
        st.regs[n] = u128::from(i.r[n]);
    }
    let set = |st: &mut State, r: relift_ir::Reg, v: u32| st.regs[r.index()] = u128::from(v);
    set(&mut st, regs::T, i.sr & 1);
    set(&mut st, regs::S, (i.sr >> 1) & 1);
    set(&mut st, regs::IMASK, (i.sr >> 4) & 0xF);
    set(&mut st, regs::Q, (i.sr >> 8) & 1);
    set(&mut st, regs::M, (i.sr >> 9) & 1);
    set(&mut st, regs::GBR, i.gbr);
    set(&mut st, regs::VBR, i.vbr);
    set(&mut st, regs::MACH, i.mach);
    set(&mut st, regs::MACL, i.macl);
    set(&mut st, regs::PR, i.pr);
    let mut opts = Options::new(IoMap::memory(), Variant::Sh2);
    opts.endian = Some(Endian::Little);
    let mut pc = u64::from(i.pc.wrapping_add(2));
    let mut done = 0;
    while done < 3 {
        let mut bytes = [0u8; 4];
        mem.read(pc, &mut bytes).ok();
        let Ok(l) = lift_bytes(&bytes, pc, &opts) else {
            return Ok(false);
        };
        let o = interp::run_verified(&l.block, &mut st, &mut mem, &mut NoIntrinsics, &mut Dev)
            .map_err(|e| format!("runs: {e}"))?;
        done += l.len / 2;
        pc = o.next;
    }
    let f = &c.last;
    let get = |r: relift_ir::Reg| st.regs[r.index()] as u32;
    for n in 0..16 {
        if get(regs::r(n as u16)) != f.r[n] {
            return Err(format!(
                "R{n} {:#x}, want {:#x}",
                get(regs::r(n as u16)),
                f.r[n]
            ));
        }
    }
    let sr = get(regs::T)
        | (get(regs::S) << 1)
        | (get(regs::IMASK) << 4)
        | (get(regs::Q) << 8)
        | (get(regs::M) << 9);
    let checks = [
        ("SR", sr, f.sr & 0x3F3),
        ("GBR", get(regs::GBR), f.gbr),
        ("VBR", get(regs::VBR), f.vbr),
        ("MACH", get(regs::MACH), f.mach),
        ("MACL", get(regs::MACL), f.macl),
        ("PR", get(regs::PR), f.pr),
        ("PC", pc as u32, f.pc),
    ];
    for (n, got, want) in checks {
        if got != want {
            return Err(format!("{n} {got:#x}, want {want:#x}"));
        }
    }
    let want: Vec<(u64, u64, u32)> = c
        .cycles
        .iter()
        .filter(|y| y.actions & 2 != 0)
        .map(|y| (u64::from(y.write.0), y.write.1, y.write.2))
        .collect();
    if mem.writes != want {
        return Err(format!("writes {:x?}, want {want:x?}", mem.writes));
    }
    Ok(true)
}

#[test]
fn single_step_tests_sh4_shared_integer_encodings() {
    let Some(dir) = std::env::var_os("RELIFT_SH_SST") else {
        eprintln!("RELIFT_SH_SST is not set; skipped");
        return;
    };
    let mut files: Vec<_> = std::fs::read_dir(Path::new(&dir))
        .expect("RELIFT_SH_SST is a directory")
        .filter_map(Result::ok)
        .map(|e| e.path())
        .filter(|p| p.to_string_lossy().ends_with("_sz0_pr0.json.bin"))
        .collect();
    files.sort();
    let (mut pass, mut refused, mut skipped_files) = (0, 0, 0);
    let mut failures = Vec::new();
    let mut checked = Vec::new();
    for path in &files {
        let name = path.file_name().unwrap().to_string_lossy().to_string();
        let Some((mask, value)) = pattern(&name) else {
            continue;
        };
        let Some(m) = sh2_row(mask, value).filter(|m| !SKIP.contains(m)) else {
            skipped_files += 1;
            continue;
        };
        checked.push(m);
        let b = std::fs::read(path).expect("reads");
        for (k, c) in cases(&b).iter().enumerate() {
            assert!(decode(c.opcodes[1] as u16, Variant::Sh2).is_some());
            match run(c) {
                Ok(true) => pass += 1,
                Ok(false) => refused += 1,
                Err(e) => failures.push(format!("{name} #{k} ({:#06x}): {e}", c.opcodes[1])),
            }
        }
    }
    checked.sort_unstable();
    checked.dedup();
    eprintln!(
        "{} files ({} SH-2 encodings), {skipped_files} skipped; {pass} cases pass, {refused} refused, {} fail",
        files.len() - skipped_files,
        checked.len(),
        failures.len()
    );
    for f in failures.iter().take(30) {
        eprintln!("{f}");
    }
    assert!(failures.is_empty(), "{} cases differ", failures.len());
    assert!(pass > 0, "no case ran");
}
