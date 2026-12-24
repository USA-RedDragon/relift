//! The Allegrex frontend of the PlayStation Portable guest.
//!
//! Lifting is `relift-cpu-mips`'s allegrex profile, reshaped for the
//! runtime's PSP layer (`runtime/guests/psp`):
//!
//! - an address translates to its low 29 bits (the profile's fixed map, so
//!   the kernel and uncached mirrors land on the same bytes), and a load or
//!   store is plain memory for the scratchpad, VRAM and main RAM
//!   ([`io_map`]) and the machine's (`rl_psp_io_read`, `rl_psp_io_write`)
//!   for anything else;
//! - `JAL` and `JALR` with a link register are calls, which open a host
//!   frame (`rl_allegrex_call`), and `JR $ra` is a return;
//! - an import stub is an HLE call: its first word is a trap whose code is
//!   the stub's index in the module's import table, which the runtime's
//!   dispatcher (`rl_psp_hle`) serves by the stable identifier resolved
//!   when the module was lifted, and its second word is the stub's return;
//! - SYSCALL, CACHE, the COP0 synchronization and the system registers are
//!   the runtime's intrinsics;
//! - every instruction charges the clock (`c->time`) and a jump back ends in
//!   a sync point (`rl_psp_sync`), where the kernel turns the instructions a
//!   thread ran into virtual time and lets a thread whose wait timed out run.
//!
//! The Allegrex has no load delay, so no instruction is lifted twice.

use std::collections::BTreeMap;

use relift_cpu_mips::allegrex::decode::Encoding;
use relift_cpu_mips::allegrex::lift::{self, EXC_GUARD, LiftError};
use relift_cpu_mips::allegrex::regs;
use relift_guest::{Frontend, Home, IntrinsicSig, LiftFailure, ReturnLink};
use relift_ir::{
    AddrClass, Block, CryptoOp, Exit, Flow, FpOp, Inst, IoMap, IoRange, Next, Op, Reg, RegFile,
    Width,
};

/// The scratchpad's physical address.
pub const SCRATCHPAD: u64 = 0x0001_0000;
/// The scratchpad's size.
pub const SCRATCHPAD_SIZE: u64 = 0x4000;
/// VRAM's physical address.
pub const VRAM: u64 = 0x0400_0000;
/// VRAM's size.
pub const VRAM_SIZE: u64 = 0x20_0000;
/// Main RAM's physical address.
pub const RAM: u64 = 0x0800_0000;
/// Main RAM's size.
pub const RAM_SIZE: u64 = 0x0200_0000;

/// The intrinsic of a call's host frame: the return address.
pub const CALL: &str = "psp.call";

/// The address map: the scratchpad, VRAM and main RAM are memory,
/// everything else the machine's.
#[must_use]
pub fn io_map() -> IoMap {
    let mem = |first: u64, size: u64| IoRange {
        first,
        last: first + size - 1,
        read: AddrClass::Memory,
        write: AddrClass::Memory,
    };
    IoMap {
        ranges: vec![
            mem(SCRATCHPAD, SCRATCHPAD_SIZE),
            mem(VRAM, VRAM_SIZE),
            mem(RAM, RAM_SIZE),
        ],
        default: AddrClass::Device,
    }
}

/// The context field of slot `r` (`RL_ALLEGREX_SLOTS` in
/// `relift/allegrex/abi.h`).
#[must_use]
pub fn field(r: Reg) -> String {
    const NAMED: [&str; 8] = [
        "hi",
        "lo",
        "cp0_bad_vaddr",
        "cp0_status",
        "cp0_cause",
        "cp0_epc",
        "ll_bit",
        "ll_addr",
    ];
    match r.index() {
        i @ 0..=31 => format!("r[{i}]"),
        i @ 32..=39 => NAMED[i - 32].into(),
        i @ 40..=71 => format!("f[{}]", i - 40),
        72 => "fcr31".into(),
        i @ 73..=200 => format!("v[{}]", i - 73),
        201 => "vpfx_s".into(),
        202 => "vpfx_t".into(),
        203 => "vpfx_d".into(),
        204 => "vfpu_cc".into(),
        i @ 205..=212 => format!("vfpu_rcx[{}]", i - 205),
        _ => "?".into(),
    }
}

