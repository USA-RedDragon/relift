//! PS1 jump-table discovery across native timing calls.

use relift_analyze::discover;
use relift_cpu_mips::r3000a::lift::Twins;
use relift_guest::{Frontend, Home, LiftFailure, Module, Root, RootKind, Section, SectionKind};
use relift_ir::{Block, Op, Reg, RegFile};
use relift_ps1::frontend::Ps1;

/// The same PS1 lifter and analysis ABI with just timing effects removed.
struct NoTiming(Ps1);

impl Frontend for NoTiming {
    fn granule(&self) -> u64 {
        self.0.granule()
    }
    fn regs(&self) -> RegFile {
        self.0.regs()
    }
    fn stack_pointer(&self) -> Option<Reg> {
        self.0.stack_pointer()
    }
    fn link_register(&self) -> Option<Reg> {
        self.0.link_register()
    }
    fn preserved(&self) -> Vec<Reg> {
        self.0.preserved()
    }
    fn analysis_address(&self, addr: u64, base: u64) -> u64 {
        self.0.analysis_address(addr, base)
    }
    fn fallthrough_sources(&self, next: u64) -> Vec<u64> {
        self.0.fallthrough_sources(next)
    }
    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let mut block = self.0.lift(bytes, pc)?;
        for i in &mut block.insts {
            if matches!(&i.op, Op::Intrinsic(c) if matches!(c.name, "ps1_fetch" | "ps1_gte_wait" | "ps1_gte_issue"))
            {
                // Leave SSA value numbers and the rest of the block untouched.
                i.op = Op::Tick(0);
            }
        }
        Ok(block)
    }
    fn abi_headers(&self) -> &'static [&'static str] {
        self.0.abi_headers()
    }
    fn home(&self, reg: Reg) -> Home {
        self.0.home(reg)
    }
    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        self.0.intrinsic(name, args)
    }
    fn trap(&self, code: u32) -> String {
        self.0.trap(code)
    }
    fn undefined(&self, pc: u64, insn: u64) -> String {
        self.0.undefined(pc, insn)
    }
    fn monitor(&self) -> &'static str {
        self.0.monitor()
    }
    fn fp(
        &self,
        op: relift_ir::FpOp,
        result: relift_ir::Width,
        operand: relift_ir::Width,
        args: &[String],
        reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        self.0.fp(op, result, operand, args, reg)
    }
    fn fp_state(&self) -> Vec<Reg> {
        self.0.fp_state()
    }
    fn guard_state(&self, code: u32) -> Option<Reg> {
        self.0.guard_state(code)
    }
    fn guard_slow(&self, code: u32, pc: u64, insn: u64) -> Option<String> {
        self.0.guard_slow(code, pc, insn)
    }
}

#[test]
fn timing_intrinsics_preserve_every_jump_table_target() {
    const BASE: u32 = 0x8000_1000;
    let words = [
        0x2C81_0002, // sltiu at, a0, 2
        0x1020_000A, // beq at, zero, default
        0x0004_4080, // sll t0, a0, 2 (delay slot)
        0x3C09_8000, // lui t1, 0x8000
        0x3529_1040, // ori t1, t1, 0x1040
        0x0128_4821, // addu t1, t1, t0
        0x8D2A_0000, // lw t2, 0(t1)
        0,           // load delay
        0x0140_0008, // jr t2
        0,           // branch delay
        0x03E0_0008, // case 0: jr ra
        0,
        0x03E0_0008, // default: jr ra
        0,
        0x03E0_0008, // case 1: jr ra
        0,
        BASE + 0x28,
        BASE + 0x38,
    ];
    let span = 4 * words.len() as u32;
    let mut image = words
        .into_iter()
        .flat_map(u32::to_le_bytes)
        .collect::<Vec<_>>();
    image.extend([0; 4]);
    image.extend_from_within(..);
    let base = u64::from(BASE);
    let module = Module {
        name: "two-case-ps1-table".into(),
        base,
        sections: vec![Section {
            addr: base,
            size: image.len() as u64,
            kind: SectionKind::Code,
        }],
        image,
        roots: vec![Root {
            addr: base,
            kind: RootKind::Entry,
            name: None,
        }],
        pads: Vec::new(),
        entry_regs: Default::default(),
    };
    let ps1 = Ps1 {
        twins: Twins {
            regs: vec![10],
            lo: BASE,
            span,
        },
    };
    let control = discover(&NoTiming(ps1.clone()), &module);
    let control = &control.functions[&base].tables;
    assert_eq!(
        control.get(&(base + 0x20)).map(Vec::as_slice),
        Some([base + 0x28, base + 0x38].as_slice()),
        "control resolves both cases: {control:?}"
    );
    let timed = discover(&ps1, &module);
    assert_eq!(
        &timed.functions[&base].tables, control,
        "timing does not affect discovery"
    );
}
