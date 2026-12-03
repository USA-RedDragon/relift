//! Known-answer vectors for the MMX, SSE and x87 templates, from this
//! machine's CPU through `kat/runner-fp.c`, which loads the x87, MMX and
//! SSE state of each record by FXRSTOR and stores it by FXSAVE and
//! FNSTENV. The files are `cpus/x86/tests/kat-fp/<class>.txt`.
//!
//! A line is fields separated by spaces, numbers in hexadecimal without
//! leading zeros:
//!
//! ```text
//! code r0..r7 eflags fcw fsw ftw mxcsr st xmm mem -> r0..r7 eflags signal fcw fsw ftw mxcsr fop fip fdp st xmm mem
//! ```
//!
//! `ftw` is the abridged tag word of FXSAVE (bit n set: physical register
//! n holds a value); `st` is ST(0) to ST(7) in FXSAVE order (relative to
//! TOP), 80 bits each, and `xmm` XMM0 to XMM7, both comma-separated. `fop`,
//! `fip` (as an offset from the instruction) and `fdp` are FNSTENV's.
//! After the arrow `st` and `xmm` are `=` when unchanged.
//! `mem` is the first [`mem_len`] bytes of the data page; after the arrow
//! it is `=` when unchanged.

use std::fmt::Write as _;
use std::io::Write as _;
use std::process::Stdio;

/// The data page the instructions address.
pub const MEM_BASE: u32 = 0x1000_0000;
/// The runner's record size for memory.
const RUNNER_MEM: usize = 1024;

/// The bytes of the data page given and compared for class `class`: an
/// FXSAVE image at [`OPERAND`] for `sse-state`.
pub fn mem_len(class: &str) -> usize {
    match class {
        "sse-state" => 576,
        "x87-ldst" => 128,
        _ => 64,
    }
}
/// ESP on entry.
const ESP: u32 = MEM_BASE + 0xF0;
/// The address memory operands use (`[disp32]`), 16-byte aligned.
pub const OPERAND: u32 = MEM_BASE + 0x10;
/// Where the runner loads the code.
const CODE_BASE: u32 = 0x2000_0000;
/// Vectors per form.
const PER_FORM: usize = 8;
/// Vectors per floating-point form.
const PER_FP_FORM: usize = 24;
/// Vectors per x87 remainder or transcendental form.
const PER_TRANS_FORM: usize = 1500;

