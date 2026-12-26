//! HuC6280 vectors on the IR interpreter: no SingleStepTests suite exists
//! for the HuC6280, so each vector gives the registers, MPRs and physical
//! memory before one instruction (or interrupt entry), and the registers,
//! memory, cycle count and next address after it. Every HuC6280-only
//! opcode has one, and so does every opcode whose cycles differ from the
//! WDC 65C02's, each with the document it comes from: the Hudson HuC6280
//! hardware and software manuals ("HW", "SW") and the PC Engine CPU
//! document's instruction tables ("PCE"). The default MPRs map logical
//! 0x0000 to bank 0xFF (I/O), 0x2000 to 0xF8 (RAM: zero page is physical
//! 0x1F0000, the stack 0x1F0100), 0x4000 to 0x01 and so on, 0xE000 to bank
//! 0; code runs at logical 0xE000.

use std::cell::RefCell;

use relift_cpu_mos6502::{ENTRY, Entry, HALF, Options, POLL, Variant, lift_bytes, regs};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, IoMap};

const MPRS: [u8; 8] = [0xFF, 0xF8, 0x01, 0x02, 0x03, 0x04, 0x05, 0x00];
const PC: u16 = 0xE000;
const ZP: u32 = 0x1F_0000;
const STK: u32 = 0x1F_0100;
const RAM: u32 = 0x1F_0000;

/// One vector: why it holds, the instruction bytes at 0xE000 (empty for
/// an interrupt entry, given by `entry`), the registers before (by slot
/// name; `p` sets the flags, T included) and the physical bytes before,
/// then the same after, the cycles and the next address.
struct V {
    why: &'static str,
    code: &'static [u8],
    entry: Option<Entry>,
    init: &'static [(&'static str, u64)],
    mem: &'static [(u32, u8)],
    fin: &'static [(&'static str, u64)],
    fmem: &'static [(u32, u8)],
    cycles: u64,
    next: u64,
}

const E: u64 = PC as u64;

