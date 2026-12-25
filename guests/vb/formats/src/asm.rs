//! A small V810 encoder for synthetic test programs: the instruction forms
//! the tests use, by the NEC V810 user's manual's formats. Never game data.

/// The condition codes of `Bcond`.
pub mod cond {
    /// Carry (unsigned lower).
    pub const L: u16 = 0x1;
    /// Zero (equal).
    pub const E: u16 = 0x2;
    /// Always.
    pub const R: u16 = 0x5;
    /// No carry (unsigned not lower).
    pub const NL: u16 = 0x9;
    /// Not zero (not equal).
    pub const NE: u16 = 0xA;
}

/// A program being assembled at a base address.
#[derive(Clone, Debug)]
pub struct Asm {
    /// The address of the first byte.
    pub base: u32,
    /// The bytes.
    pub bytes: Vec<u8>,
}

impl Asm {
    /// An empty program at `base`.
    #[must_use]
    pub fn new(base: u32) -> Asm {
        Asm {
            base,
            bytes: Vec::new(),
        }
    }

    /// The address of the next instruction.
    #[must_use]
    pub fn here(&self) -> u32 {
        self.base + self.bytes.len() as u32
    }

    fn h(&mut self, v: u16) -> &mut Asm {
        self.bytes.extend_from_slice(&v.to_le_bytes());
        self
    }

    fn i(&mut self, op: u16, r2: u16, r1: u16) -> &mut Asm {
        self.h((op << 10) | ((r2 & 31) << 5) | (r1 & 31))
    }

    fn v(&mut self, op: u16, r2: u16, r1: u16, imm: u16) -> &mut Asm {
        self.i(op, r2, r1).h(imm)
    }

    /// A 32-bit word of data.
    pub fn word(&mut self, w: u32) -> &mut Asm {
        self.bytes.extend_from_slice(&w.to_le_bytes());
        self
    }

    /// `MOV imm5, r2`.
    pub fn mov_i(&mut self, imm: i8, r2: u16) -> &mut Asm {
        self.i(0b01_0000, r2, imm as u16 & 31)
    }

    /// `ADD imm5, r2`.
    pub fn add_i(&mut self, imm: i8, r2: u16) -> &mut Asm {
        self.i(0b01_0001, r2, imm as u16 & 31)
    }

    /// `CMP imm5, r2`.
    pub fn cmp_i(&mut self, imm: i8, r2: u16) -> &mut Asm {
        self.i(0b01_0011, r2, imm as u16 & 31)
    }

    /// `SHL imm5, r2`.
    pub fn shl_i(&mut self, imm: u16, r2: u16) -> &mut Asm {
        self.i(0b01_0100, r2, imm & 31)
    }

    /// `MOVEA imm16, r1, r2`.
    pub fn movea(&mut self, imm: u16, r1: u16, r2: u16) -> &mut Asm {
        self.v(0b10_1000, r2, r1, imm)
    }

    /// `MOVHI imm16, r1, r2`.
    pub fn movhi(&mut self, imm: u16, r1: u16, r2: u16) -> &mut Asm {
        self.v(0b10_1111, r2, r1, imm)
    }

    /// `ANDI imm16, r1, r2`.
    pub fn andi(&mut self, imm: u16, r1: u16, r2: u16) -> &mut Asm {
        self.v(0b10_1101, r2, r1, imm)
    }

    /// `LD.B disp16[r1], r2`.
    pub fn ld_b(&mut self, disp: i16, r1: u16, r2: u16) -> &mut Asm {
        self.v(0b11_0000, r2, r1, disp as u16)
    }

    /// `LD.H disp16[r1], r2`.
    pub fn ld_h(&mut self, disp: i16, r1: u16, r2: u16) -> &mut Asm {
        self.v(0b11_0001, r2, r1, disp as u16)
    }

    /// `LD.W disp16[r1], r2`.
    pub fn ld_w(&mut self, disp: i16, r1: u16, r2: u16) -> &mut Asm {
        self.v(0b11_0011, r2, r1, disp as u16)
    }

    /// `ST.B r2, disp16[r1]`.
    pub fn st_b(&mut self, r2: u16, disp: i16, r1: u16) -> &mut Asm {
        self.v(0b11_0100, r2, r1, disp as u16)
    }

    /// `ST.H r2, disp16[r1]`.
    pub fn st_h(&mut self, r2: u16, disp: i16, r1: u16) -> &mut Asm {
        self.v(0b11_0101, r2, r1, disp as u16)
    }

    /// `ST.W r2, disp16[r1]`.
    pub fn st_w(&mut self, r2: u16, disp: i16, r1: u16) -> &mut Asm {
        self.v(0b11_0111, r2, r1, disp as u16)
    }

    /// `LDSR r2, id`.
    pub fn ldsr(&mut self, r2: u16, id: u16) -> &mut Asm {
        self.i(0b01_1100, r2, id)
    }

    /// `JMP [r1]`.
    pub fn jmp(&mut self, r1: u16) -> &mut Asm {
        self.i(0b00_0110, 0, r1)
    }

    /// `RETI`.
    pub fn reti(&mut self) -> &mut Asm {
        self.i(0b01_1001, 0, 0)
    }

    /// `HALT`.
    pub fn halt(&mut self) -> &mut Asm {
        self.i(0b01_1010, 0, 0)
    }

    /// `JR` to `to`.
    pub fn jr(&mut self, to: u32) -> &mut Asm {
        let b = crate::synth::jr(self.here(), to);
        self.bytes.extend_from_slice(&b);
        self
    }

    /// `JAL` to `to`.
    pub fn jal(&mut self, to: u32) -> &mut Asm {
        let d = to.wrapping_sub(self.here()) & 0x03FF_FFFE;
        self.h((0b10_1011 << 10) | ((d >> 16) as u16 & 0x3FF))
            .h(d as u16)
    }

    /// `Bcond` of condition `c` to `to` (within 256 bytes).
    pub fn b(&mut self, c: u16, to: u32) -> &mut Asm {
        let d = to.wrapping_sub(self.here()) as u16 & 0x1FE;
        self.h((0b100 << 13) | ((c & 15) << 9) | d)
    }

    /// `MOVHI` and `MOVEA` that load the 32-bit `v` into `r`.
    pub fn li(&mut self, v: u32, r: u16) -> &mut Asm {
        let lo = v as u16;
        let hi = (v >> 16) as u16 + u16::from(lo & 0x8000 != 0);
        self.movhi(hi, 0, r).movea(lo, r, r)
    }

    /// Writes the bytes into `rom` at the CPU address `self.base` (any
    /// mirror of the ROM window).
    pub fn place(&self, rom: &mut [u8]) {
        let m = rom.len() - 1;
        for (i, b) in self.bytes.iter().enumerate() {
            rom[(self.base as usize + i) & m] = *b;
        }
    }
}