/// A small deterministic generator (xorshift64*).
struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 >> 12;
        self.0 ^= self.0 << 25;
        self.0 ^= self.0 >> 27;
        self.0.wrapping_mul(0x2545_F491_4F6C_DD1D)
    }

    fn u32(&mut self) -> u32 {
        (self.next() >> 32) as u32
    }

    /// A byte biased to the edges saturation and compares turn on.
    fn byte(&mut self) -> u8 {
        match self.next() % 8 {
            0 => 0,
            1 => 0xFF,
            2 => 0x80,
            3 => 0x7F,
            4 => 1,
            _ => self.u32() as u8,
        }
    }

    /// A 128-bit value: random edge bytes, or a repeated element.
    fn vec(&mut self) -> u128 {
        let mut v = 0u128;
        match self.next() % 4 {
            0 => {
                let w = 1 << (self.next() % 4);
                let mut e = 0u128;
                for k in 0..w {
                    e |= u128::from(self.byte()) << (8 * k);
                }
                for k in 0..16 / w {
                    v |= e << (8 * w * k);
                }
            }
            _ => {
                for k in 0..16 {
                    v |= u128::from(self.byte()) << (8 * k);
                }
            }
        }
        v
    }

    /// A single-precision value biased to the edges: zeros, denormals, the
    /// smallest and largest normals, infinities, quiet and signaling NaNs,
    /// values a rounding mode or an integer conversion turns on.
    fn f32(&mut self) -> u32 {
        let s = (self.u32() & 1) << 31;
        let m = self.u32() & 0x007F_FFFF;
        s | match self.next() % 16 {
            0 => 0,
            1 => m.max(1),
            2 => 0x0080_0000 | (m & 0xF),
            3 => 0x7F7F_FFFF - (m & 0xF),
            4 => 0x7F80_0000,
            5 => 0x7FC0_0000 | (m & 0x3F_FFFF),
            6 => 0x7F80_0000 | (m & 0x3F_FFFF).max(1),
            7 => 0x3F80_0000 | (m & 0x7),
            8 => 0x4F00_0000 | (m & 0xFF),
            9 => 0x3F00_0000 | (m & 0x3),
            10 => (self.u32() % 0x3F) << 23 | m,
            11 => 0x0080_0000 - (m & 0x7).max(1),
            _ => self.u32() & 0x7FFF_FFFF,
        }
    }

    /// A double-precision value biased to the edges, as [`Rng::f32`].
    fn f64(&mut self) -> u64 {
        let s = (self.next() & 1) << 63;
        let m = self.next() & 0x000F_FFFF_FFFF_FFFF;
        s | match self.next() % 16 {
            0 => 0,
            1 => m.max(1),
            2 => 0x0010_0000_0000_0000 | (m & 0xF),
            3 => 0x7FEF_FFFF_FFFF_FFFF - (m & 0xF),
            4 => 0x7FF0_0000_0000_0000,
            5 => 0x7FF8_0000_0000_0000 | (m & 0x7_FFFF_FFFF_FFFF),
            6 => 0x7FF0_0000_0000_0000 | (m & 0x7_FFFF_FFFF_FFFF).max(1),
            7 => 0x3FF0_0000_0000_0000 | (m & 0x7),
            8 => 0x41E0_0000_0000_0000 | (m & 0x3FFFFF),
            9 => 0x3FE0_0000_0000_0000 | (m & 0x3),
            10 => (self.next() % 0x3FF) << 52 | m,
            11 => 0x0010_0000_0000_0000 - (m & 0x7).max(1),
            12 => 0x3690_0000_0000_0000 | m,
            _ => self.next() & 0x7FFF_FFFF_FFFF_FFFF,
        }
    }

    /// 128 bits of single (`w` 32) or double (`w` 64) lanes.
    fn fvec(&mut self, w: u32) -> u128 {
        let mut v = 0u128;
        if w == 32 {
            for k in 0..4 {
                v |= u128::from(self.f32()) << (32 * k);
            }
        } else {
            for k in 0..2 {
                v |= u128::from(self.f64()) << (64 * k);
            }
        }
        v
    }

    /// An 80-bit value biased to the edges: zeros, denormals and
    /// pseudo-denormals, the largest and smallest normals, infinities, quiet
    /// and signaling NaNs, unsupported encodings, small integers, values
    /// that round in each precision.
    fn f80(&mut self) -> u128 {
        let s = u128::from(self.u32() & 1) << 79;
        let m = self.next();
        let (e, sig): (u128, u64) = match self.next() % 16 {
            0 => (0, 0),
            1 => (0, m >> 1 | 1),
            2 => (0, m | 1 << 63),
            3 => (0x7FFE, m | 1 << 63),
            4 => (1, m | 1 << 63),
            5 => (0x7FFF, 1 << 63),
            6 => (0x7FFF, m | 3 << 62),
            7 => (0x7FFF, (m >> 2 | 1) | 1 << 63),
            8 => (u128::from(self.u32() % 0x7FFE + 1), m >> 1),
            9 => (
                0x3FFF + u128::from(self.u32() % 20),
                (m | 1 << 63) & !0xFFFF_FFFF,
            ),
            10 => (
                0x3FFF + u128::from(self.u32() % 64),
                (m | 1 << 63) & !((1 << (m % 64)) - 1),
            ),
            11 => (0x3FFF, 1 << 63 | (m & 0x7FF) << 11 | 0x400),
            12 => (0x3C01 - u128::from(self.u32() % 0x60), m | 1 << 63),
            13 => (0x407E + u128::from(self.u32() % 4), m | 1 << 63),
            _ => (0x3F00 + u128::from(self.u32() % 0x200), m | 1 << 63),
        };
        s | e << 64 | u128::from(sig)
    }

    /// A general-purpose register value.
    fn value(&mut self) -> u32 {
        match self.next() % 6 {
            0 => 0,
            1 => 0xFFFF_FFFF,
            2 => 0x8000_0000,
            3 => self.u32() & 0xFFFF,
            _ => self.u32(),
        }
    }
}

/// One instruction form: its bytes and `imm` immediate bytes drawn after.
pub struct Form {
    bytes: Vec<u8>,
    imm: usize,
}

/// The ModR/M forms of an opcode: two register forms and memory at
/// [`OPERAND`].
fn rm(pre: &[u8], op: &[u8], reg: u8, imm: usize, out: &mut Vec<Form>) {
    for m in [1u8, 6] {
        let mut b = pre.to_vec();
        b.extend_from_slice(op);
        b.push(0xC0 | (reg << 3) | m);
        out.push(Form { bytes: b, imm });
    }
    let mut b = pre.to_vec();
    b.extend_from_slice(op);
    b.push((reg << 3) | 5);
    b.extend_from_slice(&OPERAND.to_le_bytes());
    out.push(Form { bytes: b, imm });
}

/// The register forms only.
fn rr(pre: &[u8], op: &[u8], reg: u8, imm: usize, out: &mut Vec<Form>) {
    for m in [1u8, 6] {
        let mut b = pre.to_vec();
        b.extend_from_slice(op);
        b.push(0xC0 | (reg << 3) | m);
        out.push(Form { bytes: b, imm });
    }
}

