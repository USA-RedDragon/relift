//! The V810 [`Frontend`]: lifting through [`crate::lift_bytes`], and the
//! context layout of `runtime/cpus/v810` (`relift/v810/abi.h`).
//!
//! Each register slot is a field of the context with the slot's name, and
//! the one-bit PSW slots are the bits of the 32-bit field `psw` as the CPU
//! has them (Z bit 0, S 1, OV 2, CY 3, ID 12, AE 13, EP 14, NP 15); `fpf`
//! and `il` are fields of their own.

use relift_guest::{BUDGET, Frontend, Home, LiftFailure, WasmIntrinsic};
use relift_ir::{Block, CryptoOp, FpOp, IoMap, Op, Reg, RegFile, Value, Width};

use crate::{
    Bus, CACHE, FATAL_STOP, FETCH, HALT, IN, IoSpace, OUT, Options, SyncPolicy, Variant,
    lift_bytes, regs,
};

/// The V810 frontend for a machine whose address space is classified by
/// `map` (the guest's [`IoMap`]).
#[derive(Clone, Debug)]
pub struct V810 {
    /// Which addresses are memory and which reach a device.
    pub map: IoMap,
    /// Where sync points go besides control transfers.
    pub sync: SyncPolicy,
    /// The CPU.
    pub variant: Variant,
    /// Where `IN` and `OUT` go.
    pub io: IoSpace,
    /// How the machine's bus takes a word.
    pub bus: Bus,
}

impl V810 {
    /// A frontend for `variant` over `map`.
    #[must_use]
    pub fn new(map: IoMap, variant: Variant) -> V810 {
        V810 {
            map,
            sync: SyncPolicy::default(),
            variant,
            io: IoSpace::default(),
            bus: Bus::default(),
        }
    }
}

/// The PSW bit of each one-bit PSW slot.
const PSW_BITS: [(Reg, u32); 8] = [
    (regs::Z, 0),
    (regs::S, 1),
    (regs::OV, 2),
    (regs::CY, 3),
    (regs::ID, 12),
    (regs::AE, 13),
    (regs::EP, 14),
    (regs::NP, 15),
];

impl Frontend for V810 {
    fn granule(&self) -> u64 {
        2
    }

    fn regs(&self) -> RegFile {
        regs::regs()
    }

