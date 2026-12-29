//! The Z80 frontend of the Master System and Game Gear machine.
//!
//! Every access goes to the machine (`rl_sms_read`, `rl_sms_write`,
//! `rl_sms_in`, `rl_sms_out`), and every block ends in a sync point
//! (`rl_sms_sync`) that closes the instruction and runs the boundary of the
//! next one. The sync call carries the kind of transfer, the return address
//! of a call, and the unit the block was lifted from: a ROM bank as one
//! slot shows it, or a group of code in work RAM. When the exit may go on in
//! lifted code of the same unit without dispatch, the info says so, and the
//! runtime checks that the slot still shows the bank (or the RAM still holds
//! the bytes) before it lets the code go on.

use relift_cpu_z80::{HALT, IFF, PORT_IN, PORT_OUT, SyncPolicy, Variant, Z80};
use relift_guest::{Frontend, Home, LiftFailure, WasmIntrinsic};
use relift_ir::{
    AddrClass, Block, CryptoOp, Flow, FpOp, Inst, IoMap, Next, Op, Reg, RegFile, Width,
};

/// The sync kind of a block that falls through or jumps.
pub const SYNC_JUMP: u32 = 0;
/// The sync kind of a call; bits 16 to 31 hold the return address.
pub const SYNC_CALL: u32 = 1;
/// The sync kind of a return.
pub const SYNC_RETURN: u32 = 2;
/// Set when the exit may go on in lifted code of the block's unit directly.
pub const SYNC_CHECK: u32 = 4;
/// The shift of the unit's slot code (a ROM slot less the layout's first
/// ROM slot, [`SLOT_BIOS`] or [`SLOT_RAM`]).
pub const SYNC_SLOT_SHIFT: u32 = 3;
/// The shift of the unit's bank or RAM group plus one.
pub const SYNC_UNIT_SHIFT: u32 = 5;
/// The shift of a call's return address.
pub const SYNC_RET_SHIFT: u32 = 16;
/// The slot code of a unit of code in work RAM.
pub const SLOT_RAM: u8 = 3;
/// The slot code of the BIOS unit (ColecoVision and MSX1).
pub const SLOT_BIOS: u8 = 2;
/// The size of an MSX cartridge unit: the 8 KiB its bank registers switch.
pub const MSX_UNIT: u16 = 0x2000;
/// The first address of work RAM.
pub const RAM: u16 = 0xC000;
/// The first address cartridge RAM can be mapped at.
pub const CART_RAM: u16 = 0x8000;

/// Where a console's code can sit in the CPU's address space.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Layout {
    /// The first and last 16 KiB slot that shows cartridge ROM.
    pub rom_slots: (u8, u8),
    /// The first and last address code in RAM can have.
    pub ram: (u16, u16),
    /// The end of the BIOS image at 0x0000, when the console maps one that
    /// is not the cartridge.
    pub bios: Option<u16>,
    /// Whether cartridge code is in 8 KiB units ([`UnitTag::Cart`]) that
    /// any page can show through the slots, as on the MSX1, rather than
    /// 16 KiB banks in fixed slots.
    pub slots: bool,
    /// Wait T-states the console adds to every M1 cycle
    /// (`relift_cpu_z80::Options::m1_extra`).
    pub m1_extra: u8,
}