/// The memory form only.
fn mm(pre: &[u8], op: &[u8], reg: u8, imm: usize, out: &mut Vec<Form>) {
    let mut b = pre.to_vec();
    b.extend_from_slice(op);
    b.push((reg << 3) | 5);
    b.extend_from_slice(&OPERAND.to_le_bytes());
    out.push(Form { bytes: b, imm });
}

/// The classes.
pub const CLASSES: &[&str] = &[
    "sse-int",
    "sse-move",
    "mmx",
    "sse-state",
    "sse-fp",
    "cmpxchg",
    "x87-arith",
    "x87-ldst",
    "x87-cmp",
    "x87-trans",
];

/// The forms of class `class`.
pub fn forms(class: &str) -> Option<Vec<Form>> {
    let mut f = Vec::new();
    match class {
        "sse-int" => {
            let ops: Vec<u8> = (0x60..=0x6D)
                .chain([0x74, 0x75, 0x76])
                .chain(0xD1..=0xD5)
                .chain(0xD8..=0xFE)
                .filter(|o| ![0xE6, 0xE7, 0xF7, 0xFF].contains(o))
                .collect();
            for op in ops {
                rm(&[0x66], &[0x0F, op], 2, 0, &mut f);
            }
            for pre in [0x66u8, 0xF2, 0xF3] {
                rm(&[pre], &[0x0F, 0x70], 3, 1, &mut f);
            }
            for reg in [2u8, 4, 6] {
                for op in [0x71u8, 0x72, 0x73] {
                    if !(op == 0x71 && reg == 4) || op != 0x73 {
                        rr(&[0x66], &[0x0F, op], reg, 1, &mut f);
                    }
                }
            }
            for reg in [3u8, 7] {
                rr(&[0x66], &[0x0F, 0x73], reg, 1, &mut f);
            }
            rm(&[0x66], &[0x0F, 0xC4], 2, 1, &mut f);
            rr(&[0x66], &[0x0F, 0xC5], 2, 1, &mut f);
            rr(&[0x66], &[0x0F, 0xD7], 2, 0, &mut f);
            for op in (0x00u8..=0x0B).chain([0x1C, 0x1D, 0x1E]) {
                rm(&[0x66], &[0x0F, 0x38, op], 2, 0, &mut f);
            }
            for op in (0x20u8..=0x25)
                .chain(0x30..=0x35)
                .chain([0x28, 0x29, 0x2B])
                .chain(0x37..=0x40)
            {
                rm(&[0x66], &[0x0F, 0x38, op], 2, 0, &mut f);
            }
            rm(&[0x66], &[0x0F, 0x3A, 0x0F], 2, 1, &mut f);
            rm(&[0x66], &[0x0F, 0x3A, 0x0E], 2, 1, &mut f);
            for op in [0x14u8, 0x15, 0x16] {
                rm(&[0x66], &[0x0F, 0x3A, op], 2, 1, &mut f);
            }
            for op in [0x20u8, 0x22] {
                rm(&[0x66], &[0x0F, 0x3A, op], 2, 1, &mut f);
            }
            for op in [0x10u8, 0x17, 0x41] {
                rm(&[0x66], &[0x0F, 0x38, op], 2, 0, &mut f);
            }
            mm(&[0x66], &[0x0F, 0x38, 0x2A], 2, 0, &mut f);
            rm(&[0x66], &[0x0F, 0x3A, 0x42], 2, 1, &mut f);
        }
        "sse-move" => {
            for (pre, op) in [
                (&[][..], 0x10u8),
                (&[][..], 0x11),
                (&[0x66][..], 0x10),
                (&[0x66][..], 0x11),
                (&[0xF3][..], 0x10),
                (&[0xF3][..], 0x11),
                (&[0xF2][..], 0x10),
                (&[0xF2][..], 0x11),
                (&[][..], 0x14),
                (&[][..], 0x15),
                (&[0x66][..], 0x14),
                (&[0x66][..], 0x15),
                (&[][..], 0x28),
                (&[][..], 0x29),
                (&[0x66][..], 0x28),
                (&[0x66][..], 0x29),
                (&[][..], 0x54),
                (&[][..], 0x55),
                (&[][..], 0x56),
                (&[][..], 0x57),
                (&[0x66][..], 0x54),
                (&[0x66][..], 0x57),
                (&[0x66][..], 0x6E),
                (&[0x66][..], 0x6F),
                (&[0xF3][..], 0x6F),
                (&[0x66][..], 0x7E),
                (&[0xF3][..], 0x7E),
                (&[0x66][..], 0x7F),
                (&[0xF3][..], 0x7F),
                (&[0x66][..], 0xD6),
                (&[0xF2][..], 0xF0),
            ] {
                rm(pre, &[0x0F, op], 2, 0, &mut f);
            }
            for (pre, op) in [
                (&[][..], 0x12u8),
                (&[][..], 0x16),
                (&[0x66][..], 0x12),
                (&[0x66][..], 0x16),
                (&[][..], 0x13),
                (&[][..], 0x17),
                (&[0x66][..], 0x13),
                (&[0x66][..], 0x17),
                (&[][..], 0x2B),
                (&[0x66][..], 0x2B),
                (&[0x66][..], 0xE7),
            ] {
                mm(pre, &[0x0F, op], 2, 0, &mut f);
            }
            rr(&[], &[0x0F, 0x12], 2, 0, &mut f);
            rr(&[], &[0x0F, 0x16], 2, 0, &mut f);
            rr(&[], &[0x0F, 0x50], 2, 0, &mut f);
            rr(&[0x66], &[0x0F, 0x50], 2, 0, &mut f);
            rm(&[], &[0x0F, 0xC6], 2, 1, &mut f);
            rm(&[0x66], &[0x0F, 0xC6], 2, 1, &mut f);
            rr(&[0x66], &[0x0F, 0xF7], 2, 0, &mut f);
            for op in [0x12u8, 0x16] {
                rm(&[0xF3], &[0x0F, op], 2, 0, &mut f);
            }
            rm(&[0xF2], &[0x0F, 0x12], 2, 0, &mut f);
        }
        "mmx" => {
            let ops: Vec<u8> = (0x60..=0x6B)
                .chain([0x74, 0x75, 0x76])
                .chain(0xD1..=0xD5)
                .chain(0xD8..=0xFE)
                .filter(|o| ![0xE6, 0xE7, 0xF7, 0xFF].contains(o))
                .collect();
            for op in ops {
                rm(&[], &[0x0F, op], 2, 0, &mut f);
            }
            for op in [0x6Eu8, 0x6F, 0x7E, 0x7F] {
                rm(&[], &[0x0F, op], 2, 0, &mut f);
            }
            rm(&[], &[0x0F, 0x70], 3, 1, &mut f);
            for (op, reg) in [
                (0x71u8, 2u8),
                (0x71, 4),
                (0x71, 6),
                (0x72, 2),
                (0x72, 4),
                (0x72, 6),
                (0x73, 2),
                (0x73, 6),
            ] {
                rr(&[], &[0x0F, op], reg, 1, &mut f);
            }
            rm(&[], &[0x0F, 0xC4], 2, 1, &mut f);
            rr(&[], &[0x0F, 0xC5], 2, 1, &mut f);
            rr(&[], &[0x0F, 0xD7], 2, 0, &mut f);
            for op in (0x00u8..=0x0B).chain([0x1C, 0x1D, 0x1E]) {
                rm(&[], &[0x0F, 0x38, op], 2, 0, &mut f);
            }
            rm(&[], &[0x0F, 0x3A, 0x0F], 2, 1, &mut f);
            rr(&[0xF2], &[0x0F, 0xD6], 2, 0, &mut f);
            rr(&[0xF3], &[0x0F, 0xD6], 2, 0, &mut f);
            f.push(Form {
                bytes: vec![0x0F, 0x77],
                imm: 0,
            });
        }
        "sse-fp" => {
            for pre in [&[][..], &[0x66], &[0xF3], &[0xF2]] {
                for op in [0x51u8, 0x58, 0x59, 0x5A, 0x5C, 0x5D, 0x5E, 0x5F] {
                    rm(pre, &[0x0F, op], 2, 0, &mut f);
                }
                rm(pre, &[0x0F, 0xC2], 2, 1, &mut f);
            }
            for pre in [&[][..], &[0x66]] {
                for op in [0x2Eu8, 0x2F] {
                    rm(pre, &[0x0F, op], 2, 0, &mut f);
                }
            }
            for pre in [&[][..], &[0x66], &[0xF3]] {
                rm(pre, &[0x0F, 0x5B], 2, 0, &mut f);
            }
            for pre in [&[0x66][..], &[0xF2], &[0xF3]] {
                rm(pre, &[0x0F, 0xE6], 2, 0, &mut f);
            }
            for pre in [&[0xF3][..], &[0xF2]] {
                rm(pre, &[0x0F, 0x2A], 2, 0, &mut f);
                rm(pre, &[0x0F, 0x2C], 2, 0, &mut f);
                rm(pre, &[0x0F, 0x2D], 2, 0, &mut f);
            }
            for pre in [&[0x66][..], &[0xF2]] {
                rm(pre, &[0x0F, 0x7C], 2, 0, &mut f);
                rm(pre, &[0x0F, 0x7D], 2, 0, &mut f);
                rm(pre, &[0x0F, 0xD0], 2, 0, &mut f);
            }
            for op in [0x08u8, 0x09, 0x0A, 0x0B, 0x40, 0x41] {
                rm(&[0x66], &[0x0F, 0x3A, op], 2, 1, &mut f);
            }
            for op in [0x14u8, 0x15] {
                rm(&[0x66], &[0x0F, 0x38, op], 2, 0, &mut f);
            }
            for op in [0x0Cu8, 0x0D, 0x17, 0x21] {
                rm(&[0x66], &[0x0F, 0x3A, op], 2, 1, &mut f);
            }
        }
        "x87-arith" => {
            for op in [0xD8u8, 0xDC, 0xDE] {
                for reg in 0..8u8 {
                    for sti in [0u8, 1, 3, 7] {
                        f.push(Form {
                            bytes: vec![op, 0xC0 | reg << 3 | sti],
                            imm: 0,
                        });
                    }
                }
            }
            for op in [0xD8u8, 0xDA, 0xDC, 0xDE] {
                for reg in [0u8, 1, 4, 5, 6, 7] {
                    mm(&[], &[op], reg, 0, &mut f);
                }
            }
            for m in [
                0xE0u8, 0xE1, 0xE8, 0xE9, 0xEA, 0xEB, 0xEC, 0xED, 0xEE, 0xFA, 0xFC,
            ] {
                f.push(Form {
                    bytes: vec![0xD9, m],
                    imm: 0,
                });
            }
        }
        "x87-ldst" => {
            f.push(Form {
                bytes: vec![0x9B],
                imm: 0,
            });
            for m in [0xC0u8, 0xC1, 0xC7, 0xC8, 0xC9, 0xCB, 0xD0, 0xF6, 0xF7] {
                f.push(Form {
                    bytes: vec![0xD9, m],
                    imm: 0,
                });
            }
            for m in [0xC0u8, 0xC3, 0xD0, 0xD1, 0xD7, 0xD8, 0xD9, 0xDF] {
                f.push(Form {
                    bytes: vec![0xDD, m],
                    imm: 0,
                });
            }
            for op in [0xDAu8, 0xDB] {
                for reg in 0..4u8 {
                    for sti in [1u8, 5] {
                        f.push(Form {
                            bytes: vec![op, 0xC0 | reg << 3 | sti],
                            imm: 0,
                        });
                    }
                }
            }
            f.push(Form {
                bytes: vec![0xDF, 0xC1],
                imm: 0,
            });
            f.push(Form {
                bytes: vec![0xDB, 0xE2],
                imm: 0,
            });
            f.push(Form {
                bytes: vec![0xDB, 0xE3],
                imm: 0,
            });
            f.push(Form {
                bytes: vec![0xDF, 0xE0],
                imm: 0,
            });
            for reg in [0u8, 2, 3, 4, 5, 6, 7] {
                mm(&[], &[0xD9], reg, 0, &mut f);
            }
            for reg in [0u8, 1, 2, 3, 5, 7] {
                mm(&[], &[0xDB], reg, 0, &mut f);
            }
            for reg in [0u8, 1, 2, 3, 4, 6, 7] {
                mm(&[], &[0xDD], reg, 0, &mut f);
            }
            for reg in [0u8, 1, 2, 3, 5, 7] {
                mm(&[], &[0xDF], reg, 0, &mut f);
            }
        }
        "x87-trans" => {
            for m in [0xF5u8, 0xF8, 0xFD, 0xF4, 0xF0, 0xF1, 0xF3, 0xF9] {
                f.push(Form {
                    bytes: vec![0xD9, m],
                    imm: 0,
                });
            }
            mm(&[], &[0xDF], 4, 0, &mut f);
            mm(&[], &[0xDF], 6, 0, &mut f);
            for m in [0xFEu8, 0xFF, 0xFB, 0xF2] {
                f.push(Form {
                    bytes: vec![0xD9, m],
                    imm: 0,
                });
            }
        }
        "x87-cmp" => {
            for (op, regs) in [
                (0xD8u8, [2u8, 3]),
                (0xDD, [4, 5]),
                (0xDB, [5, 6]),
                (0xDF, [5, 6]),
            ] {
                for reg in regs {
                    for sti in [0u8, 1, 3, 7] {
                        f.push(Form {
                            bytes: vec![op, 0xC0 | reg << 3 | sti],
                            imm: 0,
                        });
                    }
                }
            }
            for (op, m) in [(0xDAu8, 0xE9u8), (0xDE, 0xD9), (0xD9, 0xE4), (0xD9, 0xE5)] {
                f.push(Form {
                    bytes: vec![op, m],
                    imm: 0,
                });
            }
            for op in [0xD8u8, 0xDA, 0xDC, 0xDE] {
                for reg in [2u8, 3] {
                    mm(&[], &[op], reg, 0, &mut f);
                }
            }
        }
        "cmpxchg" => {
            mm(&[], &[0x0F, 0xC7], 1, 0, &mut f);
            mm(&[0xF0], &[0x0F, 0xC7], 1, 0, &mut f);
            for (pre, reg) in [
                (&[][..], 6u8),
                (&[0x66][..], 6),
                (&[0xF3][..], 6),
                (&[][..], 7),
            ] {
                mm(pre, &[0x0F, 0xC7], reg, 0, &mut f);
            }
        }
        "sse-state" => {
            for reg in [0u8, 1, 2, 3] {
                mm(&[], &[0x0F, 0xAE], reg, 0, &mut f);
            }
            mm(&[], &[0x0F, 0xAE], 7, 0, &mut f);
            mm(&[0x66], &[0x0F, 0xAE], 7, 0, &mut f);
            for m in [0xE8u8, 0xF0, 0xF8] {
                f.push(Form {
                    bytes: vec![0x0F, 0xAE, m],
                    imm: 0,
                });
            }
        }
        _ => return None,
    }
    Some(f)
}

