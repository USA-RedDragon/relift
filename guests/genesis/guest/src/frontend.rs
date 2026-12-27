//! Bind the CPU frontends to their machine buses without changing their ABI.

use relift_guest::{Frontend, Home, LiftFailure};
use relift_ir::{AddrClass, Block, CryptoOp, FpOp, IoMap, Reg, RegFile, Width};

pub(crate) fn devices() -> IoMap {
    IoMap {
        ranges: Vec::new(),
        default: AddrClass::Device,
    }
}

pub(crate) struct Bus<'a> {
    pub cpu: &'a dyn Frontend,
    pub headers: &'static [&'static str],
    pub io: (&'static str, &'static str),
}

impl Frontend for Bus<'_> {
    fn granule(&self) -> u64 {
        self.cpu.granule()
    }

    fn regs(&self) -> RegFile {
        self.cpu.regs()
    }

    fn address_bits(&self) -> u32 {
        self.cpu.address_bits()
    }

    fn stack_pointer(&self) -> Option<Reg> {
        self.cpu.stack_pointer()
    }

    fn return_on_stack(&self) -> bool {
        self.cpu.return_on_stack()
    }

    fn preserved(&self) -> Vec<Reg> {
        self.cpu.preserved()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        self.cpu.lift(bytes, pc)
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        self.headers
    }

    fn io_calls(&self) -> (&'static str, &'static str) {
        self.io
    }

    fn home(&self, reg: Reg) -> Home {
        self.cpu.home(reg)
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        match (name, args) {
            ("md_z80_check", [pc, mask, expected]) => {
                Some(format!("md_z80_check(c, {pc}, {mask}, {expected})"))
            }
            _ => self.cpu.intrinsic(name, args),
        }
    }

    fn clock(&self) -> Option<&'static str> {
        self.cpu.clock()
    }

    fn trap(&self, code: u32) -> String {
        self.cpu.trap(code)
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        self.cpu.undefined(pc, insn)
    }

    fn monitor(&self) -> &'static str {
        self.cpu.monitor()
    }

    fn fp(
        &self,
        op: FpOp,
        from: Width,
        to: Width,
        args: &[String],
        reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        self.cpu.fp(op, from, to, args, reg)
    }

    fn crypto(&self, op: CryptoOp, arg: &str) -> Option<String> {
        self.cpu.crypto(op, arg)
    }

    fn fp_state(&self) -> Vec<Reg> {
        self.cpu.fp_state()
    }

    fn guard_state(&self, code: u32) -> Option<Reg> {
        self.cpu.guard_state(code)
    }

    fn guard_slow(&self, code: u32, pc: u64, insn: u64) -> Option<String> {
        self.cpu.guard_slow(code, pc, insn)
    }

    fn guard_exit(&self, code: u32, pc: u64, insn: u64) -> Option<String> {
        if u64::from(code) > relift_cpu_m68k::HALT {
            return Some(format!("(c->pc = UINT64_C({code:#x}), rl_m68k_take)"));
        }
        self.cpu.guard_exit(code, pc, insn)
    }

    fn guard_ends(&self, code: u32) -> bool {
        u64::from(code) > relift_cpu_m68k::HALT || self.cpu.guard_ends(code)
    }
}