impl Layout {
    /// The Master System, Game Gear and SG-1000: ROM in slots 0 to 2,
    /// cartridge RAM from 0x8000 and work RAM from 0xC000.
    pub const SEGA: Layout = Layout {
        rom_slots: (0, 2),
        ram: (CART_RAM, 0xFFFF),
        bios: None,
        slots: false,
        m1_extra: 0,
    };
    /// Master System Korean 8 KiB cartridge windows with ordinary work RAM.
    pub const SEGA_8K: Layout = Layout {
        rom_slots: (1, 0),
        ram: (0xC000, 0xFFFF),
        bios: None,
        slots: true,
        m1_extra: 0,
    };
    /// The ColecoVision: the BIOS at 0x0000 to 0x1FFF, 1 KiB of RAM at
    /// 0x6000 mirrored to 0x7FFF, and the cartridge at 0x8000 and 0xC000.
    pub const CV: Layout = Layout {
        rom_slots: (2, 3),
        ram: (0x6000, 0x7FFF),
        bios: Some(0x2000),
        slots: false,
        m1_extra: 0,
    };
    /// The MSX1: the 32 KiB BIOS at 0x0000 in slot 0, cartridges in 8 KiB
    /// units through slots 1 and 2, RAM (slot 3) in any page, and one wait
    /// state in every M1 cycle.
    pub const MSX: Layout = Layout {
        rom_slots: (1, 0),
        ram: (0x0000, 0xFFFF),
        bios: Some(0x8000),
        slots: true,
        m1_extra: 1,
    };

    /// The layout with `m1_extra` wait T-states per M1 cycle.
    #[must_use]
    pub fn with_m1_extra(self, m1_extra: u8) -> Layout {
        Layout { m1_extra, ..self }
    }

    /// Whether slot `slot` shows cartridge ROM.
    #[must_use]
    pub fn rom_slot(&self, slot: u8) -> bool {
        (self.rom_slots.0..=self.rom_slots.1).contains(&slot)
    }

    /// Whether code in RAM can sit at `a`.
    #[must_use]
    pub fn in_ram(&self, a: u64) -> bool {
        (u64::from(self.ram.0)..=u64::from(self.ram.1)).contains(&a)
    }

    /// Whether the BIOS image shows at `a`.
    #[must_use]
    pub fn in_bios(&self, a: u64) -> bool {
        self.bios.is_some_and(|end| a < u64::from(end))
    }
}

/// The code a unit holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum UnitTag {
    /// The interrupt entry blocks, which belong to no ROM bank.
    Entries,
    /// A ROM bank as a slot (0 to 2) shows it.
    Rom {
        /// The bank.
        bank: u32,
        /// The slot.
        slot: u8,
    },
    /// A group of code in work RAM or cartridge RAM.
    Ram {
        /// The group's index.
        group: u32,
    },
    /// The BIOS image at 0x0000: the ColecoVision's 8 KiB, the MSX1's
    /// 32 KiB in slot 0.
    Bios,
    /// An 8 KiB unit of an MSX cartridge as the 8 KiB half `half` (0 to 7,
    /// the CPU address over 0x2000) shows it.
    Cart {
        /// The cartridge: 0 in slot 1, 1 in slot 2.
        cart: u8,
        /// The 8 KiB unit of the image padded to a power of two.
        unit: u32,
        /// The half of the address space it is lifted at.
        half: u8,
    },
    /// Code fetched from the open bus: the memory control port has unmapped
    /// the memory at its address, and the Master System II and Game Gear
    /// pull the bus up to 0xFF (`RST 38H`).
    OpenBus,
}

/// The unit number, in the RAM slot, of [`UnitTag::OpenBus`].
pub const UNIT_OPEN: u32 = 0x7FF;

impl UnitTag {
    fn bits(self, layout: &Layout) -> u32 {
        match self {
            UnitTag::Entries => 0,
            UnitTag::Rom { bank, slot } => {
                u32::from(slot - layout.rom_slots.0) << SYNC_SLOT_SHIFT
                    | ((bank + 1) & 0x7FF) << SYNC_UNIT_SHIFT
            }
            UnitTag::Bios => u32::from(SLOT_BIOS) << SYNC_SLOT_SHIFT | 1 << SYNC_UNIT_SHIFT,
            UnitTag::Cart { cart, unit, .. } => {
                u32::from(cart & 1) << SYNC_SLOT_SHIFT | ((unit + 1) & 0x7FF) << SYNC_UNIT_SHIFT
            }
            UnitTag::Ram { group } => {
                u32::from(SLOT_RAM) << SYNC_SLOT_SHIFT | ((group + 1) & 0x7FF) << SYNC_UNIT_SHIFT
            }
            UnitTag::OpenBus => {
                u32::from(SLOT_RAM) << SYNC_SLOT_SHIFT | UNIT_OPEN << SYNC_UNIT_SHIFT
            }
        }
    }