/// The machine state a record gives and the runner gives back.
#[derive(Clone)]
struct Fx {
    fcw: u16,
    fsw: u16,
    ftw: u8,
    mxcsr: u32,
    st: [u128; 8],
    xmm: [u128; 8],
}

impl Fx {
    fn image(&self) -> [u8; 512] {
        let mut b = [0u8; 512];
        b[0..2].copy_from_slice(&self.fcw.to_le_bytes());
        b[2..4].copy_from_slice(&self.fsw.to_le_bytes());
        b[4] = self.ftw;
        b[24..28].copy_from_slice(&self.mxcsr.to_le_bytes());
        for i in 0..8 {
            b[32 + 16 * i..48 + 16 * i].copy_from_slice(&self.st[i].to_le_bytes());
            b[160 + 16 * i..176 + 16 * i].copy_from_slice(&self.xmm[i].to_le_bytes());
        }
        b
    }

    fn of(b: &[u8]) -> Fx {
        let u128_at = |o: usize| {
            let mut x = [0u8; 16];
            x.copy_from_slice(&b[o..o + 16]);
            u128::from_le_bytes(x)
        };
        let mut st = [0u128; 8];
        let mut xmm = [0u128; 8];
        for i in 0..8 {
            st[i] = u128_at(32 + 16 * i) & ((1u128 << 80) - 1);
            xmm[i] = u128_at(160 + 16 * i);
        }
        Fx {
            fcw: u16::from_le_bytes([b[0], b[1]]),
            fsw: u16::from_le_bytes([b[2], b[3]]),
            ftw: b[4],
            mxcsr: u32::from_le_bytes([b[24], b[25], b[26], b[27]]),
            st,
            xmm,
        }
    }

