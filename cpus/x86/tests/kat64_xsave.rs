//! Checks the XSAVE family in 64-bit mode (XSAVE, XSAVE64, XSAVEOPT,
//! XSAVEC, XSAVEC64, XRSTOR, XRSTOR64) against the known answers of this
//! machine's CPU in `tests/kat64-xsave/xsave.txt`, made by
//! `cpus/x86/gen/kat/runner64-xsave.c` (its header has the line format).
//! Each vector's instruction is lifted with RDI at a 64-byte aligned
//! 1024-byte area and EDX:EAX the requested-feature mask, and run in the
//! reference interpreter from the native run's state: a save must leave
//! the area as the CPU did, a restore the x87, SSE and AVX state.
//!
//! Every component XCR0 enables is out of its initial configuration in the
//! vectors, so the CPU's XINUSE is all ones there, which is what the model
//! takes it to be everywhere (`cpus/x86/gen/relift.sail`).

use relift_cpu_x86::lift::{EIP, LOAD_IF, STORE_IF, lift_bytes64};
use relift_cpu_x86::regs64 as regs;
use relift_ir::Flow;
use relift_ir::interp::{Error, FlatMemory, Intrinsics, State, run};

const AREA_BASE: u64 = 0x1000_0000;
const CODE: u64 = 0x2000_0000;

#[derive(Default)]
struct Traps {
    stores: Vec<(u64, u128, usize)>,
    mem: Vec<u8>,
}