    /// Whether code of this unit sits at the CPU address `a` in `layout`.
    #[must_use]
    pub fn holds(self, a: u64, layout: &Layout) -> bool {
        match self {
            UnitTag::Entries | UnitTag::OpenBus => false,
            UnitTag::Rom { slot, .. } => {
                a <= 0xFFFF && layout.rom_slot((a >> 14) as u8) && (a >> 14) as u8 == slot
            }
            UnitTag::Ram { .. } => layout.in_ram(a),
            UnitTag::Bios => layout.in_bios(a),
            UnitTag::Cart { half, .. } => a <= 0xFFFF && a / u64::from(MSX_UNIT) == u64::from(half),
        }
    }
}

/// The address map: every byte reaches the machine.
#[must_use]
pub fn device_map() -> IoMap {
    IoMap {
        ranges: Vec::new(),
        default: AddrClass::Device,
    }
}

/// The sync info word of `b`, lifted for `unit` in `layout` (the `SYNC_*`
/// constants).
#[must_use]
pub fn sync_info(b: &Block, unit: UnitTag, layout: &Layout) -> u32 {
    let kind = match b.exit.flow {
        Flow::Call { ret } => SYNC_CALL | (((ret & 0xFFFF) as u32) << SYNC_RET_SHIFT),
        Flow::Return => SYNC_RETURN,
        Flow::Jump | Flow::Trap(_) => SYNC_JUMP,
    };
    let targets = match b.exit.next {
        Next::Const(t) => vec![t],
        Next::Select {
            taken, not_taken, ..
        } => vec![taken, not_taken],
        Next::Dynamic(_) => Vec::new(),
    };
    let direct = targets
        .iter()
        .any(|&t| t <= 0xFFFF && unit.holds(t, layout))
        || matches!(b.exit.flow, Flow::Call { ret } if unit.holds(ret & 0xFFFF, layout));
    kind | if direct { SYNC_CHECK } else { 0 } | unit.bits(layout)
}

/// The frontend for the code of one unit. Code in work RAM is lifted with
/// its operand bytes read when it runs, so only its opcode bytes need to
/// match the bytes it was lifted from.
#[derive(Clone, Debug)]
pub struct Sms {
    inner: Z80,
    unit: UnitTag,
    layout: Layout,
}

impl Sms {
    /// The frontend that lifts code of `unit` in `layout`.
    #[must_use]
    pub fn new(unit: UnitTag, layout: Layout) -> Sms {
        Sms {
            inner: Z80 {
                map: device_map(),
                sync: SyncPolicy::Every,
                live_operands: matches!(unit, UnitTag::Ram { .. }),
                m1_extra: layout.m1_extra,
                variant: Variant::Z80,
            },
            unit,
            layout,
        }
    }
}

impl Frontend for Sms {
    fn granule(&self) -> u64 {
        self.inner.granule()
    }

    fn regs(&self) -> RegFile {
        self.inner.regs()
    }

    fn stack_pointer(&self) -> Option<Reg> {
        self.inner.stack_pointer()
    }

    fn preserved(&self) -> Vec<Reg> {
        self.inner.preserved()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let mut b = self.inner.lift(bytes, pc)?;
        if !matches!(b.insts.last().map(|i| &i.op), Some(Op::Sync)) {
            b.insts.push(Inst {
                op: Op::Sync,
                width: None,
            });
        }
        Ok(b)
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/z80/abi.h", "relift/sms/run.h"]
    }

    fn entry_return(&self, at: &Block) -> Option<Block> {
        let mut b = self.lift(&[0xC9, 0, 0, 0], at.pc).ok()?;
        b.len = at.len;
        Some(b)
    }