/// One import stub as the frontend lifts it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Stub {
    /// The library.
    pub library: String,
    /// The NID.
    pub nid: u32,
    /// The runtime's identifier of the function (`RL_PSP_HLE_*`).
    pub id: &'static str,
}

/// The frontend, with the import stubs of the module it lifts.
#[derive(Clone, Debug, Default)]
pub struct Allegrex {
    /// The import stubs by address, with their index in `table`.
    pub stubs: BTreeMap<u64, u32>,
    /// The module's import table, in index order.
    pub table: Vec<Stub>,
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

const INTRINSICS: &[IntrinsicSig] = &[
    IntrinsicSig {
        name: CALL,
        args: 1,
        result: false,
    },
    IntrinsicSig {
        name: "allegrex_syscall",
        args: 2,
        result: false,
    },
    IntrinsicSig {
        name: "allegrex_cache",
        args: 3,
        result: false,
    },
    IntrinsicSig {
        name: "allegrex_cp0_sync",
        args: 1,
        result: false,
    },
    IntrinsicSig {
        name: "allegrex_sys_read",
        args: 2,
        result: true,
    },
    IntrinsicSig {
        name: "allegrex_sys_write",
        args: 4,
        result: false,
    },
];

fn bare(pc: u64, len: u32, next: Next, flow: Flow) -> Block {
    Block {
        regs: regs::regs(),
        addr_width: Width::W32,
        pc,
        len,
        insts: Vec::new(),
        exit: Exit { next, flow },
        bank: None,
    }
}

impl Allegrex {
    /// The block of an import stub's first word: the HLE call of import
    /// `index`, resuming at the stub's return.
    fn stub_call(pc: u64, index: u32) -> Block {
        bare(pc, 4, Next::Const(pc + 4), Flow::Trap(index))
    }

    /// The block of an import stub's second word: the return to `$ra`.
    fn stub_return(pc: u64) -> Block {
        let mut b = bare(pc, 4, Next::Const(0), Flow::Return);
        b.insts.push(Inst {
            op: Op::Get(regs::gpr(31)),
            width: Some(Width::W32),
        });
        b.exit.next = Next::Dynamic(relift_ir::Value(0));
        b
    }

