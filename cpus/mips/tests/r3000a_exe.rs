//! A PS-EXE built from `ps1exe/t.c` (clang, mipsel, MIPS I; `build.sh`)
//! lifted block by block and run on the IR interpreter: a linked-list walk
//! (loads feeding the next instruction), a GTE SQR through COP2 moves and a
//! command, and stores to the I/O window the program reports through.

use relift_cpu_mips::r3000a::lift;
use relift_cpu_mips::r3000a::regs;
use relift_ir::interp::{self, Error, Fault, GuestMemory, Intrinsics, State};

const RAM: usize = 2 << 20;
const OUT: u64 = 0x1F80_1000;

struct Mem {
    ram: Vec<u8>,
    out: Vec<(u64, u32)>,
}

impl GuestMemory for Mem {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let a = addr as usize;
        match self.ram.get(a..a + buf.len()) {
            Some(s) => {
                buf.copy_from_slice(s);
                Ok(())
            }
            None => Err(Fault {
                addr,
                size: buf.len() as u32,
                write: false,
            }),
        }
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        if (OUT..OUT + 0x100).contains(&addr) {
            let mut w = [0u8; 4];
            w[..data.len()].copy_from_slice(data);
            self.out.push((addr, u32::from_le_bytes(w)));
            return Ok(());
        }
        let a = addr as usize;
        match self.ram.get_mut(a..a + data.len()) {
            Some(s) => {
                s.copy_from_slice(data);
                Ok(())
            }
            None => Err(Fault {
                addr,
                size: data.len() as u32,
                write: true,
            }),
        }
    }
}

struct None_;

impl Intrinsics for None_ {
    fn call(&mut self, name: &'static str, _a: &[u128]) -> Result<u128, Error> {
        match name {
            "ps1_gte_wait" | "ps1_gte_issue" | "ps1_fetch" => Ok(0),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

fn word(mem: &Mem, va: u32) -> u32 {
    let p = (va & 0x7FFF_FFFF) as usize;
    u32::from_le_bytes(mem.ram[p..p + 4].try_into().unwrap())
}

#[test]
fn a_clang_built_ps_exe_runs_lifted() {
    let exe = std::fs::read(concat!(env!("CARGO_MANIFEST_DIR"), "/tests/ps1exe/t.exe")).unwrap();
    assert_eq!(&exe[..8], b"PS-X EXE");
    let h = |o: usize| u32::from_le_bytes(exe[o..o + 4].try_into().unwrap());
    let (pc0, taddr, tsize, sp) = (h(0x10), h(0x18), h(0x1C) as usize, h(0x30));
    let mut mem = Mem {
        ram: vec![0; RAM],
        out: Vec::new(),
    };
    let base = (taddr & 0x7FFF_FFFF) as usize;
    mem.ram[base..base + tsize].copy_from_slice(&exe[0x800..0x800 + tsize]);

    let mut st = State::new(regs::regs().len());
    st.regs[regs::gpr(29).index()] = u128::from(sp);
    st.regs[regs::STATUS.index()] = 0x4000_0000;
    let (mut pc, mut pending, mut blocks, mut seen) = (pc0, None::<u8>, 0u32, Vec::new());
    loop {
        let w = word(&mem, pc);
        let slot = word(&mem, pc + 4);
        let l = match pending {
            Some(r) => lift::lift_pending(pc, w, slot, r),
            None => lift::lift(pc, w, slot),
        }
        .unwrap_or_else(|e| panic!("{pc:#x}: {e}"));
        l.block.verify().expect("verifies");
        let out = interp::run(&l.block, &mut st, &mut mem, &mut None_).expect("runs");
        pending = l.pending_out;
        blocks += 1;
        if !seen.contains(&pc) {
            seen.push(pc);
        }
        let next = out.next as u32;
        if next == pc || blocks > 20_000 {
            break;
        }
        pc = next;
    }
    assert!(blocks < 20_000, "the program ended in its idle loop");
    let got: Vec<u32> = mem.out.iter().map(|x| x.1).collect();
    assert_eq!(
        got,
        [5 + 7 + 11, 900, 0xC0FFEE],
        "list sum, GTE SQR MAC1 of 30, marker"
    );
    assert!(seen.len() > 20, "{} distinct blocks", seen.len());
}