static VECTORS: &[V] = &[
    V {
        why: "SW/PCE: SXY swaps X and Y, no flags, 3 cycles",
        code: &[0x02],
        entry: None,
        init: &[("x", 1), ("y", 2)],
        mem: &[],
        fin: &[("x", 2), ("y", 1), ("fz", 0)],
        fmem: &[],
        cycles: 3,
        next: E + 1,
    },
    V {
        why: "SW/PCE: SAX swaps A and X, 3 cycles",
        code: &[0x22],
        entry: None,
        init: &[("a", 0x80), ("x", 0)],
        mem: &[],
        fin: &[("a", 0), ("x", 0x80), ("fn", 0)],
        fmem: &[],
        cycles: 3,
        next: E + 1,
    },
    V {
        why: "SW/PCE: SAY swaps A and Y, 3 cycles",
        code: &[0x42],
        entry: None,
        init: &[("a", 5), ("y", 6)],
        mem: &[],
        fin: &[("a", 6), ("y", 5)],
        fmem: &[],
        cycles: 3,
        next: E + 1,
    },
    V {
        why: "SW/PCE: CLA clears A without flags, 2 cycles",
        code: &[0x62],
        entry: None,
        init: &[("a", 0x80), ("fn", 1)],
        mem: &[],
        fin: &[("a", 0), ("fn", 1), ("fz", 0)],
        fmem: &[],
        cycles: 2,
        next: E + 1,
    },
    V {
        why: "SW/PCE: CLX clears X without flags, 2 cycles",
        code: &[0x82],
        entry: None,
        init: &[("x", 7)],
        mem: &[],
        fin: &[("x", 0), ("fz", 0)],
        fmem: &[],
        cycles: 2,
        next: E + 1,
    },
    V {
        why: "SW/PCE: CLY clears Y without flags, 2 cycles",
        code: &[0xC2],
        entry: None,
        init: &[("y", 7)],
        mem: &[],
        fin: &[("y", 0), ("fz", 0)],
        fmem: &[],
        cycles: 2,
        next: E + 1,
    },
    V {
        why: "HW/PCE: ST0 stores the immediate to the VDC at physical 0x1FE000, 4 cycles",
        code: &[0x03, 0x05],
        entry: None,
        init: &[],
        mem: &[],
        fin: &[],
        fmem: &[(0x1F_E000, 5)],
        cycles: 4,
        next: E + 2,
    },
    V {
        why: "HW/PCE: ST1 stores to physical 0x1FE002, 4 cycles",
        code: &[0x13, 0x34],
        entry: None,
        init: &[("mpr0", 0x00)],
        mem: &[],
        fin: &[],
        fmem: &[(0x1F_E002, 0x34)],
        cycles: 4,
        next: E + 2,
    },
    V {
        why: "HW/PCE: ST2 stores to physical 0x1FE003, 4 cycles",
        code: &[0x23, 0x12],
        entry: None,
        init: &[],
        mem: &[],
        fin: &[],
        fmem: &[(0x1F_E003, 0x12)],
        cycles: 4,
        next: E + 2,
    },
    V {
        why: "HW/PCE: TAM #$04 loads MPR2 from A, 5 cycles",
        code: &[0x53, 0x04],
        entry: None,
        init: &[("a", 0x42)],
        mem: &[],
        fin: &[("mpr2", 0x42), ("mpr3", 0x02)],
        fmem: &[],
        cycles: 5,
        next: E + 2,
    },
    V {
        why: "PCE: TAM with more bits loads every MPR named",
        code: &[0x53, 0xC0],
        entry: None,
        init: &[("a", 0x17)],
        mem: &[],
        fin: &[("mpr6", 0x17), ("mpr7", 0x17), ("mpr5", 0x04)],
        fmem: &[],
        cycles: 5,
        next: E + 2,
    },
    V {
        why: "HW/PCE: TMA #$02 loads A from MPR1, no flags, 4 cycles",
        code: &[0x43, 0x02],
        entry: None,
        init: &[("a", 0)],
        mem: &[],
        fin: &[("a", 0xF8), ("fn", 0)],
        fmem: &[],
        cycles: 4,
        next: E + 2,
    },
    V {
        why: "HW: CSH selects the 7.16 MHz clock (SPD 1), 3 cycles",
        code: &[0xD4],
        entry: None,
        init: &[("spd", 0)],
        mem: &[],
        fin: &[("spd", 1)],
        fmem: &[],
        cycles: 3,
        next: E + 1,
    },
    V {
        why: "HW: CSL selects the 1.79 MHz clock (SPD 0), 3 cycles",
        code: &[0x54],
        entry: None,
        init: &[("spd", 1)],
        mem: &[],
        fin: &[("spd", 0)],
        fmem: &[],
        cycles: 3,
        next: E + 1,
    },
    V {
        why: "SW/PCE: SET sets T, 2 cycles",
        code: &[0xF4],
        entry: None,
        init: &[],
        mem: &[],
        fin: &[("ft", 1)],
        fmem: &[],
        cycles: 2,
        next: E + 1,
    },
    V {
        why: "HW: every instruction but SET clears T (NOP)",
        code: &[0xEA],
        entry: None,
        init: &[("ft", 1)],
        mem: &[],
        fin: &[("ft", 0)],
        fmem: &[],
        cycles: 2,
        next: E + 1,
    },
    V {
        why: "SW: T: ORA #imm ORs into the zero page byte at X, A kept, 2+3 cycles",
        code: &[0x09, 0x0F],
        entry: None,
        init: &[("ft", 1), ("x", 0x10), ("a", 0x55)],
        mem: &[(ZP + 0x10, 0xF0)],
        fin: &[("a", 0x55), ("fn", 1), ("ft", 0)],
        fmem: &[(ZP + 0x10, 0xFF)],
        cycles: 5,
        next: E + 2,
    },
    V {
        why: "SW: T: AND zp ANDs into (X), 4+3 cycles",
        code: &[0x25, 0x20],
        entry: None,
        init: &[("ft", 1), ("x", 0x11), ("a", 1)],
        mem: &[(ZP + 0x11, 0x3C), (ZP + 0x20, 0x0F)],
        fin: &[("a", 1), ("fz", 0)],
        fmem: &[(ZP + 0x11, 0x0C)],
        cycles: 7,
        next: E + 2,
    },
    V {
        why: "SW: T: EOR abs exclusive-ORs into (X), 5+3 cycles",
        code: &[0x4D, 0x00, 0x30],
        entry: None,
        init: &[("ft", 1), ("x", 0x12)],
        mem: &[(ZP + 0x12, 0xFF), (RAM + 0x1000, 0xFF)],
        fin: &[("fz", 1)],
        fmem: &[(ZP + 0x12, 0x00)],
        cycles: 8,
        next: E + 3,
    },
    V {
        why: "SW: T: ADC #imm adds into (X) with C, 2+3 cycles",
        code: &[0x69, 0x01],
        entry: None,
        init: &[("ft", 1), ("x", 0x13), ("fc", 1), ("a", 9)],
        mem: &[(ZP + 0x13, 0x7F)],
        fin: &[("a", 9), ("fv", 1), ("fc", 0)],
        fmem: &[(ZP + 0x13, 0x81)],
        cycles: 5,
        next: E + 2,
    },
    V {
        why: "SW: without T, ORA #imm is the 65C02's",
        code: &[0x09, 0x0F],
        entry: None,
        init: &[("a", 0x50)],
        mem: &[],
        fin: &[("a", 0x5F)],
        fmem: &[],
        cycles: 2,
        next: E + 2,
    },
    V {
        why: "SW/PCE: BSR pushes its last byte's address and branches, 8 cycles",
        code: &[0x44, 0x10],
        entry: None,
        init: &[("s", 0xFF)],
        mem: &[],
        fin: &[("s", 0xFD)],
        fmem: &[(STK + 0xFF, 0xE0), (STK + 0xFE, 0x01)],
        cycles: 8,
        next: E + 0x12,
    },
    V {
        why: "SW/PCE: TST #imm,zp: N V from M, Z from M AND imm, 7 cycles",
        code: &[0x83, 0x01, 0x40],
        entry: None,
        init: &[],
        mem: &[(ZP + 0x40, 0xC0)],
        fin: &[("fn", 1), ("fv", 1), ("fz", 1)],
        fmem: &[],
        cycles: 7,
        next: E + 3,
    },
    V {
        why: "SW/PCE: TST #imm,zp,X, 7 cycles",
        code: &[0xA3, 0x80, 0x40],
        entry: None,
        init: &[("x", 1)],
        mem: &[(ZP + 0x41, 0x80)],
        fin: &[("fn", 1), ("fv", 0), ("fz", 0)],
        fmem: &[],
        cycles: 7,
        next: E + 3,
    },
    V {
        why: "SW/PCE: TST #imm,abs, 8 cycles",
        code: &[0x93, 0x02, 0x00, 0x30],
        entry: None,
        init: &[],
        mem: &[(RAM + 0x1000, 0x41)],
        fin: &[("fn", 0), ("fv", 1), ("fz", 1)],
        fmem: &[],
        cycles: 8,
        next: E + 4,
    },
    V {
        why: "SW/PCE: TST #imm,abs,X, 8 cycles",
        code: &[0xB3, 0x01, 0x00, 0x30],
        entry: None,
        init: &[("x", 2)],
        mem: &[(RAM + 0x1002, 0x01)],
        fin: &[("fz", 0)],
        fmem: &[],
        cycles: 8,
        next: E + 4,
    },
    V {
        why: "SW/PCE: TII copies up, 17 + 6*3 cycles, regs kept",
        code: &[0x73, 0x00, 0x30, 0x00, 0x31, 0x03, 0x00],
        entry: None,
        init: &[("a", 1), ("x", 2), ("y", 3), ("s", 0xFF)],
        mem: &[
            (RAM + 0x1000, 0xA),
            (RAM + 0x1001, 0xB),
            (RAM + 0x1002, 0xC),
        ],
        fin: &[("a", 1), ("x", 2), ("y", 3), ("s", 0xFF)],
        fmem: &[
            (RAM + 0x1100, 0xA),
            (RAM + 0x1101, 0xB),
            (RAM + 0x1102, 0xC),
            (STK + 0xFF, 3),
            (STK + 0xFE, 1),
            (STK + 0xFD, 2),
        ],
        cycles: 35,
        next: E + 7,
    },
    V {
        why: "SW/PCE: TDD copies down, 17 + 6*2 cycles",
        code: &[0xC3, 0x01, 0x30, 0x01, 0x31, 0x02, 0x00],
        entry: None,
        init: &[],
        mem: &[(RAM + 0x1000, 0xA), (RAM + 0x1001, 0xB)],
        fin: &[],
        fmem: &[(RAM + 0x1100, 0xA), (RAM + 0x1101, 0xB)],
        cycles: 29,
        next: E + 7,
    },
    V {
        why: "SW/PCE: TIN increments the source, fixed destination",
        code: &[0xD3, 0x00, 0x30, 0x00, 0x00, 0x02, 0x00],
        entry: None,
        init: &[],
        mem: &[(RAM + 0x1000, 0xA), (RAM + 0x1001, 0xB)],
        fin: &[],
        fmem: &[(0x1F_E000, 0xB)],
        cycles: 29,
        next: E + 7,
    },
    V {
        why: "SW/PCE: TIA alternates the destination (d, d+1)",
        code: &[0xE3, 0x00, 0x30, 0x02, 0x00, 0x03, 0x00],
        entry: None,
        init: &[],
        mem: &[
            (RAM + 0x1000, 0xA),
            (RAM + 0x1001, 0xB),
            (RAM + 0x1002, 0xC),
        ],
        fin: &[],
        fmem: &[(0x1F_E002, 0xC), (0x1F_E003, 0xB)],
        cycles: 35,
        next: E + 7,
    },
    V {
        why: "SW/PCE: TAI alternates the source (s, s+1)",
        code: &[0xF3, 0x00, 0x30, 0x00, 0x31, 0x03, 0x00],
        entry: None,
        init: &[],
        mem: &[(RAM + 0x1000, 0xA), (RAM + 0x1001, 0xB)],
        fin: &[],
        fmem: &[
            (RAM + 0x1100, 0xA),
            (RAM + 0x1101, 0xB),
            (RAM + 0x1102, 0xA),
        ],
        cycles: 35,
        next: E + 7,
    },
    V {
        why: "HW: MMU: LDA $4000 reads bank MPR2 (0x10 -> physical 0x20000), 5 cycles",
        code: &[0xAD, 0x00, 0x40],
        entry: None,
        init: &[("mpr2", 0x10)],
        mem: &[(0x2_0000, 0x99)],
        fin: &[("a", 0x99), ("fn", 1)],
        fmem: &[],
        cycles: 5,
        next: E + 3,
    },
    V {
        why: "PCE: LDA #imm 2 cycles (as WDC)",
        code: &[0xA9, 0x00],
        entry: None,
        init: &[],
        mem: &[],
        fin: &[("a", 0), ("fz", 1)],
        fmem: &[],
        cycles: 2,
        next: E + 2,
    },
    V {
        why: "PCE: LDA zp 4 cycles (WDC 3); zero page is logical 0x2000",
        code: &[0xA5, 0x05],
        entry: None,
        init: &[],
        mem: &[(ZP + 5, 0x33)],
        fin: &[("a", 0x33)],
        fmem: &[],
        cycles: 4,
        next: E + 2,
    },
    V {
        why: "PCE: LDA zp,X 4 cycles (WDC 4)",
        code: &[0xB5, 0xFF],
        entry: None,
        init: &[("x", 2)],
        mem: &[(ZP + 1, 0x44)],
        fin: &[("a", 0x44)],
        fmem: &[],
        cycles: 4,
        next: E + 2,
    },
    V {
        why: "PCE: LDA abs,X 5 cycles, no page penalty (WDC 4/5)",
        code: &[0xBD, 0xFF, 0x30],
        entry: None,
        init: &[("x", 1)],
        mem: &[(RAM + 0x1100, 0x55)],
        fin: &[("a", 0x55)],
        fmem: &[],
        cycles: 5,
        next: E + 3,
    },
    V {
        why: "PCE: LDA (zp) 7 cycles (WDC 5)",
        code: &[0xB2, 0x10],
        entry: None,
        init: &[],
        mem: &[(ZP + 0x10, 0x00), (ZP + 0x11, 0x30), (RAM + 0x1000, 0x66)],
        fin: &[("a", 0x66)],
        fmem: &[],
        cycles: 7,
        next: E + 2,
    },
    V {
        why: "PCE: LDA (zp,X) 7 cycles (WDC 6)",
        code: &[0xA1, 0x0E],
        entry: None,
        init: &[("x", 2)],
        mem: &[(ZP + 0x10, 0x01), (ZP + 0x11, 0x30), (RAM + 0x1001, 0x67)],
        fin: &[("a", 0x67)],
        fmem: &[],
        cycles: 7,
        next: E + 2,
    },
    V {
        why: "PCE: LDA (zp),Y 7 cycles (WDC 5/6)",
        code: &[0xB1, 0x10],
        entry: None,
        init: &[("y", 0xFF)],
        mem: &[(ZP + 0x10, 0x01), (ZP + 0x11, 0x30), (RAM + 0x1100, 0x68)],
        fin: &[("a", 0x68)],
        fmem: &[],
        cycles: 7,
        next: E + 2,
    },
    V {
        why: "PCE: STA zp 4 cycles (WDC 3)",
        code: &[0x85, 0x07],
        entry: None,
        init: &[("a", 0x12)],
        mem: &[],
        fin: &[],
        fmem: &[(ZP + 7, 0x12)],
        cycles: 4,
        next: E + 2,
    },
    V {
        why: "PCE: STA abs 5 cycles (WDC 4)",
        code: &[0x8D, 0x00, 0x30],
        entry: None,
        init: &[("a", 0x13)],
        mem: &[],
        fin: &[],
        fmem: &[(RAM + 0x1000, 0x13)],
        cycles: 5,
        next: E + 3,
    },
    V {
        why: "PCE: STZ (zp) as STA (zp) 7 cycles (WDC 5)",
        code: &[0x92, 0x10],
        entry: None,
        init: &[("a", 0x14)],
        mem: &[(ZP + 0x10, 0x02), (ZP + 0x11, 0x30)],
        fin: &[],
        fmem: &[(RAM + 0x1002, 0x14)],
        cycles: 7,
        next: E + 2,
    },
    V {
        why: "PCE: INC zp 6 cycles (WDC 5)",
        code: &[0xE6, 0x08],
        entry: None,
        init: &[],
        mem: &[(ZP + 8, 0xFF)],
        fin: &[("fz", 1)],
        fmem: &[(ZP + 8, 0)],
        cycles: 6,
        next: E + 2,
    },
    V {
        why: "PCE: ASL abs,X 7 cycles (WDC 6/7)",
        code: &[0x1E, 0x00, 0x30],
        entry: None,
        init: &[("x", 1)],
        mem: &[(RAM + 0x1001, 0x81)],
        fin: &[("fc", 1)],
        fmem: &[(RAM + 0x1001, 2)],
        cycles: 7,
        next: E + 3,
    },
    V {
        why: "PCE: TSB zp 6 cycles; N and V from M (WDC: Z only)",
        code: &[0x04, 0x09],
        entry: None,
        init: &[("a", 0x01)],
        mem: &[(ZP + 9, 0xC0)],
        fin: &[("fn", 1), ("fv", 1), ("fz", 1)],
        fmem: &[(ZP + 9, 0xC1)],
        cycles: 6,
        next: E + 2,
    },
    V {
        why: "PCE: TRB abs 7 cycles; N and V from M",
        code: &[0x1C, 0x00, 0x30],
        entry: None,
        init: &[("a", 0x01)],
        mem: &[(RAM + 0x1000, 0x41)],
        fin: &[("fn", 0), ("fv", 1), ("fz", 0)],
        fmem: &[(RAM + 0x1000, 0x40)],
        cycles: 7,
        next: E + 3,
    },
    V {
        why: "PCE: BIT #imm sets N and V from the operand (WDC: Z only)",
        code: &[0x89, 0xC0],
        entry: None,
        init: &[("a", 0)],
        mem: &[],
        fin: &[("fn", 1), ("fv", 1), ("fz", 1)],
        fmem: &[],
        cycles: 2,
        next: E + 2,
    },
    V {
        why: "PCE: INC A 2 cycles (as WDC)",
        code: &[0x1A],
        entry: None,
        init: &[("a", 1)],
        mem: &[],
        fin: &[("a", 2)],
        fmem: &[],
        cycles: 2,
        next: E + 1,
    },
    V {
        why: "PCE: PHA 3 cycles, stack at logical 0x2100",
        code: &[0x48],
        entry: None,
        init: &[("a", 0x77), ("s", 0x80)],
        mem: &[],
        fin: &[("s", 0x7F)],
        fmem: &[(STK + 0x80, 0x77)],
        cycles: 3,
        next: E + 1,
    },
    V {
        why: "PCE: PHP pushes B and T (bit 5) as set, 3 cycles",
        code: &[0x08],
        entry: None,
        init: &[("s", 0x80), ("fc", 1)],
        mem: &[],
        fin: &[],
        fmem: &[(STK + 0x80, 0x11)],
        cycles: 3,
        next: E + 1,
    },
    V {
        why: "PCE: PLA 4 cycles",
        code: &[0x68],
        entry: None,
        init: &[("s", 0x7F)],
        mem: &[(STK + 0x80, 0x80)],
        fin: &[("a", 0x80), ("fn", 1)],
        fmem: &[],
        cycles: 4,
        next: E + 1,
    },
    V {
        why: "PCE: PLP restores T from bit 5, 4 cycles",
        code: &[0x28],
        entry: None,
        init: &[("s", 0x7F)],
        mem: &[(STK + 0x80, 0x21)],
        fin: &[("ft", 1), ("fc", 1)],
        fmem: &[],
        cycles: 4,
        next: E + 1,
    },
    V {
        why: "PCE: BRA 4 cycles (WDC 3/4)",
        code: &[0x80, 0x02],
        entry: None,
        init: &[],
        mem: &[],
        fin: &[],
        fmem: &[],
        cycles: 4,
        next: E + 4,
    },
    V {
        why: "PCE: BEQ taken 4 cycles",
        code: &[0xF0, 0xFE],
        entry: None,
        init: &[("fz", 1)],
        mem: &[],
        fin: &[],
        fmem: &[],
        cycles: 4,
        next: E,
    },
    V {
        why: "PCE: BEQ not taken 2 cycles",
        code: &[0xF0, 0xFE],
        entry: None,
        init: &[("fz", 0)],
        mem: &[],
        fin: &[],
        fmem: &[],
        cycles: 2,
        next: E + 2,
    },
    V {
        why: "PCE: BBR0 taken 8 cycles (WDC 6/7)",
        code: &[0x0F, 0x01, 0x05],
        entry: None,
        init: &[],
        mem: &[(ZP + 1, 0xFE)],
        fin: &[],
        fmem: &[],
        cycles: 8,
        next: E + 8,
    },
    V {
        why: "PCE: BBS7 not taken 6 cycles (WDC 5)",
        code: &[0xFF, 0x01, 0x05],
        entry: None,
        init: &[],
        mem: &[(ZP + 1, 0x7F)],
        fin: &[],
        fmem: &[],
        cycles: 6,
        next: E + 3,
    },
    V {
        why: "PCE: RMB3 7 cycles (WDC 5)",
        code: &[0x37, 0x02],
        entry: None,
        init: &[],
        mem: &[(ZP + 2, 0xFF)],
        fin: &[],
        fmem: &[(ZP + 2, 0xF7)],
        cycles: 7,
        next: E + 2,
    },
    V {
        why: "PCE: SMB6 7 cycles",
        code: &[0xE7, 0x02],
        entry: None,
        init: &[],
        mem: &[(ZP + 2, 0x00)],
        fin: &[],
        fmem: &[(ZP + 2, 0x40)],
        cycles: 7,
        next: E + 2,
    },
    V {
        why: "PCE: JMP abs 4 cycles (WDC 3)",
        code: &[0x4C, 0x34, 0x12],
        entry: None,
        init: &[],
        mem: &[],
        fin: &[],
        fmem: &[],
        cycles: 4,
        next: 0x1234,
    },
    V {
        why: "PCE: JMP (abs) 7 cycles (WDC 6), read through the MMU",
        code: &[0x6C, 0x00, 0x30],
        entry: None,
        init: &[],
        mem: &[(RAM + 0x1000, 0x78), (RAM + 0x1001, 0x56)],
        fin: &[],
        fmem: &[],
        cycles: 7,
        next: 0x5678,
    },
    V {
        why: "PCE: JMP (abs,X) 7 cycles (WDC 6)",
        code: &[0x7C, 0x00, 0x30],
        entry: None,
        init: &[("x", 2)],
        mem: &[(RAM + 0x1002, 0x00), (RAM + 0x1003, 0x40)],
        fin: &[],
        fmem: &[],
        cycles: 7,
        next: 0x4000,
    },
    V {
        why: "PCE: JSR 7 cycles (WDC 6)",
        code: &[0x20, 0x00, 0x40],
        entry: None,
        init: &[("s", 0xFF)],
        mem: &[],
        fin: &[("s", 0xFD)],
        fmem: &[(STK + 0xFF, 0xE0), (STK + 0xFE, 0x02)],
        cycles: 7,
        next: 0x4000,
    },
    V {
        why: "PCE: RTS 7 cycles (WDC 6)",
        code: &[0x60],
        entry: None,
        init: &[("s", 0xFD)],
        mem: &[(STK + 0xFE, 0x02), (STK + 0xFF, 0x40)],
        fin: &[("s", 0xFF)],
        fmem: &[],
        cycles: 7,
        next: 0x4003,
    },
    V {
        why: "PCE: RTI 7 cycles (WDC 6)",
        code: &[0x40],
        entry: None,
        init: &[("s", 0xFC)],
        mem: &[(STK + 0xFD, 0x03), (STK + 0xFE, 0x00), (STK + 0xFF, 0x40)],
        fin: &[("s", 0xFF), ("fc", 1), ("fz", 1)],
        fmem: &[],
        cycles: 7,
        next: 0x4000,
    },
    V {
        why: "HW/PCE: BRK 8 cycles (WDC 7) through the IRQ2 vector 0xFFF6, clears D and T",
        code: &[0x00, 0x00],
        entry: None,
        init: &[("s", 0xFF), ("fd", 1)],
        mem: &[(0x1FF6, 0x00), (0x1FF7, 0x90)],
        fin: &[("s", 0xFC), ("fi", 1), ("fd", 0)],
        fmem: &[(STK + 0xFF, 0xE0), (STK + 0xFE, 0x02), (STK + 0xFD, 0x18)],
        cycles: 8,
        next: 0x9000,
    },
    V {
        why: "PCE: ADC #imm in decimal mode takes one more cycle (3)",
        code: &[0x69, 0x01],
        entry: None,
        init: &[("fd", 1), ("a", 0x09)],
        mem: &[],
        fin: &[("a", 0x10)],
        fmem: &[],
        cycles: 3,
        next: E + 2,
    },
    V {
        why: "PCE: SBC zp in decimal mode 5 cycles",
        code: &[0xE5, 0x01],
        entry: None,
        init: &[("fd", 1), ("fc", 1), ("a", 0x10)],
        mem: &[(ZP + 1, 0x01)],
        fin: &[("a", 0x09)],
        fmem: &[],
        cycles: 5,
        next: E + 2,
    },
    V {
        why: "PCE: an undefined opcode (0x33) is a 2-cycle NOP",
        code: &[0x33],
        entry: None,
        init: &[],
        mem: &[],
        fin: &[],
        fmem: &[],
        cycles: 2,
        next: E + 1,
    },
    V {
        why: "PCE: WAI's opcode (0xCB) is a NOP on the HuC6280",
        code: &[0xCB],
        entry: None,
        init: &[],
        mem: &[],
        fin: &[],
        fmem: &[],
        cycles: 2,
        next: E + 1,
    },
    V {
        why: "PCE: STP's opcode (0xDB) is a NOP on the HuC6280",
        code: &[0xDB],
        entry: None,
        init: &[],
        mem: &[],
        fin: &[],
        fmem: &[],
        cycles: 2,
        next: E + 1,
    },
];