    fn address_bits(&self) -> u32 {
        32
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::SP)
    }

    fn link_register(&self) -> Option<Reg> {
        Some(regs::LP)
    }

    fn preserved(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let opts = Options {
            map: self.map.clone(),
            sync: self.sync,
            variant: self.variant,
            io: self.io,
            bus: self.bus,
        };
        lift_bytes(bytes, pc, &opts)
            .map(|l| l.block)
            .map_err(|e| LiftFailure {
                insn: bytes
                    .iter()
                    .take(4)
                    .rev()
                    .fold(0u64, |acc, b| (acc << 8) | u64::from(*b)),
                message: e.to_string(),
            })
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/v810/abi.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        if let Some((_, bit)) = PSW_BITS.iter().find(|(r, _)| *r == reg) {
            return Home::Flag {
                word: "c->psw".into(),
                bit: *bit,
            };
        }
        Home::Field(format!("c->{}", regs::DECLS[reg.index()].name))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (HALT, []) => "rl_v810_halt(c, mem)".to_string(),
            (FATAL_STOP, []) => "rl_v810_fatal(c, mem)".to_string(),
            (IN, [a, n]) => format!("rl_v810_in(c, mem, {a}, {n})"),
            (OUT, [a, n, v]) => format!("rl_v810_out(c, mem, {a}, {n}, {v})"),
            (FETCH, [pc, n, fill, chcw]) => format!(
                "{BUDGET} -= (int64_t)rl_v810_fetch(c, (uint32_t)({pc}), (uint32_t)({n}), (uint32_t)({fill}), (uint32_t)({chcw}))"
            ),
            (CACHE, [v, halves]) => {
                format!("rl_v810_cache(c, mem, &{BUDGET}, (uint32_t)({v}), (uint32_t)({halves}))")
            }
            _ => return None,
        })
    }

    fn wasm_intrinsic(&self, name: &str) -> Option<WasmIntrinsic> {
        [HALT, FATAL_STOP, IN, OUT, FETCH, CACHE]
            .contains(&name)
            .then_some(WasmIntrinsic::Import)
    }

    fn clocked_intrinsic(&self, name: &str) -> bool {
        matches!(name, FETCH | CACHE)
    }

    fn run_intrinsic(&self, name: &str) -> bool {
        name == FETCH
    }

    fn run_guard(&self, run: &[&Block], local: fn(Reg) -> String) -> Option<String> {
        if !run.iter().all(|b| self.has_fetch(b)) {
            return None;
        }
        Some(format!(
            "rl_v810_icache_run((uint32_t)({}))",
            local(regs::CHCW)
        ))
    }

    fn run_statement(&self, b: &Block, enabled: bool, continued: bool) -> Option<String> {
        if !enabled {
            return Some(if b.len == 4 {
                format!("{BUDGET} -= 2;")
            } else {
                String::new()
            });
        }
        if !continued || b.pc & 2 == 0 {
            return None;
        }
        if b.len == 2 {
            return Some(String::new());
        }
        let fill = self.fill();
        Some(format!(
            "{BUDGET} -= (int64_t)rl_v810_fetch(c, {}u, 2u, {fill}u, 2u);",
            b.pc + 2
        ))
    }

    fn clock(&self) -> Option<&'static str> {
        Some("c->time")
    }

    fn trap(&self, code: u32) -> String {
        format!("rl_trap(c, mem, {code:#x}u)")
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        format!("rl_undefined(c, mem, UINT64_C({pc:#x}), {insn:#x}u)")
    }

    fn monitor(&self) -> &'static str {
        "NULL"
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

    fn fp_state(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn guard_state(&self, _code: u32) -> Option<Reg> {
        None
    }

    fn guard_slow(&self, _code: u32, _pc: u64, _insn: u64) -> Option<String> {
        None
    }
}

impl V810 {
    fn fill(&self) -> u64 {
        if self.bus == Bus::Halves { 3 } else { 2 }
    }

    /// Require one unconditional fetch per instruction and constant ICE.
    /// On fallthrough to the high halfword the immediately preceding fetch
    /// touched the same subblock last. No other fetch or sync intervenes,
    /// so even an index wrap cannot evict it. A straddling instruction
    /// still fetches the next subblock. Other entries use ordinary code.
    fn has_fetch(&self, b: &Block) -> bool {
        if !matches!(b.len, 2 | 4) || b.pc & 1 != 0 || b.pc + u64::from(b.len) > 1 << 32 {
            return false;
        }
        let konst = |v: Value| match &b.insts[v.index()].op {
            Op::Const(k) => u64::try_from(k.get()).ok(),
            _ => None,
        };
        let mut seen = false;
        for i in &b.insts {
            match &i.op {
                Op::Set(r, _) if *r == regs::CHCW => return false,
                Op::Intrinsic(c) if c.name == FETCH => {
                    let [pc, len, fill, reg] = c.args.as_slice() else {
                        return false;
                    };
                    if seen
                        || konst(*pc) != Some(b.pc)
                        || konst(*len) != Some(u64::from(b.len))
                        || konst(*fill) != Some(self.fill())
                        || !matches!(b.insts[reg.index()].op, Op::Get(regs::CHCW))
                    {
                        return false;
                    }
                    seen = true;
                }
                _ => {}
            }
        }
        seen
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_slot_has_a_home_and_psw_bits_are_the_cpus() {
        let f = V810::new(IoMap::memory(), Variant::V810);
        assert_eq!(f.home(regs::r(3)), Home::Field("c->r3".into()));
        assert_eq!(
            f.home(regs::NP),
            Home::Flag {
                word: "c->psw".into(),
                bit: 15
            }
        );
        assert_eq!(f.home(regs::IL), Home::Field("c->il".into()));
        for r in 0..regs::DECLS.len() {
            let _ = f.home(Reg(r as u16));
        }
    }
}
