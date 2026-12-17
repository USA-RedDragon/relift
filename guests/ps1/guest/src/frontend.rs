//! The R3000A frontend of the PlayStation guest.
//!
//! Lifting is `relift-cpu-mips`'s r3000a profile, reshaped for the runtime's
//! PS1 layer (`runtime/guests/ps1/run`):
//!
//! - a load or store is an I/O access whose class the address map
//!   ([`io_map`]) gives: the first 2 MiB of physical memory is plain RAM,
//!   anything else goes to the machine (`rl_ps1_io_read`,
//!   `rl_ps1_io_write`);
//! - every instruction ticks its cycles and every block ends in a sync
//!   point, where the runtime takes interrupts;
//! - `JAL` and `JALR` with a link register are calls, which open a host
//!   frame (`rl_r3000a_call`); a return whose target is not the call's
//!   return address (a `jr` whose delay slot loads, so it returns to a twin)
//!   continues through the runtime (`rl_ps1_elsewhere`);
//! - a guard runs its exception in the runtime (`rl_ps1_exception`);
//! - an address in the twins' space is a twin ([`relift_cpu_mips::r3000a::lift::Twins`]):
//!   the instruction that follows a load of one register, with that load
//!   still in flight.

use relift_cpu_mips::r3000a::decode::Encoding;
use relift_cpu_mips::r3000a::lift::{self, EXC_GUARD, LiftError, Twins};
use relift_cpu_mips::r3000a::regs;
use relift_guest::{Frontend, Home, LiftFailure, ReturnLink};
use relift_ir::{
    AddrClass, Block, CryptoOp, Flow, FpOp, Inst, IoMap, IoRange, Op, Reg, RegFile, Width,
};

/// The end of RAM: physical addresses below it are plain memory.
pub const RAM_END: u64 = 0x20_0000;

/// The intrinsic of a call's host frame: the return address.
pub const CALL: &str = "ps1.call";

/// The intrinsic of a `jr ra`: the call's host frame is over.
pub const RET: &str = "ps1.ret";

/// The address map: RAM is memory, everything else the machine's.
#[must_use]
pub fn io_map() -> IoMap {
    IoMap {
        ranges: vec![IoRange {
            first: 0,
            last: RAM_END - 1,
            read: AddrClass::Memory,
            write: AddrClass::Memory,
        }],
        default: AddrClass::Device,
    }
}

/// The context field of slot `r` (`RL_R3000A_SLOTS` in `relift/r3000a/abi.h`).
#[must_use]
pub fn field(r: Reg) -> String {
    const NAMED: [&str; 14] = [
        "hi",
        "lo",
        "cp0_bad_vaddr",
        "cp0_status",
        "cp0_cause",
        "cp0_epc",
        "load_reg",
        "load_val",
        "bpc",
        "bda",
        "jumpdest",
        "dcic",
        "bdam",
        "bpcm",
    ];
    match r.index() {
        i @ 0..=31 => format!("r[{i}]"),
        i @ 32..=45 => NAMED[i - 32].into(),
        i @ 46..=77 => format!("gd[{}]", i - 46),
        i @ 78..=109 => format!("gc[{}]", i - 78),
        _ => "?".into(),
    }
}

/// The frontend, for a program with `twins`.
#[derive(Clone, Debug, Default)]
pub struct Ps1 {
    /// Where the program's twins are.
    pub twins: Twins,
}

fn failure(word: u32, e: &LiftError) -> LiftFailure {
    LiftFailure {
        insn: u64::from(word),
        message: e.to_string(),
    }
}

fn le32(bytes: &[u8], at: usize) -> u32 {
    bytes
        .get(at..at + 4)
        .map_or(0, |w| u32::from_le_bytes([w[0], w[1], w[2], w[3]]))
}

/// The trap code of a `syscall` instruction (the kernel handles it in place).
pub const SYSCALL_TRAP: u32 = 8;

impl Ps1 {
    /// Lifts the instruction `word` at `pc` (an address of the code or of a
    /// twin), with `slot` the word after it.
    ///
    /// # Errors
    ///
    /// The instruction does not lift.
    pub fn lift_at(&self, pc: u64, word: u32, slot: u32) -> Result<Block, LiftFailure> {
        let l =
            lift::lift_twin(&self.twins, pc as u32, word, slot).map_err(|e| failure(word, &e))?;
        let mut b = l.block;
        if matches!(l.encs[0], Encoding::Syscall) {
            // The kernel's syscall handler is the runtime's (kernel.c): the
            // call runs it in place and the program goes on at the next word.
            // Values are numbered by position, so the guard becomes a no-op in place.
            for i in &mut b.insts {
                if matches!(i.op, Op::Guard(..)) {
                    i.op = Op::Sync;
                }
            }
            b.exit.flow = Flow::Trap(SYSCALL_TRAP);
        }
        let (real, _) = self.twins.resolve(pc as u32);
        let link = match l.encs[0] {
            Encoding::Jal => true,
            Encoding::Jalr => (word >> 11) & 31 != 0,
            _ => false,
        };
        if link {
            let ret = u64::from(real) + 8;
            b.exit.flow = Flow::Call { ret };
            b.insts.push(Inst {
                op: Op::Const(relift_ir::Konst::new(u128::from(ret))),
                width: Some(Width::W64),
            });
            let v = relift_ir::Value((b.insts.len() - 1) as u32);
            b.insts.push(Inst {
                op: Op::intrinsic(CALL, vec![v]),
                width: None,
            });
        } else if matches!(l.encs[0], Encoding::Jr) && (word >> 21) & 31 == 31 {
            b.exit.flow = Flow::Return;
            b.insts.push(Inst {
                op: Op::intrinsic(RET, vec![]),
                width: None,
            });
        }
        b.insts.push(Inst {
            op: Op::Sync,
            width: None,
        });
        Ok(b)
    }
}