static ENTRIES: &[V] = &[
    V {
        why: "HW: TIMER enters through 0xFFFA (MPR7), pushes ret and P with B clear, 8 cycles",
        code: &[],
        entry: Some(Entry::Timer),
        init: &[("pc", 0xE123), ("s", 0xFF), ("fd", 1)],
        mem: &[(0x1FFA, 0x00), (0x1FFB, 0xA0)],
        fin: &[("s", 0xFC), ("fi", 1), ("fd", 0)],
        fmem: &[(STK + 0xFF, 0xE1), (STK + 0xFE, 0x23), (STK + 0xFD, 0x08)],
        cycles: 8,
        next: 0xA000,
    },
    V {
        why: "HW: IRQ1 enters through 0xFFF8",
        code: &[],
        entry: Some(Entry::Irq),
        init: &[("pc", 0xE000), ("s", 0xFF)],
        mem: &[(0x1FF8, 0x00), (0x1FF9, 0xB0)],
        fin: &[("s", 0xFC)],
        fmem: &[],
        cycles: 8,
        next: 0xB000,
    },
    V {
        why: "HW: IRQ2 enters through 0xFFF6",
        code: &[],
        entry: Some(Entry::Irq2),
        init: &[("pc", 0xE000), ("s", 0xFF)],
        mem: &[(0x1FF6, 0x00), (0x1FF7, 0xC0)],
        fin: &[("s", 0xFC)],
        fmem: &[],
        cycles: 8,
        next: 0xC000,
    },
    V {
        why: "HW: NMI enters through 0xFFFC",
        code: &[],
        entry: Some(Entry::Nmi),
        init: &[("pc", 0xE000), ("s", 0xFF)],
        mem: &[(0x1FFC, 0x00), (0x1FFD, 0xD0)],
        fin: &[("s", 0xFC)],
        fmem: &[],
        cycles: 8,
        next: 0xD000,
    },
    V {
        why: "HW: RESET maps bank 0 at MPR7, selects the slow clock, reads 0xFFFE, no pushes",
        code: &[],
        entry: Some(Entry::Reset),
        init: &[("mpr7", 0x44), ("spd", 1), ("s", 0x55)],
        mem: &[(0x1FFE, 0x00), (0x1FFF, 0xE0)],
        fin: &[("mpr7", 0), ("spd", 0), ("s", 0x55), ("fi", 1)],
        fmem: &[],
        cycles: 8,
        next: 0xE000,
    },
];

