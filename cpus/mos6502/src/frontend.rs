//! The 6502 [`Frontend`]: lifting through [`crate::lift`]. Each register
//! slot is a field of the context with the slot's name, except
//! [`regs::PC`], the address an interrupt entry returns to, which is
//! `c->ret`: `c->pc` is the dispatch target the emitter and the runtime
//! write. The context layout is `runtime/cpus/mos6502`'s
//! `relift/mos6502/abi.h`.

use relift_guest::{Frontend, Home, LiftFailure, StackCalls, WasmIntrinsic};
use relift_ir::{Block, CryptoOp, FpOp, IoMap, Reg, RegFile, Width};

use crate::{JAM, Options, POLL, STP, SyncPolicy, Variant, WAI, lift_bytes, regs};

/// The 6502 frontend for a machine whose address space is classified by
/// `map` (the guest's [`IoMap`]).
#[derive(Clone, Debug)]
pub struct Mos6502 {
    /// Which addresses are memory and which reach a device.
    pub map: IoMap,
    /// Where sync points go besides control transfers.
    pub sync: SyncPolicy,
    /// The CPU.
    pub variant: Variant,
}

impl Mos6502 {
    /// An NMOS 6502 frontend over `map`.
    pub fn new(map: IoMap) -> Mos6502 {
        Mos6502::with_variant(map, Variant::Nmos)
    }

    /// A frontend for `variant` over `map`.
    pub fn with_variant(map: IoMap, variant: Variant) -> Mos6502 {
        Mos6502 {
            map,
            sync: SyncPolicy::default(),
            variant,
        }
    }
}

impl Frontend for Mos6502 {
    fn granule(&self) -> u64 {
        1
    }

    fn regs(&self) -> RegFile {
        regs::regs()
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::S)
    }

    fn preserved(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let opts = Options {
            map: self.map.clone(),
            sync: self.sync,
            variant: self.variant,
        };
        lift_bytes(bytes, pc, &opts)
            .map(|l| l.block)
            .map_err(|e| LiftFailure {
                insn: bytes
                    .iter()
                    .take(3)
                    .fold(0u64, |acc, b| (acc << 8) | u64::from(*b)),
                message: e.to_string(),
            })
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/mos6502/abi.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        if reg == regs::PC {
            return Home::Field("c->ret".to_string());
        }
        Home::Field(format!("c->{}", regs::DECLS[reg.index()].name))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (JAM, []) => "rl_mos6502_jam(c, mem)".to_string(),
            (STP, []) => "rl_mos6502_stp(c, mem)".to_string(),
            (WAI, []) => "rl_mos6502_wai(c, mem)".to_string(),
            (POLL, [i]) => format!("rl_mos6502_poll(c, mem, {i})"),
            _ => return None,
        })
    }

    fn wasm_intrinsic(&self, name: &str) -> Option<WasmIntrinsic> {
        [JAM, STP, WAI, POLL]
            .contains(&name)
            .then_some(WasmIntrinsic::Import)
    }

    fn stack_calls(&self) -> Option<StackCalls> {
        Some(StackCalls {
            enter: "rl_mos6502_enter",
            leave: "rl_mos6502_leave",
            returned: "rl_mos6502_return",
        })
    }

    fn sync_call(&self, _: &Block, next: &str) -> Option<String> {
        Some(format!("rl_mos6502_sync(c, mem, {next})"))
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