    fn text(&self) -> String {
        let st: Vec<String> = self.st.iter().map(|x| format!("{x:x}")).collect();
        let xmm: Vec<String> = self.xmm.iter().map(|x| format!("{x:x}")).collect();
        format!(
            "{:x} {:x} {:x} {:x} {} {}",
            self.fcw,
            self.fsw,
            self.ftw,
            self.mxcsr,
            st.join(","),
            xmm.join(",")
        )
    }
}

/// The lane width the SSE floating-point form `code` works on: double
/// with a 66 or F2 prefix, or for the odd opcodes of 0F 3A (ROUNDPD,
/// ROUNDSD, DPPD).
fn lanes(code: &[u8]) -> u32 {
    if let Some(i) = code.windows(2).position(|w| w == [0x0F, 0x3A]) {
        return if code.get(i + 2).is_some_and(|op| op & 1 == 1) {
            64
        } else {
            32
        };
    }
    if matches!(code.first(), Some(0x66 | 0xF2)) {
        64
    } else {
        32
    }
}

/// The memory operand of x87 form `code`: the width of its floating-point
/// value, or minus that of its integer, 0 for none or another kind.
fn x87_mem(code: &[u8]) -> i32 {
    let (Some(op), Some(m)) = (code.first(), code.get(1)) else {
        return 0;
    };
    if m >> 6 == 3 {
        return 0;
    }
    let reg = m >> 3 & 7;
    match (op, reg) {
        (0xD8 | 0xD9, _) => 32,
        (0xDC | 0xDD, _) => 64,
        (0xDB, 5 | 7) => 80,
        (0xDA | 0xDB, _) => -32,
        (0xDF, 5 | 7) => -64,
        (0xDF, 4) => 1,
        (0xDE | 0xDF, _) => -16,
        _ => 0,
    }
}