struct Bus {
    mem: Vec<u8>,
    clock: u64,
}

struct Dev<'a> {
    bus: &'a RefCell<Bus>,
    map: &'a IoMap,
}

struct NoMem;

impl GuestMemory for NoMem {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        Err(Fault {
            addr,
            size: buf.len() as u32,
            write: false,
        })
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        Err(Fault {
            addr,
            size: data.len() as u32,
            write: true,
        })
    }
}

impl Devices for Dev<'_> {
    fn tick(&mut self, cycles: u64) {
        self.bus.borrow_mut().clock += cycles;
    }

    fn map(&self) -> &IoMap {
        self.map
    }

    fn io_read(
        &mut self,
        _m: &mut dyn GuestMemory,
        addr: u64,
        buf: &mut [u8],
    ) -> Result<(), Fault> {
        buf[0] = self.bus.borrow().mem[addr as usize & 0x1F_FFFF];
        Ok(())
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        self.bus.borrow_mut().mem[addr as usize & 0x1F_FFFF] = data[0];
        Ok(())
    }

    fn sync(
        &mut self,
        _s: &mut State,
        _m: &mut dyn GuestMemory,
        _n: u64,
    ) -> Result<Option<u64>, Error> {
        Ok(None)
    }
}

struct Intr;

impl Intrinsics for Intr {
    fn call(&mut self, name: &'static str, _args: &[u128]) -> Result<u128, Error> {
        match name {
            POLL => Ok(0),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

fn slot(name: &str) -> usize {
    regs::DECLS
        .iter()
        .position(|d| d.name == name)
        .unwrap_or_else(|| panic!("no slot {name}"))
}

/// Runs one vector; gives what differs, empty when it passes.
fn run(t: &V) -> String {
    let map = IoMap {
        ranges: Vec::new(),
        default: AddrClass::Device,
    };
    let mut opts = Options::new(map.clone());
    opts.variant = Variant::HuC6280;
    let bus = RefCell::new(Bus {
        mem: vec![0; 0x20_0000],
        clock: 0,
    });
    for &(a, b) in t.mem {
        bus.borrow_mut().mem[a as usize] = b;
    }
    let mut st = State::new(regs::DECLS.len());
    for (i, m) in MPRS.iter().enumerate() {
        st.regs[regs::MPR[i].index()] = u128::from(*m);
    }
    for &(k, val) in t.init {
        st.regs[slot(k)] = u128::from(val);
    }
    let want_regs: Vec<(usize, u128)> = t
        .fin
        .iter()
        .map(|&(k, val)| (slot(k), u128::from(val)))
        .collect();
    let mut bytes = [0u8; 8];
    bytes[..t.code.len()].copy_from_slice(t.code);
    let mut next = match t.entry {
        Some(e) => e.addr(),
        None => u64::from(PC),
    };
    for _ in 0..1000 {
        let l = match lift_bytes(&bytes, next, &opts) {
            Ok(l) => l,
            Err(e) => return format!("lift {next:#x}: {e}"),
        };
        let mut dev = Dev {
            bus: &bus,
            map: &map,
        };
        match interp::run_verified(&l.block, &mut st, &mut NoMem, &mut Intr, &mut dev) {
            Ok(o) => next = o.next,
            Err(e) => return format!("run {next:#x}: {e}"),
        }
        if t.entry.is_some() || next < HALF || next & 0xFFFF != u64::from(PC) || next >= ENTRY {
            break;
        }
    }
    let mut bad = String::new();
    if next != t.next {
        bad += &format!(" next={next:#x}/{:#x}", t.next);
    }
    for (i, w) in want_regs {
        if st.regs[i] != w {
            bad += &format!(" {}={:#x}/{w:#x}", regs::DECLS[i].name, st.regs[i]);
        }
    }
    let b = bus.borrow();
    for &(a, w) in t.fmem {
        if b.mem[a as usize] != w {
            bad += &format!(" mem[{a:#x}]={:#x}/{w:#x}", b.mem[a as usize]);
        }
    }
    if b.clock != t.cycles {
        bad += &format!(" cycles={}/{}", b.clock, t.cycles);
    }
    bad
}

#[test]
fn huc6280_vectors() {
    let mut failed = Vec::new();
    let all: Vec<&V> = VECTORS.iter().chain(ENTRIES.iter()).collect();
    for t in &all {
        let bad = run(t);
        if !bad.is_empty() {
            failed.push(format!("{}:{bad}", t.why));
        }
    }
    println!(
        "huc6280 vectors: {}/{} pass",
        all.len() - failed.len(),
        all.len()
    );
    for f in &failed {
        println!("  {f}");
    }
    assert!(failed.is_empty(), "{} vectors fail", failed.len());
}

#[test]
fn a_block_transfer_of_length_zero_moves_65536_bytes() {
    let t = V {
        why: "SW: a length of 0 is 65536",
        code: &[0x73, 0x00, 0x40, 0x00, 0x60, 0x00, 0x00],
        entry: None,
        init: &[
            ("mpr2", 0x10),
            ("mpr3", 0x18),
            ("mpr4", 0x11),
            ("mpr5", 0x19),
        ],
        mem: &[(0x2_0000, 1), (0x2_1FFF, 2)],
        fin: &[],
        fmem: &[(0x3_0000, 1), (0x3_1FFF, 2)],
        cycles: 17 + 6 * 65536,
        next: E + 7,
    };
    let _ = t.why;
    let bad = run_long(&t);
    assert!(bad.is_empty(), "{bad}");
}

fn run_long(t: &V) -> String {
    let map = IoMap {
        ranges: Vec::new(),
        default: AddrClass::Device,
    };
    let mut opts = Options::new(map.clone());
    opts.variant = Variant::HuC6280;
    let bus = RefCell::new(Bus {
        mem: vec![0; 0x20_0000],
        clock: 0,
    });
    for &(a, b) in t.mem {
        bus.borrow_mut().mem[a as usize] = b;
    }
    let mut st = State::new(regs::DECLS.len());
    for (i, m) in MPRS.iter().enumerate() {
        st.regs[regs::MPR[i].index()] = u128::from(*m);
    }
    for &(k, val) in t.init {
        st.regs[slot(k)] = u128::from(val);
    }
    let mut bytes = [0u8; 8];
    bytes[..t.code.len()].copy_from_slice(t.code);
    let mut blocks = std::collections::HashMap::new();
    let mut next = u64::from(PC);
    loop {
        let block = blocks
            .entry(next)
            .or_insert_with(|| lift_bytes(&bytes, next, &opts).expect("lifts").block);
        let mut dev = Dev {
            bus: &bus,
            map: &map,
        };
        next = interp::run_verified(block, &mut st, &mut NoMem, &mut Intr, &mut dev)
            .expect("runs")
            .next;
        if next < HALF || next & 0xFFFF != u64::from(PC) {
            break;
        }
    }
    let b = bus.borrow();
    let mut bad = String::new();
    if next != t.next {
        bad += &format!(" next={next:#x}");
    }
    for &(a, w) in t.fmem {
        if b.mem[a as usize] != w {
            bad += &format!(" mem[{a:#x}]={:#x}/{w:#x}", b.mem[a as usize]);
        }
    }
    if b.clock != t.cycles {
        bad += &format!(" cycles={}/{}", b.clock, t.cycles);
    }
    bad
}
