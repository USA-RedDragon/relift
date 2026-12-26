//! Synthetic boot ROM images for the tests: small SH-4 programs assembled
//! from instruction words at test time, laid into a 2 MiB image. They are
//! our own code, written for the tests; no byte of any real boot ROM is in
//! them.

use std::collections::HashMap;

/// The ROM size the import accepts.
pub const ROM_LEN: usize = 0x20_0000;

/// The P1 address the synthetic ROM copies its system call code to.
pub const RAM_CODE: u32 = 0x8C00_1000;

/// The ROM offset of that code.
pub const RAM_CODE_ROM: u32 = 0x1000;

/// The ROM offset of the vector longwords the ROM copies to 0x8C0000B0.
pub const VECTORS_ROM: u32 = 0x800;

/// The RAM buffer the synthetic GD-ROM code stores its reply to.
pub const REPLY_BUFFER: u32 = 0x8C00_8000;

#[derive(Clone, Copy)]
enum Fix {
    PcLong(u8),
    PcWord(u8),
    Mova,
    Cond(u16),
    Bra(u16),
}

/// A tiny SH-4 assembler: instruction words, labels and PC-relative pools.
pub struct Asm {
    base: u32,
    bytes: Vec<u8>,
    labels: HashMap<&'static str, u32>,
    fixes: Vec<(usize, Fix, &'static str)>,
    longs: Vec<(usize, &'static str, u32)>,
}

impl Asm {
    /// An empty program at address `base`.
    #[must_use]
    pub fn new(base: u32) -> Asm {
        Asm {
            base,
            bytes: Vec::new(),
            labels: HashMap::new(),
            fixes: Vec::new(),
            longs: Vec::new(),
        }
    }

    fn here(&self) -> u32 {
        self.base + self.bytes.len() as u32
    }

    /// Emits instruction word `w`.
    pub fn w(&mut self, w: u16) -> &mut Asm {
        self.bytes.extend_from_slice(&w.to_le_bytes());
        self
    }

    /// Names the current address.
    pub fn label(&mut self, l: &'static str) -> &mut Asm {
        self.labels.insert(l, self.here());
        self
    }

    /// Pads to a multiple of four bytes with `NOP`.
    pub fn align4(&mut self) -> &mut Asm {
        while !self.bytes.len().is_multiple_of(4) {
            self.w(0x0009);
        }
        self
    }

    /// A pool longword `v` named `l`.
    pub fn long(&mut self, l: &'static str, v: u32) -> &mut Asm {
        self.align4();
        self.label(l);
        self.bytes.extend_from_slice(&v.to_le_bytes());
        self
    }

    /// A pool longword named `l` holding the address of label `to`.
    pub fn long_of(&mut self, l: &'static str, to: &'static str) -> &mut Asm {
        self.align4();
        self.label(l);
        self.longs.push((self.bytes.len(), to, 0));
        self.bytes.extend_from_slice(&[0; 4]);
        self
    }

    /// A pool word `v` named `l`.
    pub fn word(&mut self, l: &'static str, v: u16) -> &mut Asm {
        self.label(l);
        self.bytes.extend_from_slice(&v.to_le_bytes());
        self
    }

    fn fix(&mut self, f: Fix, l: &'static str) -> &mut Asm {
        self.fixes.push((self.bytes.len(), f, l));
        self.w(0)
    }

    /// `MOV.L @(disp,PC),Rn` of pool longword `l`.
    pub fn mov_l_pc(&mut self, n: u8, l: &'static str) -> &mut Asm {
        self.fix(Fix::PcLong(n), l)
    }

    /// `MOV.W @(disp,PC),Rn` of pool word `l`.
    pub fn mov_w_pc(&mut self, n: u8, l: &'static str) -> &mut Asm {
        self.fix(Fix::PcWord(n), l)
    }

    /// `MOVA @(disp,PC),R0` of label `l`.
    pub fn mova(&mut self, l: &'static str) -> &mut Asm {
        self.fix(Fix::Mova, l)
    }

    /// `BT` to `l`.
    pub fn bt(&mut self, l: &'static str) -> &mut Asm {
        self.fix(Fix::Cond(0x8900), l)
    }

    /// `BF` to `l`.
    pub fn bf(&mut self, l: &'static str) -> &mut Asm {
        self.fix(Fix::Cond(0x8B00), l)
    }

    /// `BRA` to `l` (delayed).
    pub fn bra(&mut self, l: &'static str) -> &mut Asm {
        self.fix(Fix::Bra(0xA000), l)
    }

    /// `BSR` to `l` (delayed).
    pub fn bsr(&mut self, l: &'static str) -> &mut Asm {
        self.fix(Fix::Bra(0xB000), l)
    }

    /// The assembled bytes.
    ///
    /// # Panics
    ///
    /// A label is missing or out of reach.
    #[must_use]
    pub fn finish(&self) -> Vec<u8> {
        let mut b = self.bytes.clone();
        for (at, f, l) in &self.fixes {
            let t = *self.labels.get(l).unwrap_or_else(|| panic!("no label {l}"));
            let pc = self.base + *at as u32;
            let w: u16 = match f {
                Fix::PcLong(n) => {
                    let d = (t - ((pc & !3) + 4)) / 4;
                    assert!(d < 256 && t.is_multiple_of(4), "pool {l} out of reach");
                    0xD000 | (u16::from(*n) << 8) | d as u16
                }
                Fix::PcWord(n) => {
                    let d = (t - (pc + 4)) / 2;
                    assert!(d < 256, "pool {l} out of reach");
                    0x9000 | (u16::from(*n) << 8) | d as u16
                }
                Fix::Mova => {
                    let d = (t - ((pc & !3) + 4)) / 4;
                    assert!(d < 256 && t.is_multiple_of(4), "mova {l} out of reach");
                    0xC700 | d as u16
                }
                Fix::Cond(op) => {
                    let d = (t.wrapping_sub(pc + 4) as i32) / 2;
                    assert!((-128..128).contains(&d), "branch {l} out of reach");
                    op | (d as u16 & 0xFF)
                }
                Fix::Bra(op) => {
                    let d = (t.wrapping_sub(pc + 4) as i32) / 2;
                    assert!((-2048..2048).contains(&d), "branch {l} out of reach");
                    op | (d as u16 & 0xFFF)
                }
            };
            b[*at..*at + 2].copy_from_slice(&w.to_le_bytes());
        }
        for (at, l, add) in &self.longs {
            let t = self.labels[l].wrapping_add(*add);
            b[*at..*at + 4].copy_from_slice(&t.to_le_bytes());
        }
        b
    }

    /// The address of label `l`.
    ///
    /// # Panics
    ///
    /// The label is missing.
    #[must_use]
    pub fn at(&self, l: &str) -> u32 {
        self.labels[l]
    }
}

/// `MOV #imm,Rn`.
#[must_use]
pub const fn mov_i(n: u8, imm: u8) -> u16 {
    0xE000 | ((n as u16) << 8) | imm as u16
}

/// `MOV Rm,Rn`.
#[must_use]
pub const fn mov(m: u8, n: u8) -> u16 {
    0x6003 | ((n as u16) << 8) | ((m as u16) << 4)
}

/// `MOV.L @Rm+,Rn`.
#[must_use]
pub const fn mov_l_inc(m: u8, n: u8) -> u16 {
    0x6006 | ((n as u16) << 8) | ((m as u16) << 4)
}

/// `MOV.L Rm,@Rn`.
#[must_use]
pub const fn mov_l_st(m: u8, n: u8) -> u16 {
    0x2002 | ((n as u16) << 8) | ((m as u16) << 4)
}

/// `MOV.W Rm,@Rn`.
#[must_use]
pub const fn mov_w_st(m: u8, n: u8) -> u16 {
    0x2001 | ((n as u16) << 8) | ((m as u16) << 4)
}

/// `MOV.B Rm,@Rn`.
#[must_use]
pub const fn mov_b_st(m: u8, n: u8) -> u16 {
    0x2000 | ((n as u16) << 8) | ((m as u16) << 4)
}

/// `MOV.L @Rm,Rn`.
#[must_use]
pub const fn mov_l_ld(m: u8, n: u8) -> u16 {
    0x6002 | ((n as u16) << 8) | ((m as u16) << 4)
}

/// `MOV.W @Rm,Rn`.
#[must_use]
pub const fn mov_w_ld(m: u8, n: u8) -> u16 {
    0x6001 | ((n as u16) << 8) | ((m as u16) << 4)
}

/// `MOV.B @Rm,Rn`.
#[must_use]
pub const fn mov_b_ld(m: u8, n: u8) -> u16 {
    0x6000 | ((n as u16) << 8) | ((m as u16) << 4)
}

/// `MOV.L @(R0,Rm),Rn`.
#[must_use]
pub const fn mov_l_r0(m: u8, n: u8) -> u16 {
    0x000E | ((n as u16) << 8) | ((m as u16) << 4)
}

/// `ADD #imm,Rn`.
#[must_use]
pub const fn add_i(n: u8, imm: u8) -> u16 {
    0x7000 | ((n as u16) << 8) | imm as u16
}

/// `AND Rm,Rn`.
#[must_use]
pub const fn and(m: u8, n: u8) -> u16 {
    0x2009 | ((n as u16) << 8) | ((m as u16) << 4)
}

/// `SHLL2 Rn`.
#[must_use]
pub const fn shll2(n: u8) -> u16 {
    0x4008 | ((n as u16) << 8)
}

/// `DT Rn`.
#[must_use]
pub const fn dt(n: u8) -> u16 {
    0x4010 | ((n as u16) << 8)
}

/// `CMP/EQ #imm,R0`.
#[must_use]
pub const fn cmp_eq_i(imm: u8) -> u16 {
    0x8800 | imm as u16
}

/// `CMP/EQ Rm,Rn`.
#[must_use]
pub const fn cmp_eq(m: u8, n: u8) -> u16 {
    0x3000 | ((n as u16) << 8) | ((m as u16) << 4)
}

/// `JMP @Rm` (delayed).
#[must_use]
pub const fn jmp(m: u8) -> u16 {
    0x402B | ((m as u16) << 8)
}

/// `JSR @Rm` (delayed).
#[must_use]
pub const fn jsr(m: u8) -> u16 {
    0x400B | ((m as u16) << 8)
}

/// `STS.L PR,@-R15`.
pub const PUSH_PR: u16 = 0x4F22;

/// `LDS.L @R15+,PR`.
pub const POP_PR: u16 = 0x4F26;

/// `RTS` (delayed).
pub const RTS: u16 = 0x000B;

/// `NOP`.
pub const NOP: u16 = 0x0009;

/// The system call code the synthetic ROM copies to [`RAM_CODE`]: a GD-ROM
/// entry that sends SPI packet `cmd`, reads the reply from the data port
/// and, when `check` is set, compares the first word with 0x40 and stores
/// the second to [`REPLY_BUFFER`], loads it back and compares it with a
/// pool constant; a second entry sends packet 0x10 and compares its reply
/// (which is not the traced command's); a third reads a jump table.
#[must_use]
pub fn ram_code(cmd: u8, check: bool) -> Asm {
    let mut a = Asm::new(RAM_CODE);
    a.label("gd")
        .w(PUSH_PR)
        .mov_l_pc(8, "p_gdcmd")
        .mov_l_pc(9, "p_gddata")
        .w(mov_i(0, 0xA0))
        .w(mov_b_st(0, 8))
        .w(mov_i(0, cmd))
        .w(mov_w_st(0, 9))
        .w(mov_i(0, 0));
    for _ in 0..5 {
        a.w(mov_w_st(0, 9));
    }
    a.w(mov_w_ld(9, 1));
    if check {
        a.w(mov(1, 0))
            .w(cmp_eq_i(0x40))
            .bf("gd_fail")
            .w(mov_w_ld(9, 1))
            .mov_l_pc(3, "p_buf")
            .w(mov_w_st(1, 3))
            .w(mov_w_ld(3, 4))
            .mov_w_pc(5, "p_magic")
            .w(cmp_eq(5, 4))
            .bf("gd_fail");
    } else {
        a.w(mov_w_ld(9, 1)).mov_l_pc(3, "p_buf").w(mov_w_st(1, 3));
    }
    a.w(mov_i(0, 0))
        .w(POP_PR)
        .w(RTS)
        .w(NOP)
        .label("gd_fail")
        .w(mov_i(0, 0xFF))
        .w(POP_PR)
        .w(RTS)
        .w(NOP)
        .label("stat")
        .mov_l_pc(8, "p_gdcmd")
        .mov_l_pc(9, "p_gddata")
        .w(mov_i(0, 0xA0))
        .w(mov_b_st(0, 8))
        .w(mov_i(0, 0x10))
        .w(mov_w_st(0, 9))
        .w(mov_i(0, 0));
    for _ in 0..5 {
        a.w(mov_w_st(0, 9));
    }
    a.w(mov_w_ld(9, 1))
        .w(mov(1, 0))
        .w(cmp_eq_i(0x07))
        .w(RTS)
        .w(NOP)
        .label("tab")
        .w(mov_i(2, 1))
        .w(and(2, 4))
        .w(shll2(4))
        .mova("table")
        .w(mov_l_r0(4, 0))
        .w(jmp(0))
        .w(NOP)
        .label("case0")
        .w(RTS)
        .w(mov_i(0, 0))
        .label("case1")
        .w(RTS)
        .w(mov_i(0, 1))
        .long_of("table", "case0")
        .long_of("table1", "case1")
        .long("p_gdcmd", 0xA05F_709C)
        .long("p_gddata", 0xA05F_7080)
        .long("p_buf", REPLY_BUFFER)
        .word("p_magic", 0x1234);
    a
}

/// A boot ROM image: reset code at offset 0 that reads the flash and a
/// Holly register, dispatches through a ROM jump table, copies
/// [`ram_code`] to [`RAM_CODE`] and the system call vectors to
/// `0x8C0000B0` through one copy routine (its count set in a delay slot),
/// writes an AICA register and jumps to the copied code.
#[must_use]
pub fn boot_rom(cmd: u8, check: bool) -> Vec<u8> {
    let code = ram_code(cmd, check);
    let code_bytes = code.finish();
    let mut r = Asm::new(0xA000_0000);
    r.label("reset")
        .mov_l_pc(15, "p_sp")
        .mov_l_pc(3, "p_flash")
        .w(mov_b_ld(3, 1))
        .w(mov_i(2, 3))
        .w(and(2, 1))
        .w(shll2(1))
        .mova("rtab")
        .w(mov_l_r0(1, 0))
        .w(jmp(0))
        .w(NOP)
        .label("r0")
        .bra("copy_all")
        .w(NOP)
        .label("r1")
        .bra("copy_all")
        .w(NOP)
        .label("r2")
        .bra("copy_all")
        .w(NOP)
        .label("r3")
        .bra("copy_all")
        .w(NOP)
        .align4()
        .long_of("rtab", "r0")
        .long_of("rtab1", "r1")
        .long_of("rtab2", "r2")
        .long_of("rtab3", "r3")
        .label("copy_all")
        .mov_l_pc(7, "p_holly")
        .w(mov_l_ld(7, 1))
        .mov_l_pc(4, "p_code_src")
        .mov_l_pc(5, "p_code_dst")
        .bsr("copy")
        .w(mov_i(6, (code_bytes.len().div_ceil(4)) as u8))
        .mov_l_pc(4, "p_vec_src")
        .mov_l_pc(5, "p_vec_dst")
        .bsr("copy")
        .w(mov_i(6, 4))
        .mov_l_pc(7, "p_aica")
        .w(mov_i(0, 1))
        .w(mov_l_st(0, 7))
        .mov_l_pc(1, "p_main")
        .w(jmp(1))
        .w(NOP)
        .label("copy")
        .w(mov_l_inc(4, 0))
        .w(mov_l_st(0, 5))
        .w(add_i(5, 4))
        .w(dt(6))
        .bf("copy")
        .w(RTS)
        .w(NOP)
        .long("p_sp", 0x8D00_0000)
        .long("p_flash", 0xA020_0000)
        .long("p_holly", 0xA05F_6900)
        .long("p_aica", 0xA070_2800)
        .long("p_code_src", 0xA000_0000 + RAM_CODE_ROM)
        .long("p_code_dst", RAM_CODE)
        .long("p_vec_src", 0xA000_0000 + VECTORS_ROM)
        .long("p_vec_dst", 0x8C00_00B0)
        .long("p_main", code.at("tab"));
    let boot = r.finish();
    let mut img = vec![0u8; ROM_LEN];
    img[..boot.len()].copy_from_slice(&boot);
    let vecs = [
        code.at("gd"),
        code.at("stat"),
        code.at("tab"),
        code.at("gd"),
    ];
    for (k, v) in vecs.iter().enumerate() {
        let o = VECTORS_ROM as usize + 4 * k;
        img[o..o + 4].copy_from_slice(&v.to_le_bytes());
    }
    let o = RAM_CODE_ROM as usize;
    img[o..o + code_bytes.len()].copy_from_slice(&code_bytes);
    img
}