impl Frontend for Ps1 {
    fn granule(&self) -> u64 {
        4
    }

    fn regs(&self) -> RegFile {
        regs::regs()
    }

    fn analysis_address(&self, addr: u64, base: u64) -> u64 {
        // A load of RAM is reduced to its physical address; the module is at KSEG0.
        if addr < 0x2000_0000 && base >= 0x8000_0000 {
            addr | (base & !0x1FFF_FFFF)
        } else {
            addr
        }
    }

    fn fallthrough_sources(&self, next: u64) -> Vec<u64> {
        let (real, _) = self.twins.resolve(next as u32);
        let Some(prev) = real.checked_sub(4).filter(|p| *p >= self.twins.lo) else {
            return Vec::new();
        };
        let mut v = vec![u64::from(prev)];
        v.extend(
            self.twins
                .regs
                .iter()
                .filter_map(|&r| self.twins.pc(prev, r))
                .map(u64::from),
        );
        v
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::gpr(29))
    }

    fn link_register(&self) -> Option<Reg> {
        Some(regs::gpr(31))
    }

    fn preserved(&self) -> Vec<Reg> {
        (16..=23).chain([28, 29, 30]).map(regs::gpr).collect()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        self.lift_at(pc, le32(bytes, 0), le32(bytes, 4))
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/r3000a/abi.h", "relift/ps1/run.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        Home::Field(format!("c->{}", field(reg)))
    }

    fn analysis_intrinsic(&self, name: &'static str, args: &[u128]) -> Option<u128> {
        // Only these timing effects are invisible to a symbolic table run.
        matches!(
            (name, args),
            ("ps1_fetch" | "ps1_gte_issue", [_]) | ("ps1_gte_wait", [])
        )
        .then_some(0)
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        match (name, args) {
            (RET, []) => Some("rl_r3000a_pop(c)".to_string()),
            ("ps1_fetch", [pc]) => Some(format!("rl_ps1_cpu_fetch(c, (uint32_t)({pc}))")),
            ("ps1_gte_wait", []) => Some("rl_ps1_gte_wait(c)".to_string()),
            ("ps1_gte_issue", [n]) => Some(format!("rl_ps1_gte_issue(c, (uint32_t)({n}))")),
            (CALL, [ret]) => Some(format!("rl_r3000a_call(c, (uint64_t)({ret}))")),
            _ => None,
        }
    }

    fn trap(&self, code: u32) -> String {
        format!("rl_ps1_trap(c, mem, {code:#x}u)")
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        format!(
            "rl_undefined(c, mem, UINT64_C({pc:#x}), {:#x}u)",
            insn as u32
        )
    }

    fn monitor(&self) -> &'static str {
        "0"
    }

    fn fp(
        &self,
        _op: FpOp,
        _from: Width,
        _to: Width,
        _args: &[String],
        _reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        None
    }

    fn crypto(&self, _op: CryptoOp, _arg: &str) -> Option<String> {
        None
    }

    fn clock(&self) -> Option<&'static str> {
        Some("c->time")
    }

    fn io_calls(&self) -> (&'static str, &'static str) {
        ("rl_ps1_io_read", "rl_ps1_io_write")
    }

    fn return_link(&self) -> Option<ReturnLink> {
        Some(ReturnLink {
            elsewhere: "rl_ps1_elsewhere",
            host_deep: None,
        })
    }

    fn fp_state(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn guard_state(&self, _code: u32) -> Option<Reg> {
        None
    }

    fn guard_slow(&self, code: u32, pc: u64, insn: u64) -> Option<String> {
        (code & EXC_GUARD != 0).then(|| {
            // The guard runs before the normal timing prefix. Charge the
            // instruction(s) that fetched before this exception here instead.
            let (real, _) = self.twins.resolve(pc as u32);
            let slot_fetch = if code & lift::IN_DELAY != 0 {
                format!("rl_ps1_cpu_fetch(c, {:#x}u), ", real.wrapping_add(4))
            } else {
                String::new()
            };
            format!(
                "(rl_ps1_cpu_fetch(c, {real:#x}u), {slot_fetch}rl_ps1_exception(c, mem, {code:#x}u, UINT64_C({pc:#x}), {:#x}u))",
                insn as u32
            )
        })
    }
}
