//! Lifts and runs one instruction per input line on the IR interpreter,
//! for checking the templates against a reference model.
//!
//! Input lines are hex words separated by spaces: the Thumb bit, the
//! instruction (a Thumb BL pair as the first halfword in the low half and
//! the second in the high half), 1 for a BL pair, the instruction address,
//! the scratch base, the pool base, the register-file slots in
//! `regs::regs_for(profile)` order (51, or 85 on ARMv6K with the VFP
//! registers and FPSCR), then the 64 scratch bytes and the 192 pool bytes
//! as one hex string each. Scratch is read-write, the pool read-only, and
//! any other access faults.
//!
//! Output lines: `ok NEXT SLOT... SCRATCH` (hex, the condition-failed exit
//! included as an instruction with no effect), or `err WHY`. An optional
//! last field `excl=ADDR,SIZE` (hex) starts with the exclusive monitor
//! marking that access (ARMv6K LDREX and STREX); without it the monitor is
//! clear. The argument
//! `--v5te` lifts with the ARMv5TE tables instead of the ARMv4T ones, and
//! `--v6k` with the ARMv6K ones, for the FPSCR vector mode of the input
//! state (FPEXC reads as 0x40000000, enabled). `--v7` lifts with the ARMv7
//! ones: a Thumb instruction is the first halfword in the low half and the
//! second in the high half, and the third field is an IT instruction (0 for
//! none) that runs at the address before it and sets its IT state.
//! `--xscale` lifts with the XScale ones (74 slots: the ARMv4T ones, wR0
//! to wR15, wCon, wCSSF, wCASF and wCGR0 to wCGR3).

use std::cell::RefCell;
use std::io::{BufRead, Write};

use relift_cpu_arm32::decode::Profile;
use relift_cpu_arm32::lift::{self, COND_FAIL, VecMode, t32};
use relift_cpu_arm32::regs;
use relift_ir::interp::{self, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{Flow, simplify};

struct Mem {
    scratch: (u64, Vec<u8>),
    pool: (u64, Vec<u8>),
    excl: Option<(u64, u128)>,
}

/// The memory as the bus and the exclusive-monitor intrinsics see it.
struct Shared<'a>(&'a RefCell<Mem>);

impl Mem {
    fn find(&mut self, addr: u64, n: usize, write: bool) -> Result<&mut [u8], Fault> {
        let fault = Fault {
            addr,
            size: n as u32,
            write,
        };
        let regions: [(&mut (u64, Vec<u8>), bool); 2] =
            [(&mut self.scratch, true), (&mut self.pool, false)];
        for (r, writable) in regions {
            if write && !writable {
                continue;
            }
            let off = match addr.checked_sub(r.0) {
                Some(o) => o as usize,
                None => continue,
            };
            if off + n <= r.1.len() {
                return Ok(&mut r.1[off..off + n]);
            }
        }
        Err(fault)
    }
}

impl GuestMemory for Shared<'_> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let mut m = self.0.borrow_mut();
        let s = m.find(addr, buf.len(), false)?;
        buf.copy_from_slice(s);
        Ok(())
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut m = self.0.borrow_mut();
        let s = m.find(addr, data.len(), true)?;
        s.copy_from_slice(data);
        Ok(())
    }
}