    /// Lifts the instruction `word` at `pc`, with `slot` the word after it.
    ///
    /// # Errors
    ///
    /// The instruction does not lift.
    pub fn lift_at(&self, pc: u64, word: u32, slot: u32) -> Result<Block, LiftFailure> {
        if let Some(&i) = self.stubs.get(&pc) {
            return Ok(Allegrex::stub_call(pc, i));
        }
        if pc >= 4 && self.stubs.contains_key(&(pc - 4)) {
            return Ok(Allegrex::stub_return(pc));
        }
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
        if loops_back(&b, pc) {
            b.insts.push(Inst {
                op: Op::Sync,
                width: None,
            });
        }
        Ok(b)
    }
}

fn c_string(s: &str) -> String {
    let mut out = String::from("\"");
    for ch in s.chars() {
        match ch {
            '"' | '\\' => {
                out.push('\\');
                out.push(ch);
            }
            ' '..='~' => out.push(ch),
            _ => out.push('?'),
        }
    }
    out.push('"');
    out
}

/// Whether `b`, the block at `pc`, is a jump that may go back to `pc` or
/// before it: the jump back of a loop, which ends in a sync point so a
/// loop that never calls the kernel still lets virtual time pass.
fn loops_back(b: &Block, pc: u64) -> bool {
    matches!(b.exit.flow, Flow::Jump)
        && match b.exit.next {
            Next::Const(t) => t <= pc,
            Next::Select {
                taken, not_taken, ..
            } => taken <= pc || not_taken <= pc,
            Next::Dynamic(_) => false,
        }
}

impl Frontend for Allegrex {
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
        &["relift/allegrex/abi.h", "relift/psp/run.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        Home::Field(format!("c->{}", field(reg)))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (CALL, [ret]) => format!("rl_allegrex_call(c, (uint64_t)({ret}))"),
            ("allegrex_syscall", [code, r]) => {
                format!("rl_psp_syscall(c, (uint32_t)({code}), (uint32_t)({r}))")
            }
            ("allegrex_cache", [op, va, r]) => {
                format!("rl_psp_cache(c, (uint32_t)({op}), (uint32_t)({va}), (uint32_t)({r}))")
            }
            ("allegrex_cp0_sync", [r]) => format!("rl_psp_cp0_sync(c, (uint32_t)({r}))"),
            ("allegrex_sys_read", [s, rd]) => {
                format!("rl_psp_sys_read(c, (uint32_t)({s}), (uint32_t)({rd}))")
            }
            ("allegrex_sys_write", [s, rd, v, r]) => format!(
                "rl_psp_sys_write(c, (uint32_t)({s}), (uint32_t)({rd}), (uint32_t)({v}), (uint32_t)({r}))"
            ),
            _ => return None,
        })
    }

    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        INTRINSICS
    }

    fn trap(&self, code: u32) -> String {
        match self.table.get(code as usize) {
            Some(s) => format!(
                "rl_psp_hle(c, mem, {}, {:#010x}u, {})",
                s.id,
                s.nid,
                c_string(&s.library)
            ),
            None => format!("rl_psp_trap(c, mem, {code:#x}u)"),
        }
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

    fn sync_call(&self, _b: &Block, next: &str) -> Option<String> {
        Some(format!("rl_psp_sync(c, mem, {next})"))
    }

    fn io_calls(&self) -> (&'static str, &'static str) {
        ("rl_psp_io_read", "rl_psp_io_write")
    }

    fn return_link(&self) -> Option<ReturnLink> {
        Some(ReturnLink {
            elsewhere: "rl_psp_elsewhere",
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
                "rl_psp_exception(c, mem, {code:#x}u, UINT64_C({pc:#x}), {:#x}u)",
                insn as u32
            )
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn with_stub(at: u64) -> Allegrex {
        Allegrex {
            stubs: BTreeMap::from([(at, 0)]),
            table: vec![Stub {
                library: "IoFileMgrForUser".into(),
                nid: 0x42EC_03AC,
                id: "RL_PSP_HLE_IO_WRITE",
            }],
        }
    }

    #[test]
    fn a_stub_is_an_hle_trap_then_a_return() {
        let fe = with_stub(0x0880_4100);
        let call = fe.lift_at(0x0880_4100, 0x03E0_0008, 0).expect("lifts");
        assert_eq!(call.exit.flow, Flow::Trap(0));
        assert_eq!(call.exit.next, Next::Const(0x0880_4104));
        let ret = fe.lift_at(0x0880_4104, 0, 0).expect("lifts");
        assert_eq!(ret.exit.flow, Flow::Return);
        assert!(ret.verify().is_ok());
        assert_eq!(
            fe.trap(0),
            "rl_psp_hle(c, mem, RL_PSP_HLE_IO_WRITE, 0x42ec03acu, \"IoFileMgrForUser\")"
        );
    }

    #[test]
    fn a_branch_back_ends_in_a_sync_point_and_one_forward_does_not() {
        let fe = Allegrex::default();
        let back = fe.lift_at(0x0880_4010, 0x1000_FFFC, 0).expect("lifts");
        assert!(matches!(back.insts.last().map(|i| &i.op), Some(Op::Sync)));
        let fwd = fe.lift_at(0x0880_4010, 0x1000_0004, 0).expect("lifts");
        assert!(!matches!(fwd.insts.last().map(|i| &i.op), Some(Op::Sync)));
        assert_eq!(
            fe.sync_call(&back, "UINT64_C(0x8804000)").as_deref(),
            Some("rl_psp_sync(c, mem, UINT64_C(0x8804000))")
        );
    }

    #[test]
    fn jal_is_a_call_and_jr_ra_a_return() {
        let fe = Allegrex::default();
        let jal = fe.lift_at(0x0880_4000, 0x0C20_1010, 0).expect("lifts");
        assert_eq!(jal.exit.flow, Flow::Call { ret: 0x0880_4008 });
        let jr = fe.lift_at(0x0880_4000, 0x03E0_0008, 0).expect("lifts");
        assert_eq!(jr.exit.flow, Flow::Return);
    }

    #[test]
    fn ram_vram_and_the_scratchpad_are_memory() {
        let m = io_map();
        for a in [SCRATCHPAD, VRAM + VRAM_SIZE - 1, RAM, RAM + RAM_SIZE - 1] {
            assert!(
                m.ranges.iter().any(|r| r.first <= a && a <= r.last),
                "{a:#x}"
            );
        }
        assert!(
            !m.ranges
                .iter()
                .any(|r| r.first <= RAM + RAM_SIZE && RAM + RAM_SIZE <= r.last)
        );
    }
}