/// A random MXCSR: every rounding mode, DAZ and FTZ, all exceptions
/// masked but now and then one or all unmasked, a few flags already set.
fn mxcsr(rng: &mut Rng) -> u32 {
    let mut m = 0x1F80 | (rng.u32() & 0x6000) | (rng.u32() & 0x8040);
    match rng.next() % 16 {
        0 => m &= !(0x80 << (rng.next() % 6)),
        1 => m &= !0x1F80,
        _ => {}
    }
    if rng.next().is_multiple_of(4) {
        m |= rng.u32() & 0x3F;
    }
    m
}

/// The input state of a vector of class `class`.
fn state(class: &str, rng: &mut Rng, code: &[u8]) -> Fx {
    let mut fx = Fx {
        fcw: 0x037F,
        fsw: 0,
        ftw: 0,
        mxcsr: 0x1F80,
        st: [0; 8],
        xmm: [0; 8],
    };
    if class.starts_with("x87") {
        for v in &mut fx.st {
            *v = rng.f80();
        }
        fx.fsw = ((rng.u32() & 7) << 11) as u16 | (rng.u32() & 0x4700) as u16;
        if rng.next().is_multiple_of(4) {
            fx.fsw |= (rng.u32() & 0x3F) as u16;
        }
        fx.ftw = if rng.next().is_multiple_of(3) {
            rng.u32() as u8
        } else {
            0xFF
        };
        fx.fcw = 0x037F & !0x0F00 | (rng.u32() & 0x0F00) as u16;
        if rng.next().is_multiple_of(32) {
            fx.fcw &= !0x3F;
        }
        for x in &mut fx.xmm {
            *x = rng.vec();
        }
    } else if class == "sse-fp" {
        let w = lanes(code);
        for x in &mut fx.xmm {
            *x = if rng.next().is_multiple_of(8) {
                rng.vec()
            } else {
                rng.fvec(w)
            };
        }
        fx.mxcsr = mxcsr(rng);
    } else if class != "mmx" {
        for x in &mut fx.xmm {
            *x = rng.vec();
        }
    } else {
        fx.ftw = rng.u32() as u8;
        fx.fsw = ((rng.u32() & 7) << 11) as u16;
        for s in &mut fx.st {
            *s = (rng.vec() & u128::from(u64::MAX)) | (u128::from(rng.u32() as u16) << 64);
        }
    }
    fx
}

