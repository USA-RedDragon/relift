//! Known-answer vectors for the AVX and AVX2 templates, from this
//! machine's CPU through `kat/runner-avx.c`, which loads the x87, SSE and
//! AVX state of each record by XRSTOR and stores it by FXSAVE, XSAVE and
//! FNSTENV. The files are `cpus/x86/tests/kat-avx/<class>.txt`.
//!
//! A line is that of `kat_fp.rs` with the upper halves of YMM0 to YMM7
//! after `xmm` on both sides:
//!
//! ```text
//! code r0..r7 eflags fcw fsw ftw mxcsr st xmm ymmh mem -> r0..r7 eflags signal fcw fsw ftw mxcsr fop fip fdp st xmm ymmh mem
//! ```
//!
//! `ymmh` is comma-separated, bits 255 to 128 of each register, and `=`
//! after the arrow when unchanged.

use std::fmt::Write as _;
use std::io::Write as _;
use std::process::Stdio;

/// The bytes given and compared: the last 64 of the runner's one data page
/// (at 1000_0000H), so the page after them is unmapped and an access past
/// them faults (the masked stores' forms reach into it).
pub const MEM_BASE: u32 = 0x1000_0FC0;
/// The bytes of it given and compared.
pub const MEM: usize = 64;
/// The runner's record size for memory.
const RUNNER_MEM: usize = 64;
/// ESP on entry (no form here uses the stack).
const ESP: u32 = MEM_BASE + 0x20;
/// The address memory operands use (`[disp32]`), 32-byte aligned and
/// ending at the page's end.
pub const OPERAND: u32 = MEM_BASE + 0x20;
/// A memory operand whose second half is on the unmapped page.
pub const STRADDLE: u32 = MEM_BASE + 0x30;
/// Where the runner loads the code.
const CODE_BASE: u32 = 0x2000_0000;
/// Vectors per form.
const PER_FORM: usize = 6;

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
            5 => (self.next() % 40) as u8,
            _ => self.u32() as u8,
        }
    }

    /// A 128-bit value: random edge bytes, or a repeated element.
    fn vec(&mut self) -> u128 {
        let mut v = 0u128;
        if self.next().is_multiple_of(4) {
            let w = 1 << (self.next() % 4);
            let mut e = 0u128;
            for k in 0..w {
                e |= u128::from(self.byte()) << (8 * k);
            }
            for k in 0..16 / w {
                v |= e << (8 * w * k);
            }
        } else {
            for k in 0..16 {
                v |= u128::from(self.byte()) << (8 * k);
            }
        }
        v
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

impl Form {
    /// The bytes and the number of immediate bytes drawn after them.
    pub fn parts(&self) -> (&[u8], usize) {
        (&self.bytes, self.imm)
    }
}

/// One instruction form: its bytes and `imm` immediate bytes drawn after.
pub struct Form {
    bytes: Vec<u8>,
    imm: usize,
}

/// A VEX prefix of IA-32 code (R, X and B clear): the two-byte one for map
/// 0F with W0, else the three-byte one.
fn vex(map: u8, w: bool, l: bool, v: u8, pp: u8) -> Vec<u8> {
    let p = (u8::from(w) << 7) | ((!v & 15) << 3) | (u8::from(l) << 2) | pp;
    if map == 1 && !w {
        vec![0xC5, 0x80 | (p & 0x7F)]
    } else {
        vec![0xC4, 0xE0 | map, p]
    }
}

/// Which ModR/M forms to make.
#[derive(Clone, Copy, PartialEq)]
enum Rm {
    /// Two register forms and memory at [`OPERAND`].
    Both,
    /// The register forms.
    Reg,
    /// The memory form.
    Mem,
}

/// The VEX fields of a form: map, VEX.pp, W, L and the XMM register vvvv
/// names.
#[derive(Clone, Copy)]
struct P(u8, u8, bool, bool, u8);

/// The forms of VEX opcode `op` with prefix fields `p` and ModR/M.reg
/// `reg`.
fn vx(p: P, op: u8, reg: u8, imm: usize, rm: Rm, out: &mut Vec<Form>) {
    let P(map, pp, w, l, v) = p;
    let pre = vex(map, w, l, v, pp);
    if rm != Rm::Mem {
        for m in [1u8, 6] {
            let mut b = pre.clone();
            b.push(op);
            b.push(0xC0 | (reg << 3) | m);
            out.push(Form { bytes: b, imm });
        }
    }
    if rm != Rm::Reg {
        let mut b = pre;
        b.push(op);
        b.push((reg << 3) | 5);
        b.extend_from_slice(&OPERAND.to_le_bytes());
        out.push(Form { bytes: b, imm });
    }
}

/// The memory form of VEX opcode `op` with prefix fields `p` at `addr`,
/// `n` times (more vectors for the forms whose outcome turns on the mask).
fn vx_at(p: P, op: u8, reg: u8, addr: u32, n: usize, out: &mut Vec<Form>) {
    let P(map, pp, w, l, v) = p;
    let mut b = vex(map, w, l, v, pp);
    b.push(op);
    b.push((reg << 3) | 5);
    b.extend_from_slice(&addr.to_le_bytes());
    for _ in 0..n {
        out.push(Form {
            bytes: b.clone(),
            imm: 0,
        });
    }
}

/// The classes.
pub const CLASSES: &[&str] = &[
    "avx-int",
    "avx-move",
    "avx-mask",
    "avx-fma",
    "sse42-str",
    "x87-env",
];

/// The forms of class `class`.
pub fn forms(class: &str) -> Option<Vec<Form>> {
    let mut f = Vec::new();
    let both = [false, true];
    match class {
        "avx-int" => {
            let ops: Vec<u8> = (0x60..=0x6D)
                .chain([0x74, 0x75, 0x76])
                .chain(0xD1..=0xD5)
                .chain(0xD8..=0xFE)
                .filter(|o| ![0xD6, 0xE6, 0xE7, 0xF7, 0xFF].contains(o))
                .collect();
            for l in both {
                for &op in &ops {
                    vx(P(1, 1, false, l, 3), op, 2, 0, Rm::Both, &mut f);
                }
                for pp in 1..4u8 {
                    vx(P(1, pp, false, l, 0), 0x70, 2, 1, Rm::Both, &mut f);
                }
                for (op, reg) in [
                    (0x71u8, 2u8),
                    (0x71, 4),
                    (0x71, 6),
                    (0x72, 2),
                    (0x72, 4),
                    (0x72, 6),
                    (0x73, 2),
                    (0x73, 3),
                    (0x73, 6),
                    (0x73, 7),
                ] {
                    vx(P(1, 1, false, l, 3), op, reg, 1, Rm::Reg, &mut f);
                }
                vx(P(1, 1, false, l, 0), 0xD7, 2, 0, Rm::Reg, &mut f);
                for op in (0x00u8..=0x0B).chain([0x17, 0x1C, 0x1D, 0x1E]) {
                    let v = if (0x1C..=0x1E).contains(&op) || op == 0x17 {
                        0
                    } else {
                        3
                    };
                    vx(P(2, 1, false, l, v), op, 2, 0, Rm::Both, &mut f);
                }
                for op in (0x20u8..=0x25).chain(0x30..=0x35) {
                    vx(P(2, 1, false, l, 0), op, 2, 0, Rm::Both, &mut f);
                }
                for op in [0x28u8, 0x29, 0x2B, 0x36].into_iter().chain(0x37..=0x40) {
                    vx(P(2, 1, false, l, 3), op, 2, 0, Rm::Both, &mut f);
                }
                for w in both {
                    for op in [0x45u8, 0x47] {
                        vx(P(2, 1, w, l, 3), op, 2, 0, Rm::Both, &mut f);
                    }
                }
                vx(P(2, 1, false, l, 3), 0x46, 2, 0, Rm::Both, &mut f);
                for op in [0x58u8, 0x59, 0x78, 0x79] {
                    vx(P(2, 1, false, l, 0), op, 2, 0, Rm::Both, &mut f);
                }
                vx(P(3, 1, false, l, 3), 0x0F, 2, 1, Rm::Both, &mut f);
                vx(P(3, 1, false, l, 3), 0x0E, 2, 1, Rm::Both, &mut f);
                vx(P(3, 1, false, l, 3), 0x02, 2, 1, Rm::Both, &mut f);
                vx(P(3, 1, false, l, 3), 0x4C, 2, 1, Rm::Both, &mut f);
            }
            vx(P(1, 1, false, false, 3), 0xC4, 2, 1, Rm::Both, &mut f);
            vx(P(1, 1, false, false, 0), 0xC5, 2, 1, Rm::Reg, &mut f);
            vx(P(2, 1, false, false, 0), 0x41, 2, 0, Rm::Both, &mut f);
            for op in [0x14u8, 0x15, 0x16] {
                vx(P(3, 1, false, false, 0), op, 2, 1, Rm::Both, &mut f);
            }
            vx(P(3, 1, false, false, 3), 0x20, 2, 1, Rm::Both, &mut f);
            vx(P(3, 1, false, false, 3), 0x22, 2, 1, Rm::Both, &mut f);
            vx(P(3, 1, true, true, 0), 0x00, 2, 1, Rm::Both, &mut f);
            vx(P(3, 1, false, true, 3), 0x46, 2, 1, Rm::Both, &mut f);
            vx(P(3, 1, false, true, 3), 0x38, 2, 1, Rm::Both, &mut f);
            vx(P(3, 1, false, true, 0), 0x39, 2, 1, Rm::Both, &mut f);
            vx(P(2, 1, false, true, 0), 0x5A, 2, 0, Rm::Mem, &mut f);
        }
        "avx-move" => {
            for l in both {
                for (pp, op, v) in [
                    (0u8, 0x10u8, 0u8),
                    (0, 0x11, 0),
                    (1, 0x10, 0),
                    (1, 0x11, 0),
                    (0, 0x14, 3),
                    (0, 0x15, 3),
                    (1, 0x14, 3),
                    (1, 0x15, 3),
                    (0, 0x28, 0),
                    (0, 0x29, 0),
                    (1, 0x28, 0),
                    (1, 0x29, 0),
                    (0, 0x54, 3),
                    (0, 0x55, 3),
                    (0, 0x56, 3),
                    (0, 0x57, 3),
                    (1, 0x54, 3),
                    (1, 0x55, 3),
                    (1, 0x56, 3),
                    (1, 0x57, 3),
                    (1, 0x6F, 0),
                    (2, 0x6F, 0),
                    (1, 0x7F, 0),
                    (2, 0x7F, 0),
                    (2, 0x12, 0),
                    (2, 0x16, 0),
                    (3, 0x12, 0),
                    (0, 0x50, 0),
                    (1, 0x50, 0),
                ] {
                    let rm = if op == 0x50 { Rm::Reg } else { Rm::Both };
                    vx(P(1, pp, false, l, v), op, 2, 0, rm, &mut f);
                }
                for (pp, op) in [(0u8, 0x2Bu8), (1, 0x2B), (1, 0xE7)] {
                    vx(P(1, pp, false, l, 0), op, 2, 0, Rm::Mem, &mut f);
                }
                vx(P(1, 0, false, l, 3), 0xC6, 2, 1, Rm::Both, &mut f);
                vx(P(1, 1, false, l, 3), 0xC6, 2, 1, Rm::Both, &mut f);
                vx(P(2, 1, false, l, 0), 0x2A, 2, 0, Rm::Mem, &mut f);
                for op in [0x0Cu8, 0x0D] {
                    vx(P(2, 1, false, l, 3), op, 2, 0, Rm::Both, &mut f);
                }
                for op in [0x0Eu8, 0x0F] {
                    vx(P(2, 1, false, l, 0), op, 2, 0, Rm::Both, &mut f);
                }
                vx(P(2, 1, false, l, 0), 0x18, 2, 0, Rm::Both, &mut f);
                for op in [0x2Cu8, 0x2D, 0x2E, 0x2F, 0x8C, 0x8E] {
                    vx(P(2, 1, false, l, 3), op, 2, 0, Rm::Mem, &mut f);
                }
                for w in both {
                    vx(P(2, 1, w, l, 3), 0x8C, 2, 0, Rm::Mem, &mut f);
                    vx(P(2, 1, w, l, 3), 0x8E, 2, 0, Rm::Mem, &mut f);
                }
                for op in [0x04u8, 0x05] {
                    vx(P(3, 1, false, l, 0), op, 2, 1, Rm::Both, &mut f);
                }
                for op in [0x0Cu8, 0x0D] {
                    vx(P(3, 1, false, l, 3), op, 2, 1, Rm::Both, &mut f);
                }
                for op in [0x4Au8, 0x4B] {
                    vx(P(3, 1, false, l, 3), op, 2, 1, Rm::Both, &mut f);
                }
            }
            for (pp, op) in [(1u8, 0x6Eu8), (1, 0x7E), (2, 0x7E), (1, 0xD6)] {
                vx(P(1, pp, false, false, 0), op, 2, 0, Rm::Both, &mut f);
            }
            for (pp, op) in [(2u8, 0x10u8), (2, 0x11), (3, 0x10), (3, 0x11)] {
                vx(P(1, pp, false, false, 3), op, 2, 0, Rm::Reg, &mut f);
                vx(P(1, pp, false, false, 0), op, 2, 0, Rm::Mem, &mut f);
            }
            for (pp, op) in [(0u8, 0x12u8), (0, 0x16), (1, 0x12), (1, 0x16)] {
                vx(P(1, pp, false, false, 3), op, 2, 0, Rm::Mem, &mut f);
            }
            for (pp, op) in [(0u8, 0x13u8), (0, 0x17), (1, 0x13), (1, 0x17)] {
                vx(P(1, pp, false, false, 0), op, 2, 0, Rm::Mem, &mut f);
            }
            vx(P(1, 0, false, false, 3), 0x12, 2, 0, Rm::Reg, &mut f);
            vx(P(1, 0, false, false, 3), 0x16, 2, 0, Rm::Reg, &mut f);
            vx(P(1, 1, false, false, 0), 0xF7, 2, 0, Rm::Reg, &mut f);
            vx(P(2, 1, false, true, 0), 0x19, 2, 0, Rm::Both, &mut f);
            vx(P(2, 1, false, true, 0), 0x1A, 2, 0, Rm::Mem, &mut f);
            vx(P(3, 1, false, true, 3), 0x06, 2, 1, Rm::Both, &mut f);
            vx(P(3, 1, false, true, 3), 0x18, 2, 1, Rm::Both, &mut f);
            vx(P(3, 1, false, true, 0), 0x19, 2, 1, Rm::Both, &mut f);
            vx(P(3, 1, true, true, 0), 0x01, 2, 1, Rm::Both, &mut f);
            vx(P(2, 1, false, true, 3), 0x16, 2, 0, Rm::Both, &mut f);
            for l in both {
                f.push(Form {
                    bytes: vex(1, false, l, 0, 0).into_iter().chain([0x77]).collect(),
                    imm: 0,
                });
            }
        }
        "avx-mask" => {
            for l in both {
                for (op, w) in [
                    (0x2Cu8, false),
                    (0x2D, false),
                    (0x2E, false),
                    (0x2F, false),
                    (0x8C, false),
                    (0x8C, true),
                    (0x8E, false),
                    (0x8E, true),
                ] {
                    let p = P(2, 1, w, l, 3);
                    vx_at(p, op, 2, OPERAND, 1, &mut f);
                    vx_at(p, op, 2, STRADDLE, 4, &mut f);
                }
            }
        }
        "avx-fma" => {
            for w in both {
                for op in (0x96u8..=0x9F).chain(0xA6..=0xAF).chain(0xB6..=0xBF) {
                    let scalar = op & 1 == 1 && op & 0x0F >= 9;
                    for l in both {
                        if scalar && l {
                            continue;
                        }
                        vx(P(2, 1, w, l, 3), op, 2, 0, Rm::Both, &mut f);
                    }
                }
            }
        }
        "sse42-str" => {
            for _ in 0..16 {
                for op in 0x60u8..=0x63 {
                    legacy(&[0x66, 0x0F, 0x3A], op, 2, 1, &mut f);
                    vx(P(3, 1, false, false, 0), op, 2, 1, Rm::Both, &mut f);
                }
            }
        }
        "x87-env" => {
            for pre in [&[][..], &[0x66][..]] {
                let mut b = pre.to_vec();
                b.extend_from_slice(&[0xD9, (6 << 3) | 5]);
                b.extend_from_slice(&OPERAND.to_le_bytes());
                f.push(Form { bytes: b, imm: 0 });
            }
        }
        _ => return None,
    }
    Some(f)
}

/// The register and memory forms of the legacy-encoded opcode `op` after
/// `pre` (mandatory prefix and escape bytes), as [`vx`] makes VEX ones.
fn legacy(pre: &[u8], op: u8, reg: u8, imm: usize, out: &mut Vec<Form>) {
    for m in [1u8, 6] {
        let mut b = pre.to_vec();
        b.push(op);
        b.push(0xC0 | (reg << 3) | m);
        out.push(Form { bytes: b, imm });
    }
    let mut b = pre.to_vec();
    b.push(op);
    b.push((reg << 3) | 5);
    b.extend_from_slice(&OPERAND.to_le_bytes());
    out.push(Form { bytes: b, imm });
}

/// The MXCSR values the FP classes start from: every rounding mode, DAZ
/// and FTZ, all exceptions masked, some with flags already set.
pub const MXCSRS: [u32; 10] = [
    0x1F80, 0x3F80, 0x5F80, 0x7F80, 0x1FC0, 0x9F80, 0x9FC0, 0xFFC0, 0x1FA1, 0xDF80,
];

const SPECIAL32: [u32; 18] = [
    0,
    0x8000_0000,
    0x3F80_0000,
    0xBF80_0000,
    0x7F80_0000,
    0xFF80_0000,
    0x7FC0_0001,
    0xFFC0_0002,
    0x7F80_0003,
    0xFF80_0004,
    1,
    0x8000_0001,
    0x007F_FFFF,
    0x0080_0000,
    0x7F7F_FFFF,
    0x3380_0000,
    0x0C00_0000,
    0x3F80_0001,
];

const SPECIAL64: [u64; 18] = [
    0,
    0x8000_0000_0000_0000,
    0x3FF0_0000_0000_0000,
    0xBFF0_0000_0000_0000,
    0x7FF0_0000_0000_0000,
    0xFFF0_0000_0000_0000,
    0x7FF8_0000_0000_0001,
    0xFFF8_0000_0000_0002,
    0x7FF0_0000_0000_0003,
    0xFFF0_0000_0000_0004,
    1,
    0x8000_0000_0000_0001,
    0x000F_FFFF_FFFF_FFFF,
    0x0010_0000_0000_0000,
    0x7FEF_FFFF_FFFF_FFFF,
    0x3CA0_0000_0000_0000,
    0x0180_0000_0000_0000,
    0x3FF0_0000_0000_0001,
];

/// A vector of floating-point lanes for the FMA forms: four singles or two
/// doubles, each a special value (zeros, infinities, NaNs, denormals, the
/// edges of the range and of rounding), a value near 1 or tiny ones, or
/// random bits.
pub fn fp_vec(r: &mut dyn FnMut() -> u64) -> u128 {
    let mut v = 0u128;
    if r().is_multiple_of(2) {
        for k in 0..4 {
            let x = r();
            let e = match x % 6 {
                0 | 1 => SPECIAL32[(x >> 8) as usize % SPECIAL32.len()],
                2 => 0x3F00_0000 | ((x >> 16) as u32 & 0x80FF_FFFF),
                3 => (x >> 16) as u32 & 0x80FF_FFFF,
                _ => (x >> 24) as u32,
            };
            v |= u128::from(e) << (32 * k);
        }
    } else {
        for k in 0..2 {
            let x = r();
            let e = match x % 6 {
                0 | 1 => SPECIAL64[(x >> 8) as usize % SPECIAL64.len()],
                2 => 0x3FE0_0000_0000_0000 | (r() & 0x801F_FFFF_FFFF_FFFF),
                3 => r() & 0x801F_FFFF_FFFF_FFFF,
                _ => r(),
            };
            v |= u128::from(e) << (64 * k);
        }
    }
    v
}

/// A string operand for the string compares: bytes or words from a small
/// alphabet so elements match, with zeros that end implicit strings.
pub fn str_vec(r: &mut dyn FnMut() -> u64) -> u128 {
    const ALPHA: [u8; 8] = [0, b'a', b'b', b'c', b'z', 0x80, 0xFF, b'a'];
    let mut v = 0u128;
    let zero_odds = 4 + r() % 28;
    for k in 0..16 {
        let x = r();
        let b = if x.is_multiple_of(zero_odds) {
            0
        } else if x.is_multiple_of(5) {
            (x >> 8) as u8
        } else {
            ALPHA[(x >> 16) as usize % ALPHA.len()]
        };
        v |= u128::from(b) << (8 * k);
    }
    v
}

/// An explicit string length (EAX or EDX): small, negative, or past 16.
pub fn str_len(r: &mut dyn FnMut() -> u64) -> u32 {
    let x = r();
    match x % 6 {
        0 => 0x8000_0000,
        1 => (x >> 8) as u32,
        2 => (-((x >> 8) as i32 % 20)) as u32,
        _ => (x >> 8) as u32 % 20,
    }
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
    ymmh: [u128; 8],
}

impl Fx {
    /// The FXSAVE image, then the upper halves.
    fn image(&self) -> Vec<u8> {
        let mut b = vec![0u8; 512 + 256];
        b[0..2].copy_from_slice(&self.fcw.to_le_bytes());
        b[2..4].copy_from_slice(&self.fsw.to_le_bytes());
        b[4] = self.ftw;
        b[24..28].copy_from_slice(&self.mxcsr.to_le_bytes());
        b[28..32].copy_from_slice(&0xFFFFu32.to_le_bytes());
        for i in 0..8 {
            b[32 + 16 * i..48 + 16 * i].copy_from_slice(&self.st[i].to_le_bytes());
            b[160 + 16 * i..176 + 16 * i].copy_from_slice(&self.xmm[i].to_le_bytes());
            b[512 + 16 * i..528 + 16 * i].copy_from_slice(&self.ymmh[i].to_le_bytes());
        }
        b
    }

    /// From an FXSAVE image and the upper halves.
    fn of(b: &[u8], h: &[u8]) -> Fx {
        let at = |s: &[u8], o: usize| {
            let mut x = [0u8; 16];
            x.copy_from_slice(&s[o..o + 16]);
            u128::from_le_bytes(x)
        };
        let mut st = [0u128; 8];
        let mut xmm = [0u128; 8];
        let mut ymmh = [0u128; 8];
        for i in 0..8 {
            st[i] = at(b, 32 + 16 * i) & ((1u128 << 80) - 1);
            xmm[i] = at(b, 160 + 16 * i);
            ymmh[i] = at(h, 16 * i);
        }
        Fx {
            fcw: u16::from_le_bytes([b[0], b[1]]),
            fsw: u16::from_le_bytes([b[2], b[3]]),
            ftw: b[4],
            mxcsr: u32::from_le_bytes([b[24], b[25], b[26], b[27]]),
            st,
            xmm,
            ymmh,
        }
    }

    fn text(&self) -> String {
        let l = |v: &[u128; 8]| {
            v.iter()
                .map(|x| format!("{x:x}"))
                .collect::<Vec<_>>()
                .join(",")
        };
        format!(
            "{:x} {:x} {:x} {:x} {} {} {}",
            self.fcw,
            self.fsw,
            self.ftw,
            self.mxcsr,
            l(&self.st),
            l(&self.xmm),
            l(&self.ymmh)
        )
    }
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
        for _ in 0..PER_FORM {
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
            let mut fx = Fx {
                fcw: 0x037F,
                fsw: 0,
                ftw: 0,
                mxcsr: 0x1F80,
                st: [0; 8],
                xmm: [0; 8],
                ymmh: [0; 8],
            };
            for k in 0..8 {
                fx.xmm[k] = rng.vec();
                fx.ymmh[k] = rng.vec();
            }
            let mut mem = [0u8; MEM];
            for b in &mut mem {
                *b = rng.byte();
            }
            match class {
                "avx-fma" => {
                    let mut nx = || rng.next();
                    for k in 0..8 {
                        fx.xmm[k] = fp_vec(&mut nx);
                        fx.ymmh[k] = fp_vec(&mut nx);
                    }
                    for c in mem.chunks_mut(16) {
                        c.copy_from_slice(&fp_vec(&mut nx).to_le_bytes());
                    }
                    fx.mxcsr = MXCSRS[(nx() % MXCSRS.len() as u64) as usize];
                }
                "sse42-str" => {
                    let mut nx = || rng.next();
                    for lane in &mut fx.xmm {
                        *lane = str_vec(&mut nx);
                    }
                    for c in mem.chunks_mut(16) {
                        c.copy_from_slice(&str_vec(&mut nx).to_le_bytes());
                    }
                    regs[0] = str_len(&mut nx);
                    regs[2] = str_len(&mut nx);
                }
                _ => {}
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
            input.extend_from_slice(&[0u8; RUNNER_MEM - MEM]);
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
    let rec = 40 + 512 + 28 + 256 + RUNNER_MEM;
    if out.stdout.len() != recs.len() * rec {
        return Err(format!(
            "{} answers for {} records ({})",
            out.stdout.len() / rec,
            recs.len(),
            out.status
        ));
    }
    let cpu = crate::runner_cpu();
    let mut text = format!(
        "# {class}: {} vectors from {cpu} (relift-cpu-x86-gen kat-avx)\n",
        recs.len()
    );
    let hex = |b: &[u8]| b.iter().map(|x| format!("{x:02x}")).collect::<String>();
    for (i, (code, regs, flags, fx, mem)) in recs.iter().enumerate() {
        let o = &out.stdout[i * rec..(i + 1) * rec];
        let w = |k: usize| u32::from_le_bytes([o[4 * k], o[4 * k + 1], o[4 * k + 2], o[4 * k + 3]]);
        let after = &o[rec - RUNNER_MEM..];
        if after[MEM..].iter().any(|b| *b != 0) {
            return Err(format!("{code:02x?} wrote past the compared memory"));
        }
        let ofx = Fx::of(&o[40..552], &o[580..836]);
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
        let m = if after[..MEM] == mem[..] {
            "=".to_string()
        } else {
            hex(&after[..MEM])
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
        let ymmh = list(&ofx.ymmh, &fx.ymmh);
        let _ = writeln!(
            text,
            " {:x} {:x} {:x} {:x} {:x} {:x} {fop:x} {fip:x} {fdp:x} {st} {xmm} {ymmh} {m}",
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
