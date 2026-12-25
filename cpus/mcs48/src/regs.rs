//! The 8048 register file the lifter declares to `relift-ir`: one slot per
//! register of `cpus/mcs48/sail/mcs48.sail`, in the order of the model.
//!
//! PSW is split into CY, AC, F0, BS (bits 7 to 4) and SP (bits 2 to 0);
//! bit 3 reads as 1. R0 to R7 and the stack live in the internal data RAM,
//! which the templates reach through the bus at [`RAM`] plus the address.
//! `pc` is read only by the interrupt entries: the address the interrupt
//! returns to, which the runtime stores before it runs an entry.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn d(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

/// The slots: name and width.
pub static DECLS: [RegDecl; 21] = [
    d("a", Width::W8),
    d("cy", Width::W1),
    d("ac", Width::W1),
    d("f0", Width::W1),
    d("bs", Width::W1),
    d("sp", Width::new(3)),
    d("f1", Width::W1),
    d("mb", Width::W1),
    d("iip", Width::W1),
    d("xie", Width::W1),
    d("tie", Width::W1),
    d("tf", Width::W1),
    d("tovf", Width::W1),
    d("ten", Width::W1),
    d("cen", Width::W1),
    d("pre", Width::new(5)),
    d("t", Width::W8),
    d("t1h", Width::W8),
    d("p1", Width::W8),
    d("p2", Width::W8),
    d("pc", Width::new(12)),
];

/// Accumulator.
pub const A: Reg = Reg(0);
/// Carry, PSW bit 7.
pub const CY: Reg = Reg(1);
/// Auxiliary carry, PSW bit 6.
pub const AC: Reg = Reg(2);
/// Flag 0, PSW bit 5.
pub const F0: Reg = Reg(3);
/// Register bank select, PSW bit 4.
pub const BS: Reg = Reg(4);
/// Stack pointer, PSW bits 2 to 0.
pub const SP: Reg = Reg(5);
/// Flag 1.
pub const F1: Reg = Reg(6);
/// The A11 latch of SEL MB0 and SEL MB1.
pub const MB: Reg = Reg(7);
/// An interrupt is in progress (until RETR).
pub const IIP: Reg = Reg(8);
/// External interrupt enable.
pub const XIE: Reg = Reg(9);
/// Timer interrupt enable.
pub const TIE: Reg = Reg(10);
/// The timer flag JTF tests.
pub const TF: Reg = Reg(11);
/// A timer interrupt is pending.
pub const TOVF: Reg = Reg(12);
/// The timer runs.
pub const TEN: Reg = Reg(13);
/// The event counter runs.
pub const CEN: Reg = Reg(14);
/// The timer prescaler.
pub const PRE: Reg = Reg(15);
/// Timer/counter.
pub const T: Reg = Reg(16);
/// The T1 sample history of the event counter.
pub const T1H: Reg = Reg(17);
/// Port 1 latch.
pub const P1: Reg = Reg(18);
/// Port 2 latch.
pub const P2: Reg = Reg(19);
/// The address an interrupt entry returns to.
pub const PC: Reg = Reg(20);

/// The bus address of internal data RAM byte 0.
pub const RAM: u64 = 0x1000;
/// The bus address of external data memory (MOVX) byte 0.
pub const XRAM: u64 = 0x1100;
/// BUS (port 0).
pub const BUS: u64 = 0x1200;
/// The P1 pins.
pub const PORT1: u64 = 0x1201;
/// The P2 pins.
pub const PORT2: u64 = 0x1202;
/// PROG, written 0 then 1 around an 8243 transfer.
pub const PROG: u64 = 0x1203;
/// The T0 pin (nonzero when high).
pub const T0: u64 = 0x1204;
/// The T1 pin.
pub const T1: u64 = 0x1205;
/// The INT pin (nonzero when asserted).
pub const INT: u64 = 0x1206;
/// The T0 clock output enable, written by ENT0 CLK.
pub const T0CLK: u64 = 0x1207;

/// The register file.
pub fn regs() -> RegFile {
    RegFile::new("mcs48", &DECLS)
}

/// The PSW flag slots with their bit.
pub const PSW_BITS: [(Reg, u32); 4] = [(CY, 7), (AC, 6), (F0, 5), (BS, 4)];