/// Runs class `class` through `runner` and gives the vector file.
///
/// # Errors
///
/// The runner fails or answers short, or the class is unknown.
pub fn run(
    runner: &str,
    class: &str,
    len_of: &dyn Fn(&[u8]) -> Option<usize>,
) -> Result<String, String> {
    let forms = forms(class).ok_or_else(|| format!("no class {class}"))?;
    let mut rng = Rng(0x9E37_79B9_7F4A_7C15
        ^ class
            .bytes()
            .fold(0u64, |a, b| a.rotate_left(5) ^ u64::from(b)));
    let mut recs = Vec::new();
    let mut input = Vec::new();
    for fm in &forms {
        let per = if class == "x87-trans" {
            PER_TRANS_FORM
        } else if class == "sse-fp" || class.starts_with("x87") {
            PER_FP_FORM
        } else {
            PER_FORM
        };
        for _ in 0..per {
            let mut code = fm.bytes.clone();
            for _ in 0..fm.imm {
                code.push(rng.u32() as u8);
            }
            if let Some(len) = len_of(&code)
                && len != code.len()
            {
                return Err(format!("{code:02x?}: the lifter says {len} bytes"));
            }
            let mut regs = [0u32; 8];
            for r in &mut regs {
                *r = rng.value();
            }
            regs[4] = ESP;
            regs[7] = OPERAND;
            let flags = (rng.u32() & 0x8D5) | 0x202;
            let fx = state(class, &mut rng, &code);
            let n = mem_len(class);
            let mut mem = vec![0u8; n];
            for b in &mut mem {
                *b = rng.byte();
            }
            if class == "sse-fp" {
                let o = (OPERAND - MEM_BASE) as usize;
                let v = rng.fvec(lanes(&code));
                mem[o..o + 16].copy_from_slice(&v.to_le_bytes());
            }
            if class.starts_with("x87") {
                let o = (OPERAND - MEM_BASE) as usize;
                let v: u128 = match x87_mem(&code) {
                    32 => u128::from(rng.f32()),
                    64 => u128::from(rng.f64()),
                    80 => rng.f80(),
                    -16 => u128::from(rng.value() as u16),
                    -32 => u128::from(rng.value()),
                    -64 => u128::from(rng.value()) | u128::from(rng.value()) << 32,
                    1 => {
                        let mut v = 0u128;
                        for k in 0..18 {
                            let d = if rng.next().is_multiple_of(16) {
                                rng.u32() % 16
                            } else {
                                rng.u32() % 10
                            };
                            v |= u128::from(d) << (4 * k);
                        }
                        if rng.next().is_multiple_of(3) {
                            v &= (1u128 << (4 * (rng.u32() % 18))) - 1;
                        }
                        let sign = match rng.next() % 4 {
                            0 => u128::from(rng.u32() as u8),
                            1 => 0x80,
                            _ => 0,
                        };
                        v | sign << 72
                    }
                    _ => rng.vec(),
                };
                mem[o..o + 16].copy_from_slice(&v.to_le_bytes());
            }
            if class == "cmpxchg" && rng.next().is_multiple_of(2) {
                let o = (OPERAND - MEM_BASE) as usize;
                mem[o..o + 4].copy_from_slice(&regs[0].to_le_bytes());
                mem[o + 4..o + 8].copy_from_slice(&regs[2].to_le_bytes());
            }
            if class == "sse-state" {
                let o = (OPERAND - MEM_BASE) as usize;
                if rng.next().is_multiple_of(2) {
                    let mx = 0x1F80 ^ (rng.u32() & 0xE07F);
                    mem[o..o + 4].copy_from_slice(&mx.to_le_bytes());
                }
                if !rng.next().is_multiple_of(4) {
                    let mx = 0x1F80 ^ (rng.u32() & 0xE07F);
                    mem[o + 24..o + 28].copy_from_slice(&mx.to_le_bytes());
                }
                if rng.next().is_multiple_of(2) {
                    for b in &mut mem[o + 32..o + 160] {
                        *b = 0;
                    }
                    for k in 0..8 {
                        let v = rng.vec() & ((1u128 << 80) - 1);
                        mem[o + 32 + 16 * k..o + 42 + 16 * k]
                            .copy_from_slice(&v.to_le_bytes()[..10]);
                    }
                }
            }
            let mut c16 = [0u8; 16];
            c16[..code.len()].copy_from_slice(&code);
            input.extend_from_slice(&c16);
            input.extend_from_slice(&(code.len() as u32).to_le_bytes());
            for r in regs {
                input.extend_from_slice(&r.to_le_bytes());
            }
            input.extend_from_slice(&flags.to_le_bytes());
            input.extend_from_slice(&fx.image());
            input.extend_from_slice(&mem);
            input.extend_from_slice(&vec![0u8; RUNNER_MEM - n]);
            recs.push((code, regs, flags, fx, mem));
        }
    }
    let mut child = relift_proc::command(runner)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .map_err(|e| format!("{runner}: {e}"))?;
    let mut stdin = child.stdin.take().ok_or("no stdin")?;
    let writer = std::thread::spawn(move || stdin.write_all(&input));
    let out = child.wait_with_output().map_err(|e| e.to_string())?;
    let _ = writer.join();
    let rec = 40 + 512 + 28 + RUNNER_MEM;
    if out.stdout.len() != recs.len() * rec {
        return Err(format!(
            "{} answers for {} records ({})",
            out.stdout.len() / rec,
            recs.len(),
            out.status
        ));
    }
    let cpu = std::fs::read_to_string("/proc/cpuinfo")
        .ok()
        .and_then(|t| {
            t.lines()
                .find(|l| l.starts_with("model name"))
                .and_then(|l| l.split_once(':'))
                .map(|(_, v)| v.trim().to_string())
        })
        .unwrap_or_else(|| "an unknown CPU".into());
    let mut text = format!(
        "# {class}: {} vectors from {cpu} (relift-cpu-x86-gen kat)\n",
        recs.len()
    );
    let hex = |b: &[u8]| b.iter().map(|x| format!("{x:02x}")).collect::<String>();
    for (i, (code, regs, flags, fx, mem)) in recs.iter().enumerate() {
        let o = &out.stdout[i * rec..(i + 1) * rec];
        let w = |k: usize| u32::from_le_bytes([o[4 * k], o[4 * k + 1], o[4 * k + 2], o[4 * k + 3]]);
        let after = &o[40 + 512 + 28..40 + 512 + 28 + RUNNER_MEM];
        let n = mem.len();
        if after[n..].iter().any(|b| *b != 0) {
            return Err(format!("{code:02x?} wrote past the compared memory"));
        }
        let ofx = Fx::of(&o[40..552]);
        let env = &o[552..580];
        let e32 = |k: usize| u32::from_le_bytes([env[k], env[k + 1], env[k + 2], env[k + 3]]);
        let fop = (e32(16) >> 16) & 0x7FF;
        let fip = e32(12).wrapping_sub(CODE_BASE);
        let fdp = e32(20);
        let _ = write!(text, "{} ", hex(code));
        for r in regs {
            let _ = write!(text, "{r:x} ");
        }
        let _ = write!(text, "{flags:x} {} {} ->", fx.text(), hex(mem));
        for k in 0..8 {
            let _ = write!(text, " {:x}", w(k));
        }
        let m = if after[..n] == mem[..] {
            "=".to_string()
        } else {
            hex(&after[..n])
        };
        let list = |v: &[u128; 8], was: &[u128; 8]| {
            if v == was {
                return "=".to_string();
            }
            let l: Vec<String> = v.iter().map(|x| format!("{x:x}")).collect();
            l.join(",")
        };
        let st = list(&ofx.st, &fx.st);
        let xmm = list(&ofx.xmm, &fx.xmm);
        let _ = writeln!(
            text,
            " {:x} {:x} {:x} {:x} {:x} {:x} {fop:x} {fip:x} {fdp:x} {st} {xmm} {m}",
            w(8),
            w(9),
            ofx.fcw,
            ofx.fsw,
            ofx.ftw,
            ofx.mxcsr,
        );
    }
    Ok(text)
}
