//! The R5900 frontend of the PlayStation 2 guest.
//!
//! Lifting is `relift-cpu-mips`'s r5900 profile, reshaped for the runtime's
//! EE layer (`runtime/guests/ps2`):
//!
//! - a load or store is an I/O access whose class the address map
//!   ([`io_map`]) gives: main RAM (32 MiB at physical 0) and the scratchpad
//!   (16 KiB, which the lifter maps right after RAM) are plain memory, and
//!   anything else (the EE's registers, VU memory, the GS) goes to the
//!   machine (`rl_ee_io_read`, `rl_ee_io_write`);
//! - `JAL` and `JALR` with a link register are calls, which open a host
//!   frame (`rl_r5900_call`), and `JR $ra` is a return;
//! - a guard runs its exception in the runtime (`rl_ee_exception`): a
//!   system call is the kernel's (high-level, no BIOS);
//! - the COP0, TLB, cache and VU0 intrinsics are the runtime's.
//!
//! The EE has no load delay, so no instruction is lifted twice.

use relift_cpu_mips::r5900::decode::Encoding;
use relift_cpu_mips::r5900::lift::{self, EXC_GUARD, LiftError, rt};
use relift_cpu_mips::r5900::regs;
use relift_guest::{Frontend, Home, IntrinsicSig, LiftFailure, ReturnLink};
use relift_ir::{
    AddrClass, Block, CryptoOp, Flow, FpOp, Inst, IoMap, IoRange, Op, Reg, RegFile, Width,
};

/// The end of plain memory: RAM, then the scratchpad.
pub const PLAIN_END: u64 = rt::SPR_PHYS + rt::SPR_SIZE;

/// The intrinsic of a call's host frame: the return address.
pub const CALL: &str = "ps2.call";

/// The address map: RAM and the scratchpad are memory, everything else the
/// machine's.
#[must_use]
pub fn io_map() -> IoMap {
    IoMap {
        ranges: vec![IoRange {
            first: 0,
            last: PLAIN_END - 1,
            read: AddrClass::Memory,
            write: AddrClass::Memory,
        }],
        default: AddrClass::Device,
    }
}

/// The context field of slot `r` (`RL_R5900_SLOTS` in
/// `relift/r5900/abi.h`).
#[must_use]
pub fn field(r: Reg) -> String {
    const NAMED: [&str; 10] = [
        "hi",
        "lo",
        "hi1",
        "lo1",
        "sa",
        "cp0_status",
        "cp0_cause",
        "cp0_epc",
        "cp0_bad_vaddr",
        "cp0_error_epc",
    ];
    const VU: [&str; 10] = [
        "vu_acc",
        "vu_status",
        "vu_mac",
        "vu_clip",
        "vu_r",
        "vu_i",
        "vu_q",
        "vu_vi24",
        "vu_cmsar0",
        "vu_cmsar1",
    ];
    match r.index() {
        i @ 0..=31 => format!("r[{i}]"),
        i @ 32..=41 => NAMED[i - 32].into(),
        i @ 42..=73 => format!("f[{}]", i - 42),
        74 => "facc".into(),
        75 => "fcr31".into(),
        i @ 76..=107 => format!("vf[{}]", i - 76),
        i @ 108..=123 => format!("vi[{}]", i - 108),
        i @ 124..=133 => VU[i - 124].into(),
        _ => "?".into(),
    }
}

/// The frontend.
#[derive(Clone, Copy, Debug, Default)]
pub struct Ee;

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

const INTRINSICS: &[IntrinsicSig] = &[
    IntrinsicSig {
        name: CALL,
        args: 1,
        result: false,
    },
    IntrinsicSig {
        name: "r5900_cp0_sync",
        args: 1,
        result: false,
    },
    IntrinsicSig {
        name: "r5900_tlb",
        args: 2,
        result: false,
    },
    IntrinsicSig {
        name: "r5900_cache",
        args: 3,
        result: false,
    },
    IntrinsicSig {
        name: "r5900_cop0_read",
        args: 2,
        result: true,
    },
    IntrinsicSig {
        name: "r5900_cop0_write",
        args: 4,
        result: false,
    },
    IntrinsicSig {
        name: "r5900_cpcond0",
        args: 0,
        result: true,
    },
    IntrinsicSig {
        name: "r5900_vu_ctrl",
        args: 1,
        result: true,
    },
    IntrinsicSig {
        name: "r5900_vu_set_ctrl",
        args: 3,
        result: false,
    },
    IntrinsicSig {
        name: "r5900_vu_callms",
        args: 2,
        result: false,
    },
];

impl Ee {
    /// Lifts the instruction `word` at `pc`, with `slot` the word after it.
    ///
    /// # Errors
    ///
    /// The instruction does not lift.
    pub fn lift_at(&self, pc: u64, word: u32, slot: u32) -> Result<Block, LiftFailure> {
        let l = lift::lift(pc as u32, word, slot).map_err(|e| failure(word, &e))?;
        let mut b = l.block;
        let link = match l.encs[0] {
            Encoding::Jal => true,
            Encoding::Jalr => (word >> 11) & 31 != 0,
            _ => false,
        };
        if link {
            let ret = pc + 8;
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
        }
        Ok(b)
    }
}

impl Frontend for Ee {
    fn granule(&self) -> u64 {
        4
    }

    fn regs(&self) -> RegFile {
        regs::regs()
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
        &["relift/r5900/abi.h", "relift/ps2/run.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        Home::Field(format!("c->{}", field(reg)))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (CALL, [ret]) => format!("rl_r5900_call(c, (uint64_t)({ret}))"),
            ("r5900_cp0_sync", [r]) => format!("rl_ee_cp0_sync(c, (uint32_t)({r}))"),
            ("r5900_tlb", [op, r]) => format!("rl_ee_tlb(c, (uint32_t)({op}), (uint32_t)({r}))"),
            ("r5900_cache", [op, va, r]) => {
                format!("rl_ee_cache(c, (uint32_t)({op}), (uint32_t)({va}), (uint32_t)({r}))")
            }
            ("r5900_cop0_read", [rd, low]) => {
                format!("rl_ee_cop0_read(c, (uint32_t)({rd}), (uint32_t)({low}))")
            }
            ("r5900_cop0_write", [rd, low, v, r]) => format!(
                "rl_ee_cop0_write(c, (uint32_t)({rd}), (uint32_t)({low}), (uint32_t)({v}), (uint32_t)({r}))"
            ),
            ("r5900_cpcond0", []) => "rl_ee_cpcond0(c)".into(),
            ("r5900_vu_ctrl", [n]) => format!("rl_ee_vu_ctrl(c, (uint32_t)({n}))"),
            ("r5900_vu_set_ctrl", [n, v, r]) => {
                format!("rl_ee_vu_set_ctrl(c, (uint32_t)({n}), (uint32_t)({v}), (uint32_t)({r}))")
            }
            ("r5900_vu_callms", [at, r]) => {
                format!("rl_ee_vu_callms(c, (uint32_t)({at}), (uint32_t)({r}))")
            }
            _ => return None,
        })
    }

    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        INTRINSICS
    }

    fn trap(&self, code: u32) -> String {
        format!("rl_ee_trap(c, mem, {code:#x}u)")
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
        ("rl_ee_io_read", "rl_ee_io_write")
    }

    fn return_link(&self) -> Option<ReturnLink> {
        Some(ReturnLink {
            elsewhere: "rl_ee_elsewhere",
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
            format!(
                "rl_ee_exception(c, mem, {code:#x}u, UINT64_C({pc:#x}), {:#x}u)",
                insn as u32
            )
        })
    }
}
