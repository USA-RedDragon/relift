//! The 65C816 [`Frontend`]: lifting through [`crate::lift`]. Each register
//! slot is a field of the context with the slot's name, except
//! [`regs::PC`], the address an interrupt entry returns to, which is
//! `c->ret`: `c->pc` is the dispatch target the emitter and the runtime
//! write. The context layout is `runtime/cpus/w65c816`'s
//! `relift/w65c816/abi.h`.
//! A block address carries the mode its template set runs in
//! ([`crate::block_addr`]); an address without one runs in `mode`.

use relift_guest::{Frontend, Home, LiftFailure, WasmIntrinsic};
use relift_ir::{Block, CryptoOp, FpOp, IoMap, Reg, RegFile, Width};

use crate::{CYCLE, IDLE, Mode, Options, STP, SyncPolicy, WAI, lift_bytes, regs};

/// The 65C816 frontend for a machine whose address space is classified by
/// `map` (the guest's [`IoMap`]).
#[derive(Clone, Debug)]
pub struct W65c816 {
    /// Which addresses are memory and which reach a device.
    pub map: IoMap,
    /// Where sync points go besides control transfers.
    pub sync: SyncPolicy,
    /// The mode of a block address without a mode field.
    pub mode: Mode,
}

impl W65c816 {
    /// A frontend over `map`, from emulation mode.
    pub fn new(map: IoMap) -> W65c816 {
        W65c816 {
            map,
            sync: SyncPolicy::default(),
            mode: Mode::EMULATION,
        }
    }
}

impl Frontend for W65c816 {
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
            mode: self.mode,
            trace: false,
        };
        lift_bytes(bytes, pc, &opts)
            .map(|l| l.block)
            .map_err(|e| LiftFailure {
                insn: bytes
                    .iter()
                    .take(4)
                    .fold(0u64, |acc, b| (acc << 8) | u64::from(*b)),
                message: e.to_string(),
            })
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/w65c816/abi.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        if reg == regs::PC {
            return Home::Field("c->ret".to_string());
        }
        Home::Field(format!("c->{}", regs::DECLS[reg.index()].name))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (WAI, []) => "rl_w65c816_wai(c, mem)".to_string(),
            (STP, []) => "rl_w65c816_stp(c, mem)".to_string(),
            (IDLE, [on, a, k]) => format!("rl_w65c816_idle(c, mem, {on}, {a}, {k})"),
            (CYCLE, [k]) => format!("rl_w65c816_cycle(c, mem, {k})"),
            _ => return None,
        })
    }

    fn wasm_intrinsic(&self, name: &str) -> Option<WasmIntrinsic> {
        match name {
            WAI | STP => Some(WasmIntrinsic::Import),
            IDLE | CYCLE => Some(WasmIntrinsic::Nop),
            _ => None,
        }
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