    fn home(&self, reg: Reg) -> Home {
        self.inner.home(reg)
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (PORT_IN, [port]) => format!("rl_sms_in(c, (uint16_t)({port}))"),
            (PORT_OUT, [port, v]) => {
                format!("rl_sms_out(c, (uint16_t)({port}), (uint8_t)({v}))")
            }
            (IFF, [v]) => format!("(void)({v})"),
            (HALT, [iff1, r]) => {
                format!("rl_sms_halt(c, mem, (uint8_t)({iff1}), (uint8_t)({r}))")
            }
            _ => return None,
        })
    }

    fn wasm_intrinsic(&self, name: &str) -> Option<WasmIntrinsic> {
        self.inner.wasm_intrinsic(name)
    }

    fn clock(&self) -> Option<&'static str> {
        self.inner.clock()
    }

    fn io_calls(&self) -> (&'static str, &'static str) {
        ("rl_sms_read", "rl_sms_write")
    }

    fn sync_call(&self, b: &Block, next: &str) -> Option<String> {
        Some(format!(
            "rl_sms_sync(c, mem, {next}, UINT32_C({:#x}))",
            sync_info(b, self.unit, &self.layout)
        ))
    }

    fn trap(&self, code: u32) -> String {
        self.inner.trap(code)
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        self.inner.undefined(pc, insn)
    }

    fn monitor(&self) -> &'static str {
        self.inner.monitor()
    }

    fn fp(
        &self,
        op: FpOp,
        from: Width,
        to: Width,
        args: &[String],
        reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        self.inner.fp(op, from, to, args, reg)
    }

    fn crypto(&self, op: CryptoOp, arg: &str) -> Option<String> {
        self.inner.crypto(op, arg)
    }

    fn fp_state(&self) -> Vec<Reg> {
        self.inner.fp_state()
    }

    fn guard_state(&self, code: u32) -> Option<Reg> {
        self.inner.guard_state(code)
    }

    fn guard_slow(&self, code: u32, pc: u64, insn: u64) -> Option<String> {
        self.inner.guard_slow(code, pc, insn)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const BANK3: UnitTag = UnitTag::Rom { bank: 3, slot: 2 };

    #[test]
    fn every_block_ends_in_a_sync_point_and_every_access_reaches_the_machine() {
        let fe = Sms::new(BANK3, Layout::SEGA);
        for bytes in [
            &[0x00][..],
            &[0x3A, 0x00, 0xC0][..],
            &[0xED, 0xB0][..],
            &[0xDB, 0xBF][..],
        ] {
            let b = fe.lift(bytes, 0x8000).expect("lifts");
            assert!(
                matches!(b.insts.last().map(|i| &i.op), Some(Op::Sync)),
                "{bytes:x?}"
            );
            assert!(
                !b.insts
                    .iter()
                    .any(|i| matches!(i.op, Op::Load { .. } | Op::Store { .. })),
                "{bytes:x?}"
            );
        }
    }

    #[test]
    fn the_sync_info_names_the_unit_and_checks_direct_exits_into_it() {
        let fe = Sms::new(BANK3, Layout::SEGA);
        let call = fe.lift(&[0xCD, 0x00, 0x90], 0x8100).expect("lifts");
        assert_eq!(
            sync_info(&call, BANK3, &Layout::SEGA),
            SYNC_CALL
                | SYNC_CHECK
                | (0x8103 << SYNC_RET_SHIFT)
                | (2 << SYNC_SLOT_SHIFT)
                | (4 << SYNC_UNIT_SHIFT)
        );
        let jp = fe.lift(&[0xC3, 0x00, 0x00], 0x8100).expect("lifts");
        assert_eq!(
            sync_info(&jp, BANK3, &Layout::SEGA),
            SYNC_JUMP | (2 << SYNC_SLOT_SHIFT) | (4 << SYNC_UNIT_SHIFT)
        );
        let ret = fe.lift(&[0xC9], 0x8100).expect("lifts");
        assert_eq!(sync_info(&ret, BANK3, &Layout::SEGA) & 3, SYNC_RETURN);
        let ram = UnitTag::Ram { group: 0 };
        let jr = fe.lift(&[0x18, 0xFE], 0xC100).expect("lifts");
        assert_eq!(
            sync_info(&jr, ram, &Layout::SEGA),
            SYNC_JUMP | SYNC_CHECK | (3 << SYNC_SLOT_SHIFT) | (1 << SYNC_UNIT_SHIFT)
        );
    }

    #[test]
    fn colecovision_slots_code_as_zero_and_one_and_the_bios_as_two() {
        let cv = Layout::CV;
        let hi = UnitTag::Rom { bank: 5, slot: 3 };
        let fe = Sms::new(hi, cv);
        let jp = fe.lift(&[0xC3, 0x10, 0xC0], 0xC100).expect("lifts");
        assert_eq!(
            sync_info(&jp, hi, &cv),
            SYNC_JUMP | SYNC_CHECK | (1 << SYNC_SLOT_SHIFT) | (6 << SYNC_UNIT_SHIFT)
        );
        let lo = UnitTag::Rom { bank: 0, slot: 2 };
        let jp = fe.lift(&[0xC3, 0x10, 0x80], 0x8100).expect("lifts");
        assert_eq!(
            sync_info(&jp, lo, &cv),
            SYNC_JUMP | SYNC_CHECK | (1 << SYNC_UNIT_SHIFT)
        );
        let jp = fe.lift(&[0xC3, 0x00, 0x01], 0x0100).expect("lifts");
        assert_eq!(
            sync_info(&jp, UnitTag::Bios, &cv),
            SYNC_JUMP | SYNC_CHECK | (2 << SYNC_SLOT_SHIFT) | (1 << SYNC_UNIT_SHIFT)
        );
        let ram = UnitTag::Ram { group: 0 };
        assert!(ram.holds(0x7FFF, &cv) && !ram.holds(0x8000, &cv) && !ram.holds(0xC000, &cv));
        assert!(!UnitTag::Bios.holds(0x2000, &cv) && !UnitTag::Bios.holds(0, &Layout::SEGA));
    }

    #[test]
    fn msx_cartridge_units_code_the_cartridge_as_the_slot_and_check_their_half() {
        let msx = Layout::MSX;
        let u = UnitTag::Cart {
            cart: 0,
            unit: 9,
            half: 3,
        };
        let fe = Sms::new(u, msx);
        let jp = fe.lift(&[0xC3, 0x10, 0x60], 0x6100).expect("lifts");
        assert_eq!(
            sync_info(&jp, u, &msx),
            SYNC_JUMP | SYNC_CHECK | (10 << SYNC_UNIT_SHIFT)
        );
        let out = fe.lift(&[0xC3, 0x00, 0x80], 0x6100).expect("lifts");
        assert_eq!(
            sync_info(&out, u, &msx),
            SYNC_JUMP | (10 << SYNC_UNIT_SHIFT)
        );
        let two = UnitTag::Cart {
            cart: 1,
            unit: 0,
            half: 2,
        };
        assert_eq!(
            two.bits(&msx),
            (1 << SYNC_SLOT_SHIFT) | (1 << SYNC_UNIT_SHIFT)
        );
        assert!(UnitTag::Bios.holds(0x7FFF, &msx) && !UnitTag::Bios.holds(0x8000, &msx));
        assert!(UnitTag::Ram { group: 0 }.holds(0x0100, &msx));
        let nop = fe.lift(&[0x00], 0x6000).expect("lifts");
        let ticks: u32 = nop
            .insts
            .iter()
            .filter_map(|i| match i.op {
                Op::Tick(n) => Some(n),
                _ => None,
            })
            .sum();
        assert_eq!(ticks, 5, "the M1 wait");
    }
}