impl Intrinsics for Shared<'_> {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        let fault = |e: Fault| Error::Fault(e);
        let mut m = self.0.borrow_mut();
        match name {
            "arm.excl_load" => {
                let (addr, size) = (args[0] as u64, args[1] as usize);
                let mut buf = [0u8; 8];
                buf[..size].copy_from_slice(m.find(addr, size, false).map_err(fault)?);
                m.excl = Some((addr, args[1]));
                Ok(u128::from(u64::from_le_bytes(buf)))
            }
            "arm.excl_store" => {
                let (addr, size) = (args[0] as u64, args[1] as usize);
                let pass = m.excl == Some((addr, args[1]));
                m.excl = None;
                if !pass {
                    return Ok(1);
                }
                let bytes = (args[2] as u64).to_le_bytes();
                m.find(addr, size, true)
                    .map_err(fault)?
                    .copy_from_slice(&bytes[..size]);
                Ok(0)
            }
            "arm.clrex" => {
                if args[0] != 0 {
                    m.excl = None;
                }
                Ok(0)
            }
            "arm.yield" | "arm.wfe" | "arm.wfi" | "arm.sev" | "arm.fpexc_write" => Ok(0),
            "arm.fpexc_read" => Ok(0x4000_0000),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

fn bytes(hex: &str) -> Result<Vec<u8>, String> {
    (0..hex.len() / 2)
        .map(|i| u8::from_str_radix(&hex[2 * i..2 * i + 2], 16).map_err(|e| e.to_string()))
        .collect()
}

fn word(t: &str) -> Result<u32, String> {
    u32::from_str_radix(t, 16).map_err(|e| format!("{t}: {e}"))
}

/// Runs the Thumb instruction at `pc` once in IT state `it` (ARMv7); gives
/// the next PC and the next IT state.
fn step_thumb(
    word: u32,
    pc: u32,
    it: u8,
    st: &mut State,
    mem: &RefCell<Mem>,
) -> Result<(u32, u8), String> {
    let ctrl = st.regs[regs::FPSCR_CTRL.index()] as u32;
    let vec = VecMode::of(ctrl).ok_or("reserved FPSCR.STRIDE")?;
    let l = t32::lift_thumb(word, pc, Profile::V7, vec, it).map_err(|e| e.to_string())?;
    let block = simplify(&l.lifted.block);
    let out = interp::run(&block, st, &mut Shared(mem), &mut Shared(mem))
        .map_err(|e| format!("{}: {e}", l.lifted.enc.name()))?;
    let next = match out.flow {
        Flow::Trap(COND_FAIL) => pc.wrapping_add(l.len),
        Flow::Trap(c) => return Err(format!("{}: trap {c:#x}", l.lifted.enc.name())),
        _ => out.next as u32,
    };
    Ok((next, l.it_next))
}

/// Runs the instruction at `pc` once; gives the next PC.
fn step(
    p: Profile,
    word: u32,
    pc: u32,
    thumb: bool,
    st: &mut State,
    mem: &RefCell<Mem>,
) -> Result<u32, String> {
    let vec = if match p {
        Profile::V6k | Profile::V7 => true,
        Profile::V4t | Profile::V5te | Profile::V3 | Profile::Xscale => false,
    } {
        let ctrl = st.regs[regs::FPSCR_CTRL.index()] as u32;
        VecMode::of(ctrl).ok_or("reserved FPSCR.STRIDE")?
    } else {
        VecMode::SCALAR
    };
    let l = lift::lift_vec(word, pc, thumb, p, vec).map_err(|e| e.to_string())?;
    let block = simplify(&l.block);
    let out = interp::run(&block, st, &mut Shared(mem), &mut Shared(mem))
        .map_err(|e| format!("{}: {e}", l.enc.name()))?;
    Ok(match out.flow {
        Flow::Trap(COND_FAIL) => pc.wrapping_add(if thumb { 2 } else { 4 }),
        Flow::Trap(c) => return Err(format!("{}: trap {c:#x}", l.enc.name())),
        _ => out.next as u32,
    })
}

fn line(p: Profile, l: &str) -> Result<String, String> {
    let t: Vec<&str> = l.split_whitespace().collect();
    let slots = regs::regs_for(p).len();
    let excl = match t.get(8 + slots).map(|f| f.strip_prefix("excl=")) {
        None => None,
        Some(Some(f)) => {
            let (a, s) = f.split_once(',').ok_or("excl=ADDR,SIZE")?;
            Some((u64::from(word(a)?), u128::from(word(s)?)))
        }
        Some(None) => return Err(format!("unknown field {}", t[8 + slots])),
    };
    if t.len() != 6 + slots + 2 + usize::from(excl.is_some()) {
        return Err(format!("{} fields, expected {}", t.len(), 8 + slots));
    }
    let thumb = word(t[0])? != 0;
    let insn = word(t[1])?;
    let pair = word(t[2])? != 0;
    let pc = word(t[3])?;
    let mem = RefCell::new(Mem {
        scratch: (u64::from(word(t[4])?), bytes(t[6 + slots])?),
        pool: (u64::from(word(t[5])?), bytes(t[7 + slots])?),
        excl,
    });
    let mut st = State::new(slots);
    for (i, v) in t[6..6 + slots].iter().enumerate() {
        st.regs[i] = u128::from(u64::from_str_radix(v, 16).map_err(|e| format!("{v}: {e}"))?);
    }
    let next = if p == Profile::V7 && thumb {
        let it_insn = word(t[2])?;
        let it = if it_insn != 0 {
            step_thumb(it_insn, pc.wrapping_sub(2), 0, &mut st, &mem)?.1
        } else {
            0
        };
        step_thumb(insn, pc, it, &mut st, &mem)?.0
    } else if pair {
        step(p, insn & 0xffff, pc, true, &mut st, &mem)?;
        step(p, insn >> 16, pc.wrapping_add(2), true, &mut st, &mem)?
    } else {
        step(p, insn, pc, thumb, &mut st, &mem)?
    };
    let mut out = format!("ok {next:x}");
    for v in &st.regs {
        out.push_str(&format!(" {v:x}"));
    }
    out.push(' ');
    for b in &mem.borrow().scratch.1 {
        out.push_str(&format!("{b:02x}"));
    }
    Ok(out)
}

fn main() {
    let p = if std::env::args().any(|a| a == "--xscale") {
        Profile::Xscale
    } else if std::env::args().any(|a| a == "--v7") {
        Profile::V7
    } else if std::env::args().any(|a| a == "--v6k") {
        Profile::V6k
    } else if std::env::args().any(|a| a == "--v5te") {
        Profile::V5te
    } else {
        Profile::V4t
    };
    let stdin = std::io::stdin();
    let mut out = std::io::BufWriter::new(std::io::stdout());
    for l in stdin.lock().lines() {
        let l = l.expect("reads stdin");
        let r = match line(p, &l) {
            Ok(s) => s,
            Err(e) => format!("err {e}"),
        };
        writeln!(out, "{r}").expect("writes stdout");
    }
}