impl Intrinsics for Traps {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        match name {
            EIP => Ok(0),
            LOAD_IF => {
                if args[0] & 1 == 0 {
                    return Ok(0);
                }
                let (a, n) = (args[1] as u64, args[2] as usize);
                let o = (a - AREA_BASE) as usize;
                let mut b = [0u8; 16];
                b[..n].copy_from_slice(&self.mem[o..o + n]);
                Ok(u128::from_le_bytes(b))
            }
            STORE_IF => {
                if args[0] & 1 == 1 {
                    self.stores
                        .push((args[1] as u64, args[2], args[3] as usize));
                }
                Ok(0)
            }
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

fn hex(s: &str) -> Vec<u8> {
    (0..s.len() / 2)
        .map(|i| u8::from_str_radix(&s[2 * i..2 * i + 2], 16).expect("hex"))
        .collect()
}

fn num(s: &str) -> u128 {
    u128::from_str_radix(s, 16).expect("hex number")
}

fn list(s: &str) -> Vec<u128> {
    s.split(',').map(num).collect()
}

/// Loads the seven state fields `f` (MXCSR, FCW, FSW, abridged FTW, ST in
/// stack order, XMM, YMMH) into `st`, every physical register's 80 bits
/// whatever its tag. Every register the abridged tag word marks valid holds
/// a finite nonzero value in the vectors, so its full tag is 00 (valid);
/// the others are 11 (empty).
fn load(st: &mut State, f: &[&str]) {
    st.regs[regs::MXCSR.index()] = num(f[0]);
    st.regs[regs::FCW.index()] = num(f[1]);
    let fsw = num(f[2]);
    st.regs[regs::FSW.index()] = fsw;
    let top = ((fsw >> 11) & 7) as u32;
    let ftw = num(f[3]) as u32;
    let mut full = 0u128;
    for p in 0..8 {
        if ftw >> p & 1 == 0 {
            full |= 3 << (2 * p);
        }
    }
    st.regs[regs::FTW.index()] = full;
    for (i, v) in list(f[4]).into_iter().enumerate() {
        st.regs[regs::st((top + i as u32) & 7).index()] = v;
    }
    for (k, v) in list(f[5]).into_iter().enumerate() {
        st.regs[regs::xmm(k as u32).index()] = v;
    }
    for (k, v) in list(f[6]).into_iter().enumerate() {
        st.regs[regs::ymmh(k as u32).index()] = v;
    }
}

/// The seven state fields of `st`, as the runner prints them.
fn fields(st: &State) -> Vec<String> {
    let get = |r: relift_ir::Reg| st.regs[r.index()];
    let fsw = get(regs::FSW);
    let top = ((fsw >> 11) & 7) as u32;
    let full = get(regs::FTW);
    let mut ftw = 0u128;
    for p in 0..8 {
        if (full >> (2 * p)) & 3 != 3 {
            ftw |= 1 << p;
        }
    }
    let stack: Vec<String> = (0..8)
        .map(|i| format!("{:020x}", get(regs::st((top + i) & 7))))
        .collect();
    let set = |f: &dyn Fn(u32) -> relift_ir::Reg| {
        (0..16)
            .map(|k| format!("{:032x}", get(f(k))))
            .collect::<Vec<_>>()
            .join(",")
    };
    vec![
        format!("{:x}", get(regs::MXCSR)),
        format!("{:x}", get(regs::FCW)),
        format!("{fsw:x}"),
        format!("{ftw:x}"),
        stack.join(","),
        set(&regs::xmm),
        set(&regs::ymmh),
    ]
}

/// Runs one vector line; the mismatch, if any.
fn check(line: &str) -> Result<(), String> {
    let (input, output) = line.split_once(" -> ").ok_or("no arrow")?;
    let i: Vec<&str> = input.split(' ').collect();
    let (kind, code, mask) = (i[0], hex(i[1]), num(i[2]));
    let lifted = std::panic::catch_unwind(|| lift_bytes64(&code, CODE))
        .map_err(|e| {
            let m = e
                .downcast_ref::<String>()
                .cloned()
                .or_else(|| e.downcast_ref::<&str>().map(|s| s.to_string()))
                .unwrap_or_default();
            format!("{}: the lifter panics: {m}", i[1])
        })?
        .map_err(|e| format!("{}: {e}", i[1]))?;
    let mut st = State::new(regs::regs().len());
    load(&mut st, &i[3..10]);
    st.regs[regs::gpr(7).index()] = u128::from(AREA_BASE);
    st.regs[regs::gpr(0).index()] = mask;
    st.regs[regs::gpr(2).index()] = 0;
    let bytes = if kind == "rstr" {
        hex(i[10])
    } else {
        let mut b = vec![0xAA; 1024];
        b[512..576].fill(0);
        b
    };
    let mut mem = FlatMemory {
        base: AREA_BASE,
        bytes,
    };
    let mut traps = Traps {
        mem: mem.bytes.clone(),
        ..Traps::default()
    };
    let out =
        run(&lifted.block, &mut st, &mut mem, &mut traps).map_err(|e| format!("{}: {e}", i[1]))?;
    if let Flow::Trap(c) = out.flow {
        return Err(format!("{}: trap {c}", i[1]));
    }
    for &(a, v, n) in &traps.stores {
        let o = (a - AREA_BASE) as usize;
        mem.bytes[o..o + n].copy_from_slice(&v.to_le_bytes()[..n]);
    }
    if kind == "save" {
        let want = hex(output);
        if mem.bytes != want {
            let at = (0..1024).find(|&k| mem.bytes[k] != want[k]).unwrap_or(0);
            return Err(format!(
                "{} mask {mask:x}: area differs first at byte {at}: {:02x} native {:02x}",
                i[1], mem.bytes[at], want[at]
            ));
        }
        return Ok(());
    }
    let want: Vec<&str> = output.split(' ').collect();
    let got = fields(&st);
    let names = ["mxcsr", "fcw", "fsw", "ftw", "st", "xmm", "ymmh"];
    for k in 0..7 {
        if got[k] != want[k] {
            return Err(format!(
                "{} mask {mask:x}: {} {} native {}",
                i[1], names[k], got[k], want[k]
            ));
        }
    }
    Ok(())
}

#[test]
fn the_xsave_family_matches_the_cpu_in_long_mode() {
    let text = include_str!("kat64-xsave/xsave.txt");
    let mut errs = Vec::new();
    let mut n = 0;
    for line in text.lines().filter(|l| !l.is_empty()) {
        n += 1;
        if let Err(e) = check(line) {
            errs.push(e);
        }
    }
    assert_eq!(n, 168, "vector count");
    assert!(
        errs.is_empty(),
        "{} of {n} differ:\n{}",
        errs.len(),
        errs[..errs.len().min(20)].join("\n")
    );
}
